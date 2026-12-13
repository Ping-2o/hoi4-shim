// Dynamic render frame-skipping.  See render.h for the design and knobs.

#define _DARWIN_C_SOURCE

#include "render.h"

#include "hook.h"
#include "log.h"
#include "report.h"
#include "sites.h"

#include <dlfcn.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// limiter core (pure; shared by the live thunks and the offline test)
// ---------------------------------------------------------------------------

static uint64_t since_ns(uint64_t now, uint64_t then) {
    return now >= then ? now - then : 0;
}

static uint64_t period_ns(uint32_t fps) {
    return fps ? 1000000000ull / fps : 0;
}

int hoi4_shim_render_decide(const hoi4_render_policy *p,
                            const hoi4_render_clock *c,
                            hoi4_render_decision *out) {
    if (!p || !c || !out)
        return -1;
    memset(out, 0, sizeof *out);

    const uint64_t since_tick = since_ns(c->now_ns, c->last_tick_ns);
    const uint64_t since_input = since_ns(c->now_ns, c->last_input_ns);
    const uint64_t since_draw = since_ns(c->now_ns, c->last_draw_ns);

    // An armed boost window draws exactly one frame.  It is separate from
    // last_input_ns (which only feeds the quiet timer): the live layer
    // consumes boost_until_ns on this draw, so a stream of events cannot force
    // every frame.  boost_until_ns == 0 means no window is armed.
    if (p->input_boost_ms && c->boost_until_ns &&
        c->now_ns < c->boost_until_ns) {
        out->mode = HOI4_RENDER_MODE_BOOST;
        out->draw = 1;
        return 0;
    }

    // Simulation running: draw one frame out of every N, independent of how
    // long a frame takes.  A time-based cap is useless here: in the late game
    // a frame already costs more than 33 ms, so "since_draw >= 33 ms" was
    // always true and never skipped anything.  last_tick_ns == 0 means the tick
    // hook never fired yet, so time cannot be running.
    if (c->last_tick_ns &&
        since_tick < (uint64_t)p->tick_active_ms * 1000000ull) {
        uint32_t every = p->every < 1 ? 1 : (p->every > 4 ? 4 : p->every);
        out->mode = HOI4_RENDER_MODE_ACTIVE;
        out->target_fps = 0;
        out->interval_ns = 0;
        out->draw = every == 1 || (c->active_seq % every) == 0;
        return 0;
    }

    // Paused / slow speed.  Optionally drop to a very low rate once the user
    // has been idle long enough; any input leaves this mode immediately.
    if (p->quiet_enabled &&
        since_input >= (uint64_t)p->quiet_ms * 1000000ull) {
        out->mode = HOI4_RENDER_MODE_QUIET;
        out->target_fps = p->fps_quiet;
        out->interval_ns = period_ns(p->fps_quiet);
        out->draw = !c->have_drawn || since_draw >= out->interval_ns;
        return 0;
    }

    out->mode = HOI4_RENDER_MODE_FULL;
    out->target_fps = p->fps_full;
    out->draw = 1;
    return 0;
}

// NSEvent types (AppKit's NSEventType values, stable since 10.12).  The shim
// links only libobjc, so these are numeric here instead of AppKit constants.
enum {
    EV_LEFT_MOUSE_DOWN = 1,
    EV_LEFT_MOUSE_UP = 2,
    EV_RIGHT_MOUSE_DOWN = 3,
    EV_RIGHT_MOUSE_UP = 4,
    EV_MOUSE_MOVED = 5,
    EV_LEFT_MOUSE_DRAGGED = 6,
    EV_RIGHT_MOUSE_DRAGGED = 7,
    EV_MOUSE_ENTERED = 8,
    EV_MOUSE_EXITED = 9,
    EV_KEY_DOWN = 10,
    EV_KEY_UP = 11,
    EV_FLAGS_CHANGED = 12,
    EV_APPKIT_DEFINED = 13,
    EV_SYSTEM_DEFINED = 14,
    EV_APPLICATION_DEFINED = 15,
    EV_PERIODIC = 16,
    EV_CURSOR_UPDATE = 17,
    EV_ROTATE = 18,
    EV_SCROLL_WHEEL = 22,
    EV_OTHER_MOUSE_DOWN = 25,
    EV_OTHER_MOUSE_UP = 26,
    EV_OTHER_MOUSE_DRAGGED = 27,
    EV_MAGNIFY = 30,
    EV_SWIPE = 31
};

