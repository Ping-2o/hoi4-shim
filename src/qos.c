// hoi4-shim QoS layer: hybrid P/E-core pinning with a live slot pool.
//
// Design
// ------
// The main thread is raised to QOS_CLASS_USER_INTERACTIVE.  pthread_create is
// interposed and every created thread is classified:
//
//   * TBB worker (the caller's return address lives in an image whose path
//     contains "libtbb"): the thread takes one of the (p_budget - 1) P slots
//     available beside the main thread and runs at QOS_CLASS_USER_INITIATED.
//     If no slot is free it runs at QOS_CLASS_UTILITY instead.
//   * everything else (FMOD audio, network, Steam overlay, background I/O,
//     engine background tasks): QOS_CLASS_UTILITY, which macOS prefers to
//     schedule on the E cluster.
//
// Slot lifetime
// -------------
// TBB creates and retires workers across phases (startup, menu, save load).
// A monotonic "how many workers have I promoted" counter therefore spends the
// whole budget on the first wave and demotes every later worker.  Instead,
// free_slots starts at p_budget - 1 and a worker takes a slot with CAS.  The
// slot is owned by the live thread: a pthread_key_t destructor returns it
// (free_slots++, live_promoted--) when the thread exits, so a later worker can
// take it.  _Thread_local tls_has_slot makes a repeated acquire on an
// already-promoted thread zero-atomic.  A worker that finds no free slot is
// capped for its whole life: it already ran at UTILITY, so it never retries
// promotion later.
//
// p_budget is hw.perflevel0.physicalcpu (P cores), overridable with
// HOI4_SHIM_P_CORES for testing.  HOI4_SHIM_QOS=0 disables the layer; the
// interposer then passes every creation through untouched.
//
// Rosetta / interposition notes
// -----------------------------
// The original pthread_create comes from the __DATA,__interpose replacee
// slot, never dlsym(RTLD_NEXT) (which resolves to this replacement under
// Rosetta).  The wrapper is active from process start, before the
// constructor runs, so it passes through until g_ready is set.
//
// Fail-open: a missing QoS API, a failed attr set, or a failed classification
// just leaves the thread at its inherited class and is logged.

#define _DARWIN_C_SOURCE

#include "qos.h"

#include "log.h"
#include "report.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>

// ---------------------------------------------------------------------------
// interposition
// ---------------------------------------------------------------------------

typedef struct {
    const void *replacement;
    const void *replacee;
} interpose_t;

extern int pthread_create_orig(pthread_t *, const pthread_attr_t *,
                               void *(*)(void *), void *)
    __asm("_pthread_create");

static int qos_pthread_create(pthread_t *, const pthread_attr_t *,
                              void *(*)(void *), void *);

// Non-const: dyld binds the replacee slot at load time.  `used` keeps the
// table from being dropped (nothing in this file references it).
static interpose_t qos_interposers[]
    __attribute__((used, section("__DATA,__interpose"))) = {
        {(const void *)qos_pthread_create, (const void *)pthread_create_orig},
};

// The real pthread_create, read from the interpose table's replacee slot.
static void *qos_interpose_original(const void *replacement) {
    volatile interpose_t *tab = qos_interposers;
    size_t n = sizeof qos_interposers / sizeof qos_interposers[0];
    for (size_t i = 0; i < n; i++) {
        if (tab[i].replacement == replacement) {
            void *orig = (void *)tab[i].replacee;
            return orig == replacement ? NULL : orig;
        }
    }
    return NULL;
}

static int (*orig_pthread_create)(pthread_t *, const pthread_attr_t *,
                                  void *(*)(void *), void *);

// ---------------------------------------------------------------------------
// state
// ---------------------------------------------------------------------------

static int g_enabled = 1;
static int g_ready = 0;   // constructor finished; the budget is final
static int g_p_budget = 1; // P cores, immutable once g_ready is set
static int g_main_qos = -1;

// Live P-slot pool.  free_slots + live_promoted stay equal to p_budget - 1
// between an acquire and the matching release.
static _Atomic int t_free_slots;
static _Atomic unsigned long long t_live_promoted;
static _Atomic unsigned long long t_peak_promoted;
static _Atomic unsigned long long t_promotions_total;
static _Atomic unsigned long long t_capped_total;
static _Atomic unsigned long long t_tbb_workers;
static _Atomic unsigned long long t_background_demoted;

