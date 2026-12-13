// Peace-conference batching: hold one theatre bundle across a
// CPeaceConference::Apply invocation.
//
// The game's bundle (0x100a674b0 begin / 0x100a67540 end) increments two
// counters and runs the rebuild only on the zero transition.  On the outermost
// Apply entry the shim issues one begin; on every exit (normal return or
// unwinding) it issues the matching end.  The game's own inner begin/end pairs
// still run, but they can no longer reach zero, so the rebuild fires once at
// our end instead of once per treaty/state flip.
//
// The game itself already opens one bundle inside the same Apply (begin at the
// end of sub_10125ef60, end at the end of sub_10125fb20), so the held reference
// only extends the deferral over the preparation phase that runs before the
// game's own begin.  The counters show whether that extension suppresses any
// rebuild and how many Apply rounds one conference performs.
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

// Apply ABI: rdi = this (CPeaceConference), esi = a bool (see sub_10124f620).
typedef void (*peace_apply_fn)(void *, int);
typedef void (*theatre_fn)(void);

static peace_apply_fn real_apply;
static theatre_fn real_theatre_begin;
static theatre_fn real_theatre_end;

// Shadow depth of the game's bundle counters.  begin/end always move the two
// real counters together, so one counter mirrors both.  Global because the
// counters are process globals; only the main thread batches.
static _Atomic unsigned g_depth;

// Main-thread only: the bundle counters are plain globals owned by the game
// thread, so an Apply on any other thread must pass straight through.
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

static void peace_apply_thunk(void *self, int arg) {
    if (!real_apply)
        return;
    if (!g_on_main_thread) {
        real_apply(self, arg);
        return;
    }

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
    real_apply(self, arg);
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
    {SITE_PEACE_APPLY, NULL, 0},
};
enum { PEACE_SITE_BEGIN, PEACE_SITE_END, PEACE_SITE_APPLY, PEACE_SITE_COUNT };

static void clear_reals(void) {
    real_theatre_begin = NULL;
    real_theatre_end = NULL;
    real_apply = NULL;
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

// ---------------------------------------------------------------------------
// rel32 mode: one caller anchor, two decoded callees
//
// The 0x20-byte window below is the only caller in __TEXT that calls the
// theatre begin and end bundle back to back:
//   +0x00  call begin   (E8 rel32)
//   +0x0c  call other   (E8 rel32, not decoded)
//   +0x11  call end     (E8 rel32)
// Decoding from the anchor replaces the two separate AOB scans for the
// callees.  If the anchor is missing or the decoded targets do not match the
// callee signatures, the normal AOB resolution is kept as the fallback.
// ---------------------------------------------------------------------------

enum {
    PEACE_REL32_SIG_LEN = 0x20,
    PEACE_REL32_BEGIN_OFF = 0x00,
    PEACE_REL32_END_OFF = 0x11
};

// clang-format off
static const unsigned char sig_peace_bundle_caller[PEACE_REL32_SIG_LEN] = {
    0xe8,0x84,0x21,0x90,0xff,0x49,0x8b,0xbe,0xc0,0x00,0x00,0x00,0xe8,0x78,0x24,0x01,
    0x00,0xe8,0x03,0x22,0x90,0xff,0x45,0x84,0xe4,0x0f,0x85,0xaf,0xfd,0xff,0xff,0x48};
static const unsigned char mask_peace_bundle_caller[PEACE_REL32_SIG_LEN] = {
    0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0x00,0x00,0x00,
    0x00,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff};
// clang-format on

static int try_rel32_resolve(void) {
    uintptr_t caller_vmaddr = 0;
    void *caller = NULL;
    size_t n = hoi4_shim_scan_main_text(
        sig_peace_bundle_caller, mask_peace_bundle_caller, PEACE_REL32_SIG_LEN,
        &caller_vmaddr, &caller);
    if (n != 1 || !caller)
        return 0;

    const unsigned char *p = (const unsigned char *)caller;
    uintptr_t begin = 0, end = 0;
    if (!hoi4_shim_decode_call_rel32(p + PEACE_REL32_BEGIN_OFF, &begin) ||
        !hoi4_shim_decode_call_rel32(p + PEACE_REL32_END_OFF, &end))
        return 0;

    const site_desc *db = hoi4_shim_site(SITE_THEATRE_BEGIN);
    const site_desc *de = hoi4_shim_site(SITE_THEATRE_END);
    if (!db || !de ||
        !hoi4_shim_sig_match((const void *)begin, db->sig, db->mask,
                             db->window_len) ||
        !hoi4_shim_sig_match((const void *)end, de->sig, de->mask,
                             de->window_len))
        return 0;

    hoi4_shim_sites_force_resolve(SITE_THEATRE_BEGIN, (void *)begin);
    hoi4_shim_sites_force_resolve(SITE_THEATRE_END, (void *)end);
    hoi4_log(HOI4_LOG_INFO,
             "peace: rel32 caller 0x%lx -> begin 0x%lx end 0x%lx",
             (unsigned long)caller_vmaddr, (unsigned long)begin,
             (unsigned long)end);
    return 1;
}

// Offline test helper: run the same anchor/decoder over a mapped game text
// segment (buffer offset == vmaddr - text_vmaddr) and return the decoded
// unslid addresses.
int hoi4_shim_test_peace_rel32(const unsigned char *text, size_t len,
                               uintptr_t text_vmaddr, uintptr_t *begin,
                               uintptr_t *end) {
    if (!text || !begin || !end)
        return 0;
    uintptr_t off = 0;
    size_t n = hoi4_shim_scan_masked(text, len, sig_peace_bundle_caller,
                                     mask_peace_bundle_caller,
                                     PEACE_REL32_SIG_LEN, &off);
    if (n != 1)
        return 0;
    const unsigned char *p = text + off;
    uintptr_t b = 0, e = 0;
    if (!hoi4_shim_decode_call_rel32(p + PEACE_REL32_BEGIN_OFF, &b) ||
        !hoi4_shim_decode_call_rel32(p + PEACE_REL32_END_OFF, &e))
        return 0;
    *begin = text_vmaddr + (uintptr_t)(b - (uintptr_t)text);
    *end = text_vmaddr + (uintptr_t)(e - (uintptr_t)text);
    return 1;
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
    hoi4_shim_sites_set_thunk(SITE_PEACE_APPLY, (void *)peace_apply_thunk);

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
    real_apply = (peace_apply_fn)g_sites[PEACE_SITE_APPLY].trampoline;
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
    if ((e = getenv("HOI4_SHIM_PEACE_REL32")) && atoi(e) != 0) {
        if (!try_rel32_resolve())
            hoi4_log(HOI4_LOG_WARN,
                     "peace: rel32 caller not found, keeping AOB resolution");
    }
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