int hoi4_shim_input_classify(uint64_t event_type, double delta_x,
                             double delta_y) {
    switch (event_type) {
    // Motion only counts when the pointer actually moved.  AppKit delivers
    // mouse-moved events continuously (and the game polls them), so a
    // zero-delta event is not user activity.
    case EV_MOUSE_MOVED:
    case EV_LEFT_MOUSE_DRAGGED:
    case EV_RIGHT_MOUSE_DRAGGED:
    case EV_OTHER_MOUSE_DRAGGED:
        return delta_x != 0.0 || delta_y != 0.0;
    // A scroll phase event can also carry a zero delta; require movement.
    case EV_SCROLL_WHEEL:
        return delta_x != 0.0 || delta_y != 0.0;
    case EV_LEFT_MOUSE_DOWN:
    case EV_LEFT_MOUSE_UP:
    case EV_RIGHT_MOUSE_DOWN:
    case EV_RIGHT_MOUSE_UP:
    case EV_OTHER_MOUSE_DOWN:
    case EV_OTHER_MOUSE_UP:
        return 1;
    // Key down (including repeats) is real; key up, modifier changes and the
    // periodic/app-defined housekeeping events are not.
    case EV_KEY_DOWN:
        return 1;
    case EV_ROTATE:
    case EV_MAGNIFY:
    case EV_SWIPE:
        return 1;
    default:
        return 0;
    }
}

int hoi4_shim_boost_arm(uint64_t now_ns, uint64_t boost_until_ns,
                        uint64_t last_arm_ns, uint32_t boost_ms) {
    if (!boost_ms)
        return 0;
    // Never extend a window that is still active: a burst of events can keep
    // the boost alive for at most the window it armed.
    if (boost_until_ns && now_ns < boost_until_ns)
        return 0;
    // After a window was consumed (boost_until_ns cleared on the boosted
    // frame) the next arm waits a full window from the previous one.
    if (last_arm_ns && since_ns(now_ns, last_arm_ns) <
                           (uint64_t)boost_ms * 1000000ull)
        return 0;
    return 1;
}

// ---------------------------------------------------------------------------
// live state
// ---------------------------------------------------------------------------

static hoi4_render_policy g_policy;
static int g_enabled;
static int g_stats;
static int g_rollback_at_exit;

static _Atomic uint64_t g_last_tick_ns;
static _Atomic uint64_t g_last_input_ns;   // last genuine input (quiet timer)
static _Atomic uint64_t g_boost_until_ns;  // armed boost window, consumed on draw
static _Atomic uint64_t g_last_arm_ns;     // last time a window was armed
static _Atomic uint64_t g_last_draw_ns;
static _Atomic uint32_t g_active_seq;
static _Atomic int g_have_drawn;

static _Atomic uint64_t g_drawn;
static _Atomic uint64_t g_skipped;
static _Atomic uint64_t g_boost;
static _Atomic uint64_t g_active_draw;
static _Atomic uint64_t g_active_skip;
static _Atomic uint64_t g_quiet_draw;
static _Atomic uint64_t g_quiet_skip;
static _Atomic uint64_t g_full_draw;
static _Atomic uint64_t g_tick_calls;
static _Atomic uint64_t g_input_events;  // every event seen by any source
static _Atomic uint64_t g_input_stamps;  // events that counted as activity
static _Atomic uint64_t g_tick_stamps;
static _Atomic uint64_t g_prev_render_ns;  // last Render entry, for frame cost
static _Atomic uint64_t g_frame_total_ns;  // sum of frame intervals
static _Atomic uint64_t g_frame_samples;   // number of frame intervals
static _Atomic int g_swizzle_ok;

// Deferred sendEvent: install.  0 = pending, 1 = one thread is installing,
// 2 = installed.  Only the main thread may attempt it, and only after AppKit
// has initialized (see maybe_install_send_event_swizzle()).
enum {
    SWIZZLE_PENDING = 0,
    SWIZZLE_INSTALLING = 1,
    SWIZZLE_DONE = 2
};
static _Atomic int g_swizzle_state;
static Class g_swizzle_class; // kept for rollback; never re-looked-up
static int g_swizzle_fail_logged;

static const int g_ids[] = {SITE_RENDER_FRAME, SITE_TICK_HOURLY, SITE_INPUT_MOUSE,
                            SITE_INPUT_KEY};
enum { SITE_N = sizeof g_ids / sizeof g_ids[0] };
static int g_installed[SITE_N];

typedef uint64_t (*tramp6)(void *, void *, void *, void *, void *, void *);

static void maybe_install_send_event_swizzle(void);

static tramp6 g_render_tramp;
static tramp6 g_tick_tramp;
static tramp6 g_input_mouse_tramp;
static tramp6 g_input_key_tramp;
static tramp6 g_worker_tramp;
static int g_worker_hooked;

