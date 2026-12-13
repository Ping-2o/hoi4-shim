// Dynamic render frame-skipping for hoi4-shim.
//
// The render stage of CInGameIdler (vtable slot 31, 0x100678f00 in the 1.17
// build) draws one visual frame.  It sits above the 2D UI tree and every GL
// submit, and it is called once per frame from CInGameIdler::Idle.  The Cocoa
// event pump and the SDL audio callback are outside it, so returning early
// from it never blocks input or audio.
//
// The throttle only reacts to what the game itself does:
//   * a hook on the hourly simulation tick stamps g_last_tick_ns.  A tick in
//     the last 80 ms means time is running.
//   * -[NSApplication sendEvent:] is swizzled (objc runtime) and stamps
//     g_last_input_ns for every mouse move/click/scroll/key event.  If the
//     class or selector is absent, the SDL Cocoa mouse/key hooks are the
//     fallback.
// No speed/pause memory is read.
//
// Modes (HOI4_SHIM_PATCH_RENDER=1):
//   active   (tick < 80 ms ago)          draw every Nth frame (default N=2)
//   input    (input < 100 ms ago)        draw immediately, resets the counter
//   quiet    (optional, paused 2 s)      cap at 15 FPS
//   full     (paused / speed 1-3)        no cap (draw every frame)
//
// The active skip is a ratio, not a time window: late-game frames already take
// longer than any 30 FPS period, so a time-based cap never skipped one.  A
// ratio always frees every other frame for the simulation.
//
// Env:
//   HOI4_SHIM_PATCH_RENDER=0|1        enable/disable the layer (default 0:
//                                     no clean A/B yet, see docs/PROFILE_1946.md)
//   HOI4_SHIM_RENDER_EVERY           active draw ratio, clamped 1-4 (default 2)
//   HOI4_SHIM_RENDER_QUIET_FPS       quiet cap (default 15)
//   HOI4_SHIM_RENDER_TICK_MS         tick-active window (default 80)
//   HOI4_SHIM_RENDER_INPUT_MS        input boost window (default 100)
//   HOI4_SHIM_RENDER_QUIET=0|1       enable quiet mode (default 0)
//   HOI4_SHIM_RENDER_QUIET_MS        idle time before quiet (default 2000)
//   HOI4_SHIM_RENDER_ROLLBACK=1      restore hook bytes at exit
//   HOI4_SHIM_RENDER_STATS=1        print counters at exit

#ifndef HOI4_SHIM_RENDER_H
#define HOI4_SHIM_RENDER_H

#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    HOI4_RENDER_MODE_ACTIVE = 0,
    HOI4_RENDER_MODE_BOOST,
    HOI4_RENDER_MODE_QUIET,
    HOI4_RENDER_MODE_FULL
} hoi4_render_mode;

typedef struct {
    uint32_t tick_active_ms; // recent tick => simulation is running
    uint32_t input_boost_ms; // recent input => always draw
    uint32_t quiet_ms;       // idle time before quiet mode
    uint32_t every;          // active draw ratio: draw 1 of every N (1-4)
    uint32_t fps_quiet;      // cap while quiet
    uint32_t fps_full;       // nominal rate when paused
    int quiet_enabled;
} hoi4_render_policy;

typedef struct {
    uint64_t now_ns;
    uint64_t last_tick_ns;
    uint64_t last_input_ns;
    uint64_t last_draw_ns;
    uint32_t active_seq; // active-mode frames since the last boost/reset
    int have_drawn;
} hoi4_render_clock;

typedef struct {
    int draw;             // 1 draw this frame, 0 skip it
    hoi4_render_mode mode;
    uint32_t target_fps;  // 0 = uncapped / ratio-based
    uint64_t interval_ns; // time threshold for the capped (quiet) mode
} hoi4_render_decision;

// Pure limiter step.  Exported so the offline test can drive it with a fake
// clock; the live thunks call the same function.
int hoi4_shim_render_decide(const hoi4_render_policy *policy,
                            const hoi4_render_clock *clk,
                            hoi4_render_decision *out);

// Per-layer run-summary section.
void hoi4_shim_report_render(FILE *f);

// Restore the original bytes of every installed render hook.
void hoi4_shim_render_rollback(void);

// Generic method swizzle used for -[NSApplication sendEvent:] and by the
// offline ObjC test.  `cls` is a Class, `replacement` an IMP; *original (when
// non-NULL) receives the IMP that was installed before the exchange.
// Returns 0 on success, -1 for bad arguments/missing method/selector, -2 when
// the alias method could not be added, -3 when already swizzled.
int hoi4_shim_swizzle_exchange(void *cls, const char *sel_name,
                               void *replacement, void **original);
// Exchange the method back to the original implementation.
int hoi4_shim_swizzle_restore(void *cls, const char *sel_name);

// Offline test glue (exported from shim.dylib; used by test_hook/test_render).
void hoi4_shim_test_render_bind(void);
void hoi4_shim_test_render_force(int mode);
void hoi4_shim_test_input_stamp(void);
uint64_t hoi4_shim_test_last_input_ns(void);

#ifdef __cplusplus
}
#endif

#endif // HOI4_SHIM_RENDER_H
