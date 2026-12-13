// Peace-conference batching: hold one theatre bundle across a
// CPeaceConference::vFunc_5 invocation.
//
// The game's bundle (0x100a674b0 begin / 0x100a67540 end) increments two
// counters and runs the rebuild only on the zero transition.  On the outermost
// vFunc_5 entry the shim issues one begin; on every exit (normal return or
// unwinding) it issues the matching end.  The game's own inner begin/end pairs
// still run, but they can no longer reach zero, so the rebuild fires once at
// our end instead of once per treaty/state flip.
//
// A shadow depth of the bundle counters (maintained from the begin/end hooks)
// tells us whether our end was the zero transition and lets us re-arm if an
// unbalanced inner pair ever consumed the reference we hold.
//
// Env knobs:
//   HOI4_SHIM_PATCH_PEACE=0|1  enable the batching hooks (default 0 until the
//                             in-game replay test in docs/peace-conference.md
//                             passes)
//   HOI4_SHIM_PEACE_STATS=1    print this layer's counters at exit

#define _DARWIN_C_SOURCE

#include "peace.h"

#include "peace_scope.h"

#include "hook.h"
#include "log.h"
#include "report.h"
#include "sites.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

// vFunc_5 ABI: rdi = this, rsi = command object, edx = 16-bit command id.
// The return type is not observable in the stripped binary; uintptr_t keeps
// rax intact whether it is void or a scalar.
typedef uintptr_t (*peace_vfunc5_fn)(void *, void *, unsigned int);
typedef void (*theatre_fn)(void);

static peace_vfunc5_fn real_vfunc5;
static theatre_fn real_theatre_begin;
static theatre_fn real_theatre_end;

// Shadow depth of the game's bundle counters.  begin/end always move the two
// real counters together, so one counter mirrors both.  Global because the
// counters are process globals; only the main thread batches.
static _Atomic unsigned g_depth;

// Main-thread only: the bundle counters are plain globals owned by the game
// thread, so a vFunc_5 on any other thread must pass straight through.
static int g_on_main_thread = 1;
static int g_peace_enabled;
static int g_stats_enabled;

static _Thread_local peace_scope t_scope;

static _Atomic uint64_t t_rounds;
static _Atomic uint64_t t_inner_ends;
static _Atomic uint64_t t_suppressed;
static _Atomic uint64_t t_flushes;
static _Atomic uint64_t t_rearmed;
static _Atomic uint64_t t_max_batch;

// ---------------------------------------------------------------------------
// held bundle
// ---------------------------------------------------------------------------

static void note_batch(unsigned batch) {
    uint64_t old = atomic_load(&t_max_batch);
    while ((uint64_t)batch > old &&
           !atomic_compare_exchange_weak(&t_max_batch, &old, batch)) {
    }
}

static void hold_begin(unsigned *depth_before) {
    unsigned d = atomic_fetch_add(&g_depth, 1);
    if (depth_before)
        *depth_before = d;
    if (real_theatre_begin)
        real_theatre_begin();
}

static unsigned hold_end(void) {
    unsigned new_depth = atomic_fetch_sub(&g_depth, 1) - 1;
    if (real_theatre_end)
        real_theatre_end();
    return new_depth;
}

// ---------------------------------------------------------------------------
// thunks
// ---------------------------------------------------------------------------

static void peace_theatre_begin_thunk(void) {
    atomic_fetch_add(&g_depth, 1);
    if (real_theatre_begin)
        real_theatre_begin();
}

static void peace_theatre_end_thunk(void) {
    unsigned new_depth = atomic_fetch_sub(&g_depth, 1) - 1;
    if (real_theatre_end)
        real_theatre_end();

    if (!g_on_main_thread)
        return;
    int r = peace_note_inner_end(&t_scope, new_depth);
    if (r == PEACE_END_OUTSIDE)
        return;
    atomic_fetch_add(&t_inner_ends, 1);
    if (r == PEACE_END_REARM) {
        // An unbalanced inner pair closed the bundle we were holding.  Begin
        // again so the end issued at our exit stays balanced.
        atomic_fetch_add(&t_rearmed, 1);
        hold_begin(NULL);
    } else if (r == PEACE_END_SUPPRESSED) {
        atomic_fetch_add(&t_suppressed, 1);
    }
}

typedef struct {
    peace_scope *scope;
} peace_frame;

static void peace_frame_cleanup(peace_frame *f) {
    if (!peace_leave(f->scope))
        return;
    unsigned new_depth = hold_end();
    if (new_depth == 0)
        atomic_fetch_add(&t_flushes, 1);
}