// CTaskThread::Run starts 0x83 bytes before the WORKER_INC patch window
// (0x102a16db0 vs 0x102a16e33), so the entry is derived from the already
// resolved site instead of a new signature.  The copied prologue is 15 bytes
// of whole instructions; the offline test verifies both against the binary.
enum { WORKER_ENTRY_DELTA = 0x83, WORKER_ENTRY_COPY = 15 };
static const unsigned char worker_entry_prologue[WORKER_ENTRY_COPY] = {
    0x55, 0x48, 0x89, 0xe5, 0x41, 0x57, 0x41, 0x56, 0x41,
    0x54, 0x53, 0x48, 0x83, 0xec, 0x10};

// ---------------------------------------------------------------------------
// thunks
//
// Every thunk keeps the six integer argument registers (and, through musttail,
// the caller's stack arguments) intact while it stamps or decides, then jumps
// back into the original prologue in the trampoline.  None of the hooked
// functions takes floating-point arguments at entry.
// ---------------------------------------------------------------------------

static int render_should_skip(void) {
    uint64_t now = hoi4_shim_now_ns();

    // Average frame interval, kept for the estimated saved-ms counter.  Every
    // Render entry (drawn or skipped) contributes one interval; skipping a
    // frame saves roughly one interval of main-thread work in the late game,
    // where a frame already costs more than a 30 FPS period.
    uint64_t prev =
        atomic_exchange_explicit(&g_prev_render_ns, now, memory_order_relaxed);
    if (prev && now > prev) {
        atomic_fetch_add_explicit(&g_frame_total_ns, now - prev,
                                  memory_order_relaxed);
        atomic_fetch_add_explicit(&g_frame_samples, 1, memory_order_relaxed);
    }

    hoi4_render_clock c;
    c.now_ns = now;
    c.last_tick_ns = atomic_load_explicit(&g_last_tick_ns, memory_order_relaxed);
    c.last_input_ns =
        atomic_load_explicit(&g_last_input_ns, memory_order_relaxed);
    c.boost_until_ns =
        atomic_load_explicit(&g_boost_until_ns, memory_order_relaxed);
    c.last_draw_ns = atomic_load_explicit(&g_last_draw_ns, memory_order_relaxed);
    c.active_seq = atomic_load_explicit(&g_active_seq, memory_order_relaxed);
    c.have_drawn = atomic_load_explicit(&g_have_drawn, memory_order_relaxed);

    hoi4_render_decision d;
    if (hoi4_shim_render_decide(&g_policy, &c, &d) != 0)
        return 0;

    switch (d.mode) {
    case HOI4_RENDER_MODE_BOOST:
        atomic_fetch_add_explicit(&g_boost, 1, memory_order_relaxed);
        // Input resets the ratio so the next active frame draws immediately.
        atomic_store_explicit(&g_active_seq, 0, memory_order_relaxed);
        // One-shot: consume the window so the rest of it runs on the ratio.
        atomic_store_explicit(&g_boost_until_ns, 0, memory_order_relaxed);
        break;
    case HOI4_RENDER_MODE_ACTIVE:
        atomic_fetch_add_explicit(&g_active_draw, d.draw, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_active_skip, !d.draw, memory_order_relaxed);
        atomic_store_explicit(&g_active_seq, c.active_seq + 1,
                              memory_order_relaxed);
        break;
    case HOI4_RENDER_MODE_QUIET:
        atomic_fetch_add_explicit(&g_quiet_draw, d.draw, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_quiet_skip, !d.draw, memory_order_relaxed);
        atomic_store_explicit(&g_active_seq, 0, memory_order_relaxed);
        break;
    default:
        atomic_fetch_add_explicit(&g_full_draw, 1, memory_order_relaxed);
        atomic_store_explicit(&g_active_seq, 0, memory_order_relaxed);
        break;
    }

    if (d.draw) {
        atomic_store_explicit(&g_last_draw_ns, now, memory_order_relaxed);
        atomic_store_explicit(&g_have_drawn, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_drawn, 1, memory_order_relaxed);
        return 0;
    }
    atomic_fetch_add_explicit(&g_skipped, 1, memory_order_relaxed);
    return 1;
}

static uint64_t thunk_render(void *a, void *b, void *c, void *d, void *e,
                             void *f) {
    maybe_install_send_event_swizzle();
    if (g_enabled && render_should_skip())
        return 0;
    [[clang::musttail]] return g_render_tramp(a, b, c, d, e, f);
}

static void stamp_tick(void) {
    atomic_store_explicit(&g_last_tick_ns, hoi4_shim_now_ns(),
                          memory_order_relaxed);
    atomic_fetch_add_explicit(&g_tick_stamps, 1, memory_order_relaxed);
}