// Per-thread fast paths.  tls_has_slot is set only after a CAS win and cleared
// by the destructor; tls_capped makes the UTILITY demotion one-shot.
static _Thread_local int tls_has_slot;
static _Thread_local int tls_capped;

static pthread_key_t g_slot_key;
static int g_slot_key_ready;

static int to_native_class(hoi4_qos_class c) {
    switch (c) {
    case HOI4_QOS_CLASS_USER_INTERACTIVE:
        return QOS_CLASS_USER_INTERACTIVE;
    case HOI4_QOS_CLASS_USER_INITIATED:
        return QOS_CLASS_USER_INITIATED;
    case HOI4_QOS_CLASS_UTILITY:
    default:
        return QOS_CLASS_UTILITY;
    }
}

hoi4_qos_decision hoi4_shim_qos_decide(hoi4_qos_source source, int has_slot) {
    hoi4_qos_decision d;
    d.qos_class = HOI4_QOS_CLASS_UTILITY;
    d.promoted = 0;
    d.capped = 0;

    switch (source) {
    case HOI4_QOS_SOURCE_MAIN:
        d.qos_class = HOI4_QOS_CLASS_USER_INTERACTIVE;
        break;
    case HOI4_QOS_SOURCE_TBB:
        if (has_slot) {
            d.qos_class = HOI4_QOS_CLASS_USER_INITIATED;
            d.promoted = 1;
        } else {
            d.qos_class = HOI4_QOS_CLASS_UTILITY;
            d.capped = 1;
        }
        break;
    case HOI4_QOS_SOURCE_BACKGROUND:
    default:
        d.qos_class = HOI4_QOS_CLASS_UTILITY;
        break;
    }
    return d;
}

// Classify the caller of pthread_create.  `ra` is
// __builtin_return_address(0) taken directly in qos_pthread_create (never in
// a helper, which would report an address inside this dylib instead): it is
// the instruction after the call in the creating code, so dladdr maps it to
// the image that owns the thread (libtbb.dylib for TBB's worker pool).
static hoi4_qos_source classify_address(void *ra) {
    Dl_info info;
    memset(&info, 0, sizeof info);
    if (ra && dladdr(ra, &info) && info.dli_fname && strstr(info.dli_fname, "libtbb"))
        return HOI4_QOS_SOURCE_TBB;
    hoi4_log(HOI4_LOG_TRACE, "qos: thread source=background ra=%p image=%s", ra,
             info.dli_fname ? info.dli_fname : "(none)");
    return HOI4_QOS_SOURCE_BACKGROUND;
}

// ---------------------------------------------------------------------------
// slot pool
// ---------------------------------------------------------------------------

static void note_peak(unsigned long long live) {
    unsigned long long peak =
        atomic_load_explicit(&t_peak_promoted, memory_order_relaxed);
    while (live > peak &&
           !atomic_compare_exchange_weak_explicit(&t_peak_promoted, &peak, live,
                                                 memory_order_relaxed,
                                                 memory_order_relaxed)) {
    }
}

// Take a P slot for the calling thread.  Returns 1 when the thread holds one
// (either just won or already had it), 0 when the budget is exhausted.
static int acquire_slot(void) {
    if (tls_has_slot) // already promoted: no atomic needed
        return 1;

    int cur = atomic_load_explicit(&t_free_slots, memory_order_relaxed);
    for (;;) {
        if (cur <= 0)
            return 0;
        if (atomic_compare_exchange_weak_explicit(
                &t_free_slots, &cur, cur - 1, memory_order_acq_rel,
                memory_order_relaxed))
            break;
    }

    tls_has_slot = 1;
    unsigned long long live =
        atomic_fetch_add_explicit(&t_live_promoted, 1, memory_order_relaxed) + 1;
    note_peak(live);
    atomic_fetch_add_explicit(&t_promotions_total, 1, memory_order_relaxed);
    return 1;
}

static void release_slot(void) {
    if (!tls_has_slot)
        return;
    tls_has_slot = 0;
    atomic_fetch_sub_explicit(&t_live_promoted, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&t_free_slots, 1, memory_order_release);
}