static uintptr_t peace_vfunc5_thunk(void *self, void *cmd, unsigned int id) {
    if (!real_vfunc5)
        return 0;
    if (!g_on_main_thread)
        return real_vfunc5(self, cmd, id);

    int outermost = peace_enter(&t_scope);
    note_batch(t_scope.batch);
    if (outermost) {
        unsigned depth = 0;
        hold_begin(&depth);
        peace_hold(&t_scope, depth);
        atomic_fetch_add(&t_rounds, 1);
    }

    // The cleanup runs on every normal return and, because this file is built
    // with -fexceptions, on unwinding too.
    peace_frame frame __attribute__((cleanup(peace_frame_cleanup))) = {&t_scope};
    return real_vfunc5(self, cmd, id);
}

// ---------------------------------------------------------------------------
// installation
// ---------------------------------------------------------------------------

typedef struct {
    int id;
    void *trampoline;
    int installed;
} peace_site;

// begin/end first so the scope hook can never run before its counterparts.
static peace_site g_sites[] = {
    {SITE_THEATRE_BEGIN, NULL, 0},
    {SITE_THEATRE_END, NULL, 0},
    {SITE_PEACE_VFUNC5, NULL, 0},
};
enum { PEACE_SITE_BEGIN, PEACE_SITE_END, PEACE_SITE_VFUNC5, PEACE_SITE_COUNT };

static void clear_reals(void) {
    real_theatre_begin = NULL;
    real_theatre_end = NULL;
    real_vfunc5 = NULL;
}

static void rollback(int upto) {
    for (int i = upto - 1; i >= 0; i--) {
        if (!g_sites[i].installed)
            continue;
        hoi4_shim_remove_site_hook(g_sites[i].id);
        g_sites[i].installed = 0;
        g_sites[i].trampoline = NULL;
    }
    clear_reals();
}

static void install_peace(void) {
    int group_ok = 1;
    for (int i = 0; i < PEACE_SITE_COUNT; i++) {
        if (!hoi4_shim_site_is_resolved(g_sites[i].id))
            group_ok = 0;
    }
    if (!group_ok) {
        hoi4_log(HOI4_LOG_WARN,
                 "peace: not all three sites resolved; batching left off");
        return;
    }

    hoi4_shim_sites_set_thunk(SITE_THEATRE_BEGIN,
                              (void *)peace_theatre_begin_thunk);
    hoi4_shim_sites_set_thunk(SITE_THEATRE_END,
                              (void *)peace_theatre_end_thunk);
    hoi4_shim_sites_set_thunk(SITE_PEACE_VFUNC5, (void *)peace_vfunc5_thunk);

    for (int i = 0; i < PEACE_SITE_COUNT; i++) {
        void *tramp = NULL;
        int r = hoi4_shim_install_site_hook(g_sites[i].id, &tramp);
        if (r != 0) {
            hoi4_log(HOI4_LOG_ERROR, "peace: %s: install failed (%d), rolling back",
                     hoi4_shim_site(g_sites[i].id)->name, r);
            rollback(i);
            return;
        }
        g_sites[i].trampoline = tramp;
        g_sites[i].installed = 1;
    }

    real_theatre_begin = (theatre_fn)g_sites[PEACE_SITE_BEGIN].trampoline;
    real_theatre_end = (theatre_fn)g_sites[PEACE_SITE_END].trampoline;
    real_vfunc5 = (peace_vfunc5_fn)g_sites[PEACE_SITE_VFUNC5].trampoline;
    hoi4_log(HOI4_LOG_INFO, "peace: batching hooks installed");
}

// ---------------------------------------------------------------------------
// lifecycle / report
// ---------------------------------------------------------------------------

__attribute__((constructor)) static void peace_init(void) {
    g_on_main_thread = pthread_main_np() != 0;
    const char *e = getenv("HOI4_SHIM_PATCH_PEACE");
    g_peace_enabled = e && atoi(e) != 0;
    if ((e = getenv("HOI4_SHIM_PEACE_STATS")))
        g_stats_enabled = atoi(e) != 0;

    hoi4_shim_sites_init();
    if (!g_peace_enabled)
        return;
    install_peace();
}

__attribute__((destructor)) static void peace_fini(void) {
    if (!g_stats_enabled)
        return;
    fprintf(stderr,
            "[hoi4-shim] peace: rounds=%llu inner_ends=%llu suppressed=%llu "
            "flushes=%llu rearmed=%llu max_batch=%llu\n",
            (unsigned long long)t_rounds, (unsigned long long)t_inner_ends,
            (unsigned long long)t_suppressed, (unsigned long long)t_flushes,
            (unsigned long long)t_rearmed, (unsigned long long)t_max_batch);
}

void hoi4_shim_report_peace(FILE *f) {
    fprintf(f,
            "peace:   rounds=%llu inner_ends=%llu suppressed=%llu flushes=%llu "
            "rearmed=%llu max_batch=%llu\n",
            (unsigned long long)t_rounds, (unsigned long long)t_inner_ends,
            (unsigned long long)t_suppressed, (unsigned long long)t_flushes,
            (unsigned long long)t_rearmed, (unsigned long long)t_max_batch);
}