// A classified event: stamp the quiet timer and arm one boost window.
static void note_input_activity(void) {
    uint64_t now = hoi4_shim_now_ns();
    atomic_store_explicit(&g_last_input_ns, now, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_input_stamps, 1, memory_order_relaxed);

    uint64_t until =
        atomic_load_explicit(&g_boost_until_ns, memory_order_relaxed);
    uint64_t last_arm =
        atomic_load_explicit(&g_last_arm_ns, memory_order_relaxed);
    if (!hoi4_shim_boost_arm(now, until, last_arm, g_policy.input_boost_ms))
        return;
    uint64_t wanted = now + (uint64_t)g_policy.input_boost_ms * 1000000ull;
    if (atomic_compare_exchange_strong_explicit(
            &g_boost_until_ns, &until, wanted, memory_order_relaxed,
            memory_order_relaxed))
        atomic_store_explicit(&g_last_arm_ns, now, memory_order_relaxed);
}

// NSEvent accessors.  No AppKit headers/symbols: selectors are looked up by
// name and objc_msgSend does the dispatch (sendEvent: only runs once AppKit is
// up, so the classes and ABI are the real ones).
typedef struct {
    double x, y;
} hoi4_point;

static SEL g_sel_type;
static SEL g_sel_delta_x;
static SEL g_sel_delta_y;
static SEL g_sel_location;
static hoi4_point g_last_mouse;
static int g_have_mouse;

static void init_event_selectors(void) {
    if (g_sel_type)
        return;
    g_sel_type = sel_registerName("type");
    g_sel_delta_x = sel_registerName("deltaX");
    g_sel_delta_y = sel_registerName("deltaY");
    g_sel_location = sel_registerName("locationInWindow");
}

static int event_is_activity(id event) {
    if (!event)
        return 0;
    init_event_selectors();
    uint64_t type =
        (uint64_t)((unsigned long (*)(id, SEL))objc_msgSend)(event, g_sel_type);
    double dx = 0.0, dy = 0.0;
    switch (type) {
    case EV_MOUSE_MOVED:
    case EV_LEFT_MOUSE_DRAGGED:
    case EV_RIGHT_MOUSE_DRAGGED:
    case EV_OTHER_MOUSE_DRAGGED: {
        dx = ((double (*)(id, SEL))objc_msgSend)(event, g_sel_delta_x);
        dy = ((double (*)(id, SEL))objc_msgSend)(event, g_sel_delta_y);
        if (dx != 0.0 || dy != 0.0)
            return 1;
        // Some paths report a zero delta even when the pointer moved: fall
        // back to the window position and compare with the last one.
        hoi4_point p =
            ((hoi4_point(*)(id, SEL))objc_msgSend)(event, g_sel_location);
        int moved =
            g_have_mouse && (p.x != g_last_mouse.x || p.y != g_last_mouse.y);
        g_last_mouse = p;
        g_have_mouse = 1;
        return moved;
    }
    case EV_SCROLL_WHEEL:
        dx = ((double (*)(id, SEL))objc_msgSend)(event, g_sel_delta_x);
        dy = ((double (*)(id, SEL))objc_msgSend)(event, g_sel_delta_y);
        break;
    default:
        break;
    }
    return hoi4_shim_input_classify(type, dx, dy);
}

static uint64_t thunk_tick(void *a, void *b, void *c, void *d, void *e,
                           void *f) {
    stamp_tick();
    atomic_fetch_add_explicit(&g_tick_calls, 1, memory_order_relaxed);
    [[clang::musttail]] return g_tick_tramp(a, b, c, d, e, f);
}

// CTaskThread::Run entry: derived from WORKER_INC, not a separate signature.
static uint64_t thunk_worker_run(void *a, void *b, void *c, void *d, void *e,
                                 void *f) {
    stamp_tick();
    [[clang::musttail]] return g_worker_tramp(a, b, c, d, e, f);
}

// SDL Cocoa fallback.  Both handlers take the NSEvent as their second
// argument in the 1.17 build: 0x102517d54 `movq %rsi, %rbx` then
// `-[NSEvent type]`, and 0x102514c9d `movq %rsi, %rbx` then
// `-[NSEvent keyCode]`.  Classify them exactly like the sendEvent: swizzle.
static uint64_t thunk_input_mouse(void *a, void *b, void *c, void *d, void *e,
                                  void *f) {
    atomic_fetch_add_explicit(&g_input_events, 1, memory_order_relaxed);
    if (event_is_activity((id)b))
        note_input_activity();
    [[clang::musttail]] return g_input_mouse_tramp(a, b, c, d, e, f);
}