// pthread key destructor: runs on the promoted thread as it exits.  It keys
// off the non-NULL value instead of tls_has_slot because thread-local storage
// may already be torn down when TSD destructors run.
static void slot_destructor(void *value) {
    if (!value)
        return;
    tls_has_slot = 0;
    atomic_fetch_sub_explicit(&t_live_promoted, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&t_free_slots, 1, memory_order_release);
}

// ---------------------------------------------------------------------------
// worker entry trampoline
// ---------------------------------------------------------------------------

typedef struct {
    void *(*start)(void *);
    void *arg;
    hoi4_qos_source source;
} qos_thread_ctx;

// Runs on the new thread.  Slot acquisition must happen here (not in the
// creator) because the pthread key value is per-thread and only the thread
// itself can register its exit destructor.
static void *qos_thread_entry(void *p) {
    qos_thread_ctx *ctx = p;
    hoi4_qos_source source = ctx->source;
    void *(*start)(void *) = ctx->start;
    void *arg = ctx->arg;
    free(ctx);

    int has_slot = 0;
    if (source == HOI4_QOS_SOURCE_TBB)
        has_slot = acquire_slot();

    hoi4_qos_decision d = hoi4_shim_qos_decide(source, has_slot);

    if (source == HOI4_QOS_SOURCE_TBB && d.promoted) {
        // Register the exit hook before the thread can do any work.  If the
        // key is unavailable, release immediately and demote rather than leak.
        if (!g_slot_key_ready ||
            pthread_setspecific(g_slot_key, (void *)1) != 0) {
            release_slot();
            d = hoi4_shim_qos_decide(source, 0);
        }
    }

    int qos_rc = pthread_set_qos_class_self_np(
        (qos_class_t)to_native_class(d.qos_class), 0);
    if (qos_rc != 0)
        hoi4_log(HOI4_LOG_DEBUG, "qos: self class set failed (%d)", qos_rc);

    if (source == HOI4_QOS_SOURCE_TBB && d.capped) {
        if (!tls_capped) {
            tls_capped = 1;
            atomic_fetch_add_explicit(&t_capped_total, 1, memory_order_relaxed);
        }
    } else if (source == HOI4_QOS_SOURCE_BACKGROUND) {
        atomic_fetch_add_explicit(&t_background_demoted, 1,
                                  memory_order_relaxed);
    }

    return start(arg);
}

// ---------------------------------------------------------------------------
// interposed pthread_create
// ---------------------------------------------------------------------------

static int qos_pthread_create(pthread_t *tid, const pthread_attr_t *attr,
                              void *(*start)(void *), void *arg) {
    if (!orig_pthread_create)
        orig_pthread_create = (int (*)(pthread_t *, const pthread_attr_t *,
                                       void *(*)(void *), void *))
            qos_interpose_original((const void *)qos_pthread_create);
    if (!orig_pthread_create)
        return EINVAL;

    // Before the constructor (or when disabled) behaviour is unchanged.
    if (!g_ready || !g_enabled)
        return orig_pthread_create(tid, attr, start, arg);

    hoi4_qos_source source = classify_address(__builtin_return_address(0));

    if (source == HOI4_QOS_SOURCE_TBB) {
        qos_thread_ctx *ctx = malloc(sizeof *ctx);
        if (!ctx)
            return orig_pthread_create(tid, attr, start, arg);
        ctx->start = start;
        ctx->arg = arg;
        ctx->source = source;
        int rc = orig_pthread_create(tid, attr, qos_thread_entry, ctx);
        if (rc == 0)
            atomic_fetch_add_explicit(&t_tbb_workers, 1, memory_order_relaxed);
        else
            free(ctx);
        return rc;
    }

    // Background threads keep the caller's attr but are demoted to UTILITY.
    pthread_attr_t local;
    const pthread_attr_t *use = &local;
    if (attr) {
        memcpy(&local, attr, sizeof local);
    } else if (pthread_attr_init(&local) != 0) {
        return orig_pthread_create(tid, attr, start, arg);
    }

    int qos_rc =
        pthread_attr_set_qos_class_np(&local, QOS_CLASS_UTILITY, 0);
    int rc = orig_pthread_create(tid, use, start, arg);
    pthread_attr_destroy(&local);

    if (qos_rc != 0) {
        // Fail open: the thread was created with the caller's class.
        hoi4_log(HOI4_LOG_DEBUG, "qos: attr set failed (%d), thread left inherited",
                 qos_rc);
        return rc;
    }
    if (rc == 0)
        atomic_fetch_add_explicit(&t_background_demoted, 1,
                                  memory_order_relaxed);
    return rc;
}

