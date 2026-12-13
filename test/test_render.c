// Offline test for the render limiter core with a fake clock.
//
// hoi4_shim_render_decide is a pure function exported from shim.dylib, so this
// binary has no link-time dependency on the shim and can drive every mode
// deterministically without touching a real clock.

#include "render.h"

#include <stdio.h>
#include <string.h>

// Resolved from shim.dylib at run time.
int hoi4_shim_render_decide(const hoi4_render_policy *policy,
                            const hoi4_render_clock *clk,
                            hoi4_render_decision *out);

static int failures;
#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);       \
            failures++;                                                          \
        }                                                                        \
    } while (0)

#define MS 1000000ull
#define SEC 1000000000ull
#define ACTIVE_INTERVAL (SEC / 30)
#define QUIET_INTERVAL (SEC / 15)

static hoi4_render_policy base_policy(void) {
    hoi4_render_policy p;
    memset(&p, 0, sizeof p);
    p.tick_active_ms = 80;
    p.input_boost_ms = 100;
    p.quiet_ms = 2000;
    p.fps_active = 30;
    p.fps_quiet = 15;
    p.fps_full = 60;
    p.quiet_enabled = 0;
    return p;
}

static hoi4_render_clock clock_at(uint64_t now, uint64_t tick, uint64_t input,
                                  uint64_t draw, int have_drawn) {
    hoi4_render_clock c;
    c.now_ns = now;
    c.last_tick_ns = tick;
    c.last_input_ns = input;
    c.last_draw_ns = draw;
    c.have_drawn = have_drawn;
    return c;
}

static hoi4_render_decision decide(const hoi4_render_policy *p,
                                   const hoi4_render_clock *c) {
    hoi4_render_decision d;
    memset(&d, 0xff, sizeof d);
    CHECK(hoi4_shim_render_decide(p, c, &d) == 0);
    return d;
}

static void test_full(void) {
    hoi4_render_policy p = base_policy();
    // No tick and no input ever: paused / slow speed, every frame draws.
    for (uint64_t now = 0; now < 4 * SEC; now += 7 * MS) {
        hoi4_render_clock c = clock_at(now, 0, 0, 0, 0);
        hoi4_render_decision d = decide(&p, &c);
        CHECK(d.draw == 1);
        CHECK(d.mode == HOI4_RENDER_MODE_FULL);
        CHECK(d.target_fps == 60);
    }
}

static void test_active_cap(void) {
    hoi4_render_policy p = base_policy();
    const uint64_t tick = 100 * MS;

    // No draw yet: draw immediately even though the tick is recent.
    hoi4_render_clock c = clock_at(tick + 5 * MS, tick, 0, 0, 0);
    hoi4_render_decision d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);
    CHECK(d.target_fps == 30);
    CHECK(d.interval_ns == ACTIVE_INTERVAL);

    // One nanosecond short of the 30 FPS interval: skip.
    c = clock_at(tick + 5 * MS + ACTIVE_INTERVAL - 1, tick, 0, tick + 5 * MS, 1);
    d = decide(&p, &c);
    CHECK(d.draw == 0);
    CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);

    // Exactly at the interval: draw.
    c = clock_at(tick + 5 * MS + ACTIVE_INTERVAL, tick, 0, tick + 5 * MS, 1);
    d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);

    // Tick exactly 80 ms old is no longer active (strict "<").
    c = clock_at(tick + 80 * MS, tick, 0, 0, 0);
    d = decide(&p, &c);
    CHECK(d.mode == HOI4_RENDER_MODE_FULL);
    CHECK(d.draw == 1);

    // Just inside the window is active.
    c = clock_at(tick + 80 * MS - 1, tick, 0, 0, 0);
    d = decide(&p, &c);
    CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);
}

static void test_input_boost(void) {
    hoi4_render_policy p = base_policy();
    const uint64_t now = 1000 * MS;
    const uint64_t tick = now - 10 * MS; // active
    const uint64_t input = now - 50 * MS;

    // Active and just drew 1 ms ago, but input is recent: draw anyway.
    hoi4_render_clock c = clock_at(now, tick, input, now - 1 * MS, 1);
    hoi4_render_decision d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_BOOST);

    // Input exactly at the 100 ms boundary still boosts (inclusive).
    c = clock_at(now, tick, now - 100 * MS, now - 1 * MS, 1);
    d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_BOOST);

    // One nanosecond past the window: back to the active cap, so skip.
    c = clock_at(now, tick, now - 100 * MS - 1, now - 1 * MS, 1);
    d = decide(&p, &c);
    CHECK(d.draw == 0);
    CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);

    // Input boost also wins over quiet mode.
    p.quiet_enabled = 1;
    c = clock_at(now, 0, now - 10 * MS, now - 1 * MS, 1);
    d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_BOOST);
}

static void test_quiet(void) {
    hoi4_render_policy p = base_policy();
    p.quiet_enabled = 1;
    const uint64_t now = 100 * SEC; // long after start, no ticks, no input

    // First frame has nothing to show yet: draw.
    hoi4_render_clock c = clock_at(now, 0, 0, 0, 0);
    hoi4_render_decision d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_QUIET);
    CHECK(d.target_fps == 15);

    // Then the 15 FPS cap applies.
    c = clock_at(now + QUIET_INTERVAL - 1, 0, 0, now, 1);
    d = decide(&p, &c);
    CHECK(d.draw == 0);
    CHECK(d.mode == HOI4_RENDER_MODE_QUIET);

    c = clock_at(now + QUIET_INTERVAL, 0, 0, now, 1);
    d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_QUIET);

    // A recent input (but outside the boost window) restarts the idle timer
    // and returns to full rate.
    c = clock_at(now, 0, now - 500 * MS, now - 500 * MS, 1);
    d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_FULL);

    // Quiet disabled: paused always draws at full rate.
    p.quiet_enabled = 0;
    c = clock_at(now, 0, 0, now, 1);
    d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_FULL);
}

static void test_slow_speed(void) {
    hoi4_render_policy p = base_policy();
    // Speed 1-3: a tick older than 80 ms most of the time.  Full rate even if
    // the last draw was 1 ms ago.
    const uint64_t now = 50 * SEC;
    hoi4_render_clock c = clock_at(now, now - 500 * MS, 0, now - 1 * MS, 1);
    hoi4_render_decision d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_FULL);
}

// The sendEvent: swizzle and the SDL fallback share one stamp; the limiter
// must treat it exactly like any other input clock.
static void test_input_source(void) {
    hoi4_shim_test_input_stamp();
    uint64_t last = hoi4_shim_test_last_input_ns();
    CHECK(last != 0);

    hoi4_render_policy p = base_policy();
    hoi4_render_clock c = clock_at(last, 0, last, 0, 0);
    hoi4_render_decision d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_BOOST);
}

static void test_bad_args(void) {
    hoi4_render_policy p = base_policy();
    hoi4_render_clock c = clock_at(0, 0, 0, 0, 0);
    hoi4_render_decision d;
    CHECK(hoi4_shim_render_decide(NULL, &c, &d) == -1);
    CHECK(hoi4_shim_render_decide(&p, NULL, &d) == -1);
    CHECK(hoi4_shim_render_decide(&p, &c, NULL) == -1);
}

int main(void) {
    test_full();
    test_active_cap();
    test_input_boost();
    test_quiet();
    test_slow_speed();
    test_input_source();
    test_bad_args();

    if (failures) {
        fprintf(stderr, "render test: FAIL (%d)\n", failures);
        return 1;
    }
    printf("render test: PASS\n");
    return 0;
}