static uint64_t thunk_input_key(void *a, void *b, void *c, void *d, void *e,
                                void *f) {
    atomic_fetch_add_explicit(&g_input_events, 1, memory_order_relaxed);
    if (event_is_activity((id)b))
        note_input_activity();
    [[clang::musttail]] return g_input_key_tramp(a, b, c, d, e, f);
}

// ---------------------------------------------------------------------------
// objc swizzle: -[NSApplication sendEvent:] is the single funnel for mouse
// move/click/scroll/key events.  A direct IMP call avoids objc_msgSend and the
// saved implementation is restored by hoi4_shim_render_rollback().
// ---------------------------------------------------------------------------

static void (*g_orig_send_event)(id, SEL, id);

static void send_event_replacement(id self, SEL _cmd, id event) {
    atomic_fetch_add_explicit(&g_input_events, 1, memory_order_relaxed);
    if (event_is_activity(event))
        note_input_activity();
    if (g_orig_send_event)
        g_orig_send_event(self, _cmd, event);
}

static SEL swizzle_alias_sel(void) {
    return sel_registerName("hoi4_shim_swizzled_event:");
}

int hoi4_shim_swizzle_exchange(void *cls, const char *sel_name,
                               void *replacement, void **original) {
    if (!cls || !sel_name || !replacement)
        return -1;
    Class c = (Class)cls;
    SEL sel = sel_registerName(sel_name);
    Method m = class_getInstanceMethod(c, sel);
    if (!m)
        return -1;

    IMP orig = method_getImplementation(m);
    SEL alias = swizzle_alias_sel();
    Method am = class_getInstanceMethod(c, alias);
    if (!am) {
        if (!class_addMethod(c, alias, (IMP)replacement,
                             method_getTypeEncoding(m)))
            return -2;
        am = class_getInstanceMethod(c, alias);
    }
    if (!am)
        return -2;
    if (method_getImplementation(m) == (IMP)replacement)
        return -3; // already swizzled

    method_exchangeImplementations(m, am);
    if (original)
        *original = (void *)orig;
    return 0;
}

int hoi4_shim_swizzle_restore(void *cls, const char *sel_name) {
    if (!cls || !sel_name)
        return -1;
    Class c = (Class)cls;
    Method m = class_getInstanceMethod(c, sel_registerName(sel_name));
    Method am = class_getInstanceMethod(c, swizzle_alias_sel());
    if (!m || !am)
        return -1;
    method_exchangeImplementations(m, am);
    return 0;
}

static int install_send_event_swizzle(void) {
    // Never call objc_getClass() before AppKit has initialized: merely looking
    // up NSApplication can run +[NSApplication initialize], which recurses in
    // malloc when the mimalloc zone is already installed.  NSApp is a plain
    // AppKit global, so reading it through dlsym() sends no message at all.
    id *nsapp = (id *)dlsym(RTLD_DEFAULT, "NSApp");
    if (!nsapp || !*nsapp) {
        if (!g_swizzle_fail_logged) {
            hoi4_log(HOI4_LOG_DEBUG,
                     "render: NSApp not ready, deferring sendEvent: swizzle");
            g_swizzle_fail_logged = 1;
        }
        return -1;
    }
    void *cls = (void *)objc_getClass("NSApplication");
    if (!cls) {
        if (!g_swizzle_fail_logged) {
            hoi4_log(HOI4_LOG_WARN,
                     "render: NSApplication not loaded, SDL input hooks stay");
            g_swizzle_fail_logged = 1;
        }
        return -1;
    }
    int r = hoi4_shim_swizzle_exchange(cls, "sendEvent:",
                                      (void *)send_event_replacement,
                                      (void **)&g_orig_send_event);
    if (r != 0) {
        if (!g_swizzle_fail_logged) {
            hoi4_log(HOI4_LOG_WARN,
                     "render: sendEvent: swizzle failed (%d), SDL input hooks "
                     "stay",
                     r);
            g_swizzle_fail_logged = 1;
        }
        return -1;
    }
    g_swizzle_class = (Class)cls;
    atomic_store(&g_swizzle_ok, 1);
    hoi4_log(HOI4_LOG_INFO, "render: swizzled -[NSApplication sendEvent:]");
    return 0;
}

static void uninstall_one(int idx);

