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
#define QUIET_INTERVAL (SEC / 15)

static hoi4_render_policy base_policy(void) {
    hoi4_render_policy p;
    memset(&p, 0, sizeof p);
    p.tick_active_ms = 80;
    p.input_boost_ms = 100;
    p.quiet_ms = 2000;
    p.every = 2;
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
    c.active_seq = 0;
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

static void test_active_ratio(void) {
    hoi4_render_policy p = base_policy();
    const uint64_t tick = 100 * MS;

    // First active frame (seq 0): draw, even though it drew 1 ms ago.
    hoi4_render_clock c = clock_at(tick + 5 * MS, tick, 0, tick + 4 * MS, 1);
    hoi4_render_decision d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);

    // Second active frame (seq 1): skip, even though 50 ms passed since the
    // last draw.  This is the late-game case the old 30 FPS cap never skipped.
    c = clock_at(tick + 55 * MS, tick, 0, tick + 5 * MS, 1);
    c.active_seq = 1;
    d = decide(&p, &c);
    CHECK(d.draw == 0);
    CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);

    // Third frame (seq 2): draw again.
    c = clock_at(tick + 60 * MS, tick, 0, tick, 1);
    c.active_seq = 2;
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

static void test_every_clamp(void) {
    hoi4_render_policy p = base_policy();
    const uint64_t now = 500 * MS;
    const uint64_t tick = now - 10 * MS;

    // EVERY=1: never skip, whatever the sequence.
    p.every = 1;
    for (uint32_t seq = 0; seq < 6; seq++) {
        hoi4_render_clock c = clock_at(now, tick, 0, now, 1);
        c.active_seq = seq;
        hoi4_render_decision d = decide(&p, &c);
        CHECK(d.draw == 1);
        CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);
    }

    // EVERY=0 is clamped to 1.
    p.every = 0;
    hoi4_render_clock c = clock_at(now, tick, 0, now, 1);
    c.active_seq = 3;
    CHECK(decide(&p, &c).draw == 1);

    // EVERY=4: draw on seq 0 and 4, skip 1-3.
    p.every = 4;
    const int expect4[] = {1, 0, 0, 0, 1, 0, 0, 0};
    for (uint32_t seq = 0; seq < 8; seq++) {
        c = clock_at(now, tick, 0, now, 1);
        c.active_seq = seq;
        hoi4_render_decision d = decide(&p, &c);
        CHECK(d.draw == expect4[seq]);
        CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);
    }

    // EVERY=9 is clamped to 4.
    p.every = 9;
    c = clock_at(now, tick, 0, now, 1);
    c.active_seq = 3;
    CHECK(decide(&p, &c).draw == 0);
    c.active_seq = 4;
    CHECK(decide(&p, &c).draw == 1);
}

static void test_input_boost(void) {
    hoi4_render_policy p = base_policy();
    const uint64_t now = 1000 * MS;
    const uint64_t tick = now - 10 * MS; // active
    const uint64_t input = now - 50 * MS;

    // Active and the ratio would skip (seq 1), but input is recent: draw.
    hoi4_render_clock c = clock_at(now, tick, input, now - 1 * MS, 1);
    c.active_seq = 1;
    hoi4_render_decision d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_BOOST);

    // The live layer resets the counter on a boost, so the next active frame
    // (input now outside the boost window) is seq 0 and draws again.
    c = clock_at(now + 60 * MS, tick, input, now, 1);
    c.active_seq = 0;
    d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_ACTIVE);

    // Input exactly at the 100 ms boundary still boosts (inclusive).
    c = clock_at(now, tick, now - 100 * MS, now - 1 * MS, 1);
    c.active_seq = 1;
    d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_BOOST);

    // One nanosecond past the window: back to the ratio, so skip.
    c = clock_at(now, tick, now - 100 * MS - 1, now - 1 * MS, 1);
    c.active_seq = 1;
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

static void test_paused_no_skip(void) {
    hoi4_render_policy p = base_policy();
    const uint64_t now = 50 * SEC;
    // No tick in the window: paused / speed 1-3.  The ratio must not apply,
    // even with a high sequence and a draw 1 ms ago.
    hoi4_render_clock c = clock_at(now, now - 500 * MS, 0, now - 1 * MS, 1);
    c.active_seq = 3;
    hoi4_render_decision d = decide(&p, &c);
    CHECK(d.draw == 1);
    CHECK(d.mode == HOI4_RENDER_MODE_FULL);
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
    test_active_ratio();
    test_every_clamp();
    test_input_boost();
    test_paused_no_skip();
    test_quiet();
    test_input_source();
    test_bad_args();

    if (failures) {
        fprintf(stderr, "render test: FAIL (%d)\n", failures);
        return 1;
    }
    printf("render test: PASS\n");
    return 0;
}
