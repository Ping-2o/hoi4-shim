// hoi4-shim QoS layer: hybrid P/E-core pinning.
//
// Design
// ------
// The main thread is raised to QOS_CLASS_USER_INTERACTIVE.  pthread_create is
// interposed and every created thread is classified:
//
//   * TBB worker (the caller's return address lives in an image whose path
//     contains "libtbb"): the first (p_budget - 1) workers get
//     QOS_CLASS_USER_INITIATED, the rest get QOS_CLASS_UTILITY.  With the main
//     thread that makes exactly p_budget compute threads biased to the P
//     cluster; a 5th TBB worker on a 4-P-core machine would thrash it, so it
//     is demoted instead.
//   * everything else (FMOD audio, network, Steam overlay, background I/O,
//     engine background tasks): QOS_CLASS_UTILITY, which macOS prefers to
//     schedule on the E cluster.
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

static _Atomic int t_tbb_index;
static _Atomic unsigned long long t_workers_promoted;
static _Atomic unsigned long long t_workers_capped;
static _Atomic unsigned long long t_background_demoted;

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

hoi4_qos_decision hoi4_shim_qos_decide(hoi4_qos_source source, int p_budget,
                                      int tbb_index) {
    hoi4_qos_decision d;
    d.qos_class = HOI4_QOS_CLASS_UTILITY;
    d.promoted = 0;
    d.capped = 0;
    if (p_budget < 1)
        p_budget = 1;

    switch (source) {
    case HOI4_QOS_SOURCE_MAIN:
        d.qos_class = HOI4_QOS_CLASS_USER_INTERACTIVE;
        break;
    case HOI4_QOS_SOURCE_TBB:
        if (tbb_index >= 0 && tbb_index < p_budget - 1) {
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
    int tbb_index = -1;
    if (source == HOI4_QOS_SOURCE_TBB)
        tbb_index = atomic_fetch_add(&t_tbb_index, 1);

    hoi4_qos_decision d = hoi4_shim_qos_decide(source, g_p_budget, tbb_index);

    // Work on a local copy: the caller owns `attr`.  A NULL attr becomes a
    // default one, destroyed again below.
    pthread_attr_t local;
    const pthread_attr_t *use = &local;
    if (attr) {
        memcpy(&local, attr, sizeof local);
    } else if (pthread_attr_init(&local) != 0) {
        return orig_pthread_create(tid, attr, start, arg);
    }

    int qos_rc = pthread_attr_set_qos_class_np(&local,
                                               (qos_class_t)to_native_class(d.qos_class), 0);
    int rc = orig_pthread_create(tid, use, start, arg);
    pthread_attr_destroy(&local);

    if (qos_rc != 0) {
        // Fail open: the thread was created with the caller's class.
        hoi4_log(HOI4_LOG_DEBUG, "qos: attr set failed (%d), thread left inherited",
                 qos_rc);
        return rc;
    }
    if (rc == 0) {
        if (d.promoted)
            atomic_fetch_add(&t_workers_promoted, 1);
        if (d.capped)
            atomic_fetch_add(&t_workers_capped, 1);
        if (source == HOI4_QOS_SOURCE_BACKGROUND)
            atomic_fetch_add(&t_background_demoted, 1);
    }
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

    int rc = pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    if (rc == 0) {
        g_main_qos = QOS_CLASS_USER_INTERACTIVE;
    } else {
        g_main_qos = -1;
        hoi4_log(HOI4_LOG_WARN, "qos: main thread QoS unavailable (%d), continuing",
                 rc);
    }
    g_ready = 1;
    hoi4_log(HOI4_LOG_INFO, "qos: budget=%d main=%s", g_p_budget,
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
            "qos:     p_budget=%d main_qos=%s workers_promoted=%llu "
            "workers_capped=%llu background_demoted=%llu tbb_workers=%llu\n",
            g_p_budget, g_enabled ? main_qos_name(g_main_qos) : "disabled",
            atomic_load(&t_workers_promoted), atomic_load(&t_workers_capped),
            atomic_load(&t_background_demoted), (unsigned long long)atomic_load(&t_tbb_index));
}

// ---------------------------------------------------------------------------
// offline test glue
// ---------------------------------------------------------------------------

void hoi4_shim_test_qos_counters(int *p_budget, int *main_qos,
                                 unsigned long long *workers_promoted,
                                 unsigned long long *workers_capped,
                                 unsigned long long *background_demoted,
                                 unsigned long long *tbb_workers) {
    if (p_budget)
        *p_budget = g_p_budget;
    if (main_qos)
        *main_qos = g_main_qos;
    if (workers_promoted)
        *workers_promoted = atomic_load(&t_workers_promoted);
    if (workers_capped)
        *workers_capped = atomic_load(&t_workers_capped);
    if (background_demoted)
        *background_demoted = atomic_load(&t_background_demoted);
    if (tbb_workers)
        *tbb_workers = (unsigned long long)atomic_load(&t_tbb_index);
}