// Runs from the render-frame thunk once AppKit is up.  The SDL mouse/key hooks
// are installed first and stay in place until this succeeds, so input keeps
// working while the swizzle is pending or unavailable.
static void maybe_install_send_event_swizzle(void) {
    if (!g_enabled)
        return;
    if (atomic_load_explicit(&g_swizzle_state, memory_order_acquire) ==
        SWIZZLE_DONE)
        return;
    // sendEvent: is a main-thread method; never touch AppKit elsewhere.
    if (!pthread_main_np())
        return;

    int expected = SWIZZLE_PENDING;
    if (!atomic_compare_exchange_strong_explicit(
            &g_swizzle_state, &expected, SWIZZLE_INSTALLING,
            memory_order_acq_rel, memory_order_acquire))
        return;

    if (install_send_event_swizzle() == 0) {
        // sendEvent: now sees every event.  Drop the SDL fallbacks; we are on
        // the main thread, so no input thunk can be executing right now.
        uninstall_one(2);
        uninstall_one(3);
        g_input_mouse_tramp = NULL;
        g_input_key_tramp = NULL;
        atomic_store_explicit(&g_swizzle_state, SWIZZLE_DONE,
                              memory_order_release);
    } else {
        // Keep the fallback and try again on a later frame (NSApp may not
        // exist yet during very early frames).
        atomic_store_explicit(&g_swizzle_state, SWIZZLE_PENDING,
                              memory_order_release);
    }
}

// ---------------------------------------------------------------------------
// configuration / installation
// ---------------------------------------------------------------------------

static uint32_t env_u32(const char *name, uint32_t def) {
    const char *e = getenv(name);
    if (!e || !*e)
        return def;
    char *end = NULL;
    unsigned long v = strtoul(e, &end, 0);
    if (end == e || v > 0xfffffffful)
        return def;
    return (uint32_t)v;
}

static int env_flag(const char *name, int def) {
    const char *e = getenv(name);
    return e && *e ? atoi(e) != 0 : def;
}

static int install_one(int idx, void *thunk, tramp6 *slot) {
    int id = g_ids[idx];
    hoi4_shim_sites_set_thunk(id, thunk);
    int r = hoi4_shim_near_hook_install(id);
    if (r != 0) {
        hoi4_log(HOI4_LOG_WARN, "render: %s: not installed (%d), staying native",
                 hoi4_shim_site(id)->name, r);
        return -1;
    }
    *slot = (tramp6)hoi4_shim_near_hook_original(id);
    if (!*slot) {
        hoi4_shim_near_hook_uninstall(id);
        hoi4_log(HOI4_LOG_WARN, "render: %s: no trampoline, staying native",
                 hoi4_shim_site(id)->name);
        return -1;
    }
    g_installed[idx] = 1;
    return 0;
}

static void uninstall_one(int idx) {
    if (!g_installed[idx])
        return;
    hoi4_shim_near_hook_uninstall(g_ids[idx]);
    g_installed[idx] = 0;
}

// Hook the worker-loop entry derived from the resolved WORKER_INC site.  The
// hourly tick hook stays installed as the fallback; this just adds a second,
// cheaper activity anchor that does not need its own signature.
static int install_worker_entry(void) {
    const site_resolution *res = hoi4_shim_site_resolution(SITE_WORKER_INC);
    if (!res || !res->target || res->vmaddr < WORKER_ENTRY_DELTA) {
        hoi4_log(HOI4_LOG_DEBUG,
                 "render: WORKER_INC unresolved, keeping hourly tick only");
        return -1;
    }
    if (!hoi4_shim_unslid_in_main_image(res->vmaddr - WORKER_ENTRY_DELTA,
                                       WORKER_ENTRY_COPY)) {
        hoi4_log(HOI4_LOG_WARN,
                 "render: worker entry outside the main image, keeping hourly");
        return -1;
    }
    unsigned char *entry =
        (unsigned char *)res->target - WORKER_ENTRY_DELTA;
    if (memcmp(entry, worker_entry_prologue, WORKER_ENTRY_COPY) != 0) {
        hoi4_log(HOI4_LOG_WARN,
                 "render: worker entry prologue mismatch, keeping hourly tick");
        return -1;
    }
    int r = hoi4_shim_near_hook_install_raw(
        entry, worker_entry_prologue, NULL, WORKER_ENTRY_COPY,
        WORKER_ENTRY_COPY, (void *)thunk_worker_run, (void **)&g_worker_tramp);
    if (r != 0) {
        hoi4_log(HOI4_LOG_WARN,
                 "render: worker entry hook failed (%d), keeping hourly tick",
                 r);
        return -1;
    }
    g_worker_hooked = 1;
    return 0;
}