// ---------------------------------------------------------------------------
// lifecycle and report
// ---------------------------------------------------------------------------

static int read_p_cores(void) {
    int n = 0;
    size_t len = sizeof n;
    if (sysctlbyname("hw.perflevel0.physicalcpu", &n, &len, NULL, 0) == 0 && n > 0)
        return n;
    len = sizeof n;
    if (sysctlbyname("hw.physicalcpu", &n, &len, NULL, 0) == 0 && n > 0)
        return n;
    return 1;
}

// Linked after the other shim objects, so shim_init has already initialised
// the stat-cache locks when this logs.  All constructors still run before the
// game creates any thread.
__attribute__((constructor)) static void qos_init(void) {
    const char *e = getenv("HOI4_SHIM_QOS");
    if (e)
        g_enabled = atoi(e) != 0;

    if (!g_enabled) {
        g_ready = 1;
        hoi4_log(HOI4_LOG_INFO, "qos: disabled by HOI4_SHIM_QOS=0");
        return;
    }

    int budget = read_p_cores();
    if ((e = getenv("HOI4_SHIM_P_CORES"))) {
        int v = atoi(e);
        if (v > 0)
            budget = v;
    }
    g_p_budget = budget;
    atomic_store(&t_free_slots, budget > 1 ? budget - 1 : 0);

    if (pthread_key_create(&g_slot_key, slot_destructor) == 0) {
        g_slot_key_ready = 1;
    } else {
        hoi4_log(HOI4_LOG_WARN,
                 "qos: slot key unavailable, TBB workers will be capped");
    }

    int rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    if (rc == 0) {
        g_main_qos = QOS_CLASS_USER_INTERACTIVE;
    } else {
        g_main_qos = -1;
        hoi4_log(HOI4_LOG_WARN, "qos: main thread QoS unavailable (%d), continuing",
                 rc);
    }
    g_ready = 1;
    hoi4_log(HOI4_LOG_INFO, "qos: budget=%d slots=%d main=%s", g_p_budget,
             budget > 1 ? budget - 1 : 0,
             g_main_qos == QOS_CLASS_USER_INTERACTIVE ? "user_interactive"
                                                     : "unavailable");
}

static const char *main_qos_name(int qos) {
    switch (qos) {
    case QOS_CLASS_USER_INTERACTIVE:
        return "user_interactive";
    case QOS_CLASS_USER_INITIATED:
        return "user_initiated";
    case QOS_CLASS_DEFAULT:
        return "default";
    case QOS_CLASS_UTILITY:
        return "utility";
    case QOS_CLASS_BACKGROUND:
        return "background";
    case -1:
        return "unavailable";
    default:
        return "unset";
    }
}

void hoi4_shim_report_qos(FILE *f) {
    fprintf(f,
            "qos:     p_budget=%d main_qos=%s live_promoted=%llu "
            "peak_promoted=%llu promotions_total=%llu capped_total=%llu "
            "tbb_workers_created=%llu background_demoted=%llu\n",
            g_p_budget, g_enabled ? main_qos_name(g_main_qos) : "disabled",
            atomic_load(&t_live_promoted), atomic_load(&t_peak_promoted),
            atomic_load(&t_promotions_total), atomic_load(&t_capped_total),
            atomic_load(&t_tbb_workers), atomic_load(&t_background_demoted));
}

// ---------------------------------------------------------------------------
// offline test glue
// ---------------------------------------------------------------------------

void hoi4_shim_test_qos_counters(hoi4_qos_counters *out) {
    if (!out)
        return;
    out->p_budget = g_p_budget;
    out->main_qos = g_main_qos;
    out->live_promoted = atomic_load(&t_live_promoted);
    out->peak_promoted = atomic_load(&t_peak_promoted);
    out->promotions_total = atomic_load(&t_promotions_total);
    out->capped_total = atomic_load(&t_capped_total);
    out->tbb_workers_created = atomic_load(&t_tbb_workers);
    out->background_demoted = atomic_load(&t_background_demoted);
}