void hoi4_shim_render_rollback(void) {
    for (int i = SITE_N - 1; i >= 0; i--) {
        if (!g_installed[i])
            continue;
        hoi4_shim_near_hook_uninstall(g_ids[i]);
        g_installed[i] = 0;
    }
    if (g_worker_hooked) {
        hoi4_shim_near_hook_uninstall_raw();
        g_worker_hooked = 0;
    }
    if (atomic_load(&g_swizzle_ok)) {
        if (g_swizzle_class)
            hoi4_shim_swizzle_restore(g_swizzle_class, "sendEvent:");
        g_swizzle_class = Nil;
        g_orig_send_event = NULL;
        atomic_store(&g_swizzle_ok, 0);
        atomic_store(&g_swizzle_state, SWIZZLE_PENDING);
    }
    g_render_tramp = NULL;
    g_tick_tramp = NULL;
    g_input_mouse_tramp = NULL;
    g_input_key_tramp = NULL;
    g_worker_tramp = NULL;
}

__attribute__((constructor)) static void render_init(void) {
    g_policy.tick_active_ms = env_u32("HOI4_SHIM_RENDER_TICK_MS", 80);
    g_policy.input_boost_ms = env_u32("HOI4_SHIM_RENDER_INPUT_MS", 100);
    g_policy.quiet_ms = env_u32("HOI4_SHIM_RENDER_QUIET_MS", 2000);
    uint32_t every = env_u32("HOI4_SHIM_RENDER_EVERY", 2);
    g_policy.every = every < 1 ? 1 : (every > 4 ? 4 : every);
    g_policy.fps_quiet = env_u32("HOI4_SHIM_RENDER_QUIET_FPS", 15);
    g_policy.fps_full = 60;
    g_policy.quiet_enabled = env_flag("HOI4_SHIM_RENDER_QUIET", 0);
    g_stats = env_flag("HOI4_SHIM_RENDER_STATS", 0);
    g_rollback_at_exit = env_flag("HOI4_SHIM_RENDER_ROLLBACK", 0);

    // Off by default: the 1946 profile has no clean A/B yet (docs/PROFILE_1946.md).
    const char *e = getenv("HOI4_SHIM_PATCH_RENDER");
    g_enabled = e && *e ? atoi(e) != 0 : 0;

    hoi4_shim_sites_init();
    // The thunks are assigned even when the layer is disabled: the offline
    // hook test installs a synthetic render site itself.
    hoi4_shim_sites_set_thunk(SITE_RENDER_FRAME, (void *)thunk_render);
    hoi4_shim_sites_set_thunk(SITE_TICK_HOURLY, (void *)thunk_tick);
    hoi4_shim_sites_set_thunk(SITE_INPUT_MOUSE, (void *)thunk_input_mouse);
    hoi4_shim_sites_set_thunk(SITE_INPUT_KEY, (void *)thunk_input_key);
    if (!g_enabled) {
        hoi4_log(HOI4_LOG_INFO, "render: disabled by HOI4_SHIM_PATCH_RENDER");
        return;
    }

    int ok = 0;
    ok += install_one(0, (void *)thunk_render, &g_render_tramp) == 0;
    ok += install_one(1, (void *)thunk_tick, &g_tick_tramp) == 0;
    // The SDL mouse/key hooks are the fallback and are installed first.  The
    // sendEvent: swizzle is deferred to the first main-thread render frame
    // (maybe_install_send_event_swizzle) because touching NSApplication from a
    // constructor can run +[NSApplication initialize] before AppKit's run loop
    // exists, which recurses in malloc under the mimalloc zone.
    ok += install_one(2, (void *)thunk_input_mouse, &g_input_mouse_tramp) == 0;
    ok += install_one(3, (void *)thunk_input_key, &g_input_key_tramp) == 0;
    install_worker_entry();

    hoi4_log(HOI4_LOG_INFO,
             "render: %d/%d hooks installed, swizzle=deferred worker=%d "
             "(active<=%u ms draw 1/%u, input<=%u ms boost, quiet=%d/%u ms "
             "cap=%u fps)",
             ok, SITE_N, g_worker_hooked, g_policy.tick_active_ms,
             g_policy.every, g_policy.input_boost_ms, g_policy.quiet_enabled,
             g_policy.quiet_ms, g_policy.fps_quiet);
}

// Estimated main-thread time saved: skipped frames * average frame interval.
static uint64_t render_saved_ms(void) {
    uint64_t samples =
        atomic_load_explicit(&g_frame_samples, memory_order_relaxed);
    if (!samples)
        return 0;
    uint64_t avg_ns =
        atomic_load_explicit(&g_frame_total_ns, memory_order_relaxed) / samples;
    uint64_t skipped = atomic_load_explicit(&g_skipped, memory_order_relaxed);
    return skipped * avg_ns / 1000000ull;
}

__attribute__((destructor)) static void render_fini(void) {
    if (g_stats) {
        fprintf(stderr,
                "[hoi4-shim] render: drawn=%llu skipped=%llu boost=%llu "
                "active=%llu/%llu quiet=%llu/%llu full=%llu ticks=%llu "
                "input_events=%llu input_stamps=%llu tick_stamps=%llu "
                "saved_ms=%llu swizzle=%d\n",
                (unsigned long long)g_drawn, (unsigned long long)g_skipped,
                (unsigned long long)g_boost, (unsigned long long)g_active_draw,
                (unsigned long long)g_active_skip,
                (unsigned long long)g_quiet_draw,
                (unsigned long long)g_quiet_skip,
                (unsigned long long)g_full_draw,
                (unsigned long long)g_tick_calls,
                (unsigned long long)g_input_events,
                (unsigned long long)g_input_stamps,
                (unsigned long long)g_tick_stamps,
                (unsigned long long)render_saved_ms(),
                atomic_load(&g_swizzle_ok));
    }
    if (g_rollback_at_exit)
        hoi4_shim_render_rollback();
}

void hoi4_shim_report_render(FILE *f) {
    fprintf(f,
            "render:  drawn=%llu skipped=%llu boost=%llu active=%llu/%llu "
            "quiet=%llu/%llu full=%llu ticks=%llu input_events=%llu "
            "input_stamps=%llu tick_stamps=%llu saved_ms=%llu swizzle=%d\n",
            (unsigned long long)g_drawn, (unsigned long long)g_skipped,
            (unsigned long long)g_boost, (unsigned long long)g_active_draw,
            (unsigned long long)g_active_skip, (unsigned long long)g_quiet_draw,
            (unsigned long long)g_quiet_skip, (unsigned long long)g_full_draw,
            (unsigned long long)g_tick_calls,
            (unsigned long long)g_input_events,
            (unsigned long long)g_input_stamps,
            (unsigned long long)g_tick_stamps,
            (unsigned long long)render_saved_ms(),
            atomic_load(&g_swizzle_ok));
}

// ---------------------------------------------------------------------------
// offline test glue (exported for test_hook)
// ---------------------------------------------------------------------------

// Bind the render thunk to the trampoline of a hook installed by
// hoi4_shim_test_hook().
void hoi4_shim_test_render_bind(void) {
    g_render_tramp = (tramp6)hoi4_shim_near_hook_original(SITE_RENDER_FRAME);
}

// Feed one event through the same classification and stamp path as
// sendEvent:, without AppKit.
void hoi4_shim_test_input_event(uint64_t event_type, double delta_x,
                                double delta_y) {
    atomic_fetch_add_explicit(&g_input_events, 1, memory_order_relaxed);
    if (hoi4_shim_input_classify(event_type, delta_x, delta_y))
        note_input_activity();
}

uint64_t hoi4_shim_test_last_input_ns(void) {
    return atomic_load_explicit(&g_last_input_ns, memory_order_relaxed);
}

uint64_t hoi4_shim_test_boost_until_ns(void) {
    return atomic_load_explicit(&g_boost_until_ns, memory_order_relaxed);
}

uint64_t hoi4_shim_test_input_stamps(void) {
    return atomic_load_explicit(&g_input_stamps, memory_order_relaxed);
}

// mode 0: fresh clock (draw), 1: active and just drew (skip),
// 2: input just happened (boost/draw).
void hoi4_shim_test_render_force(int mode) {
    uint64_t now = hoi4_shim_now_ns();
    if (mode == 1) {
        atomic_store(&g_last_tick_ns, now);
        atomic_store(&g_last_draw_ns, now);
        atomic_store(&g_boost_until_ns, 0);
        // Second active frame with the default EVERY=2: the ratio skips it.
        atomic_store(&g_active_seq, 1);
        atomic_store(&g_have_drawn, 1);
    } else if (mode == 2) {
        atomic_store(&g_last_tick_ns, now);
        atomic_store(&g_last_input_ns, now);
        atomic_store(&g_boost_until_ns,
                     now + (uint64_t)g_policy.input_boost_ms * 1000000ull);
        atomic_store(&g_last_arm_ns, now);
        atomic_store(&g_last_draw_ns, now);
        atomic_store(&g_active_seq, 0);
        atomic_store(&g_have_drawn, 1);
    } else {
        atomic_store(&g_last_tick_ns, 0);
        atomic_store(&g_last_input_ns, 0);
        atomic_store(&g_boost_until_ns, 0);
        atomic_store(&g_last_arm_ns, 0);
        atomic_store(&g_last_draw_ns, 0);
        atomic_store(&g_active_seq, 0);
        atomic_store(&g_have_drawn, 0);
    }
}
