# Render throttle (activity-driven frame skipping)

`HOI4_SHIM_PATCH_RENDER=1` (off by default until a clean A/B, see
[PROFILE_1946.md](PROFILE_1946.md)) draws only every Nth visual frame while the
simulation is running, and keeps full rate when it is not.  It never reads the
game's speed or pause variables: it infers "time is running" from a hook on the
hourly simulation tick (plus the `CTaskThread::Run` entry, derived from the
already-resolved `WORKER_INC` site) and "the user is here" from a swizzle of
`-[NSApplication sendEvent:]`, which sees every mouse move/click/scroll/key
event.  The SDL Cocoa mouse/key hooks are installed first as the fallback, and
the swizzle is deferred until AppKit is safely initialized (see below).

## Genuine input, not every event

`sendEvent:` is a firehose: AppKit delivers continuously polled mouse-moved
events (often with a zero delta), key-up and flags-changed events, periodic
timers and app-defined housekeeping.  Stamping all of them kept the input
boost alive permanently, so the active ratio never got a chance to skip:

```
render: drawn=4842 skipped=0 boost=4768 active=0/0 quiet=0/0 full=74
        ticks=278 input=25498 tick_stamps=284 saved_ms=0 swizzle=1
```

Every event is now classified before it may stamp:

| Event | Counts? |
|---|---|
| mouse moved / dragged | only with a non-zero `deltaX`/`deltaY` (otherwise the window position is compared with the last one) |
| left/right/other mouse down/up | yes |
| scroll wheel | only with a non-zero delta |
| key down (including repeats) | yes |
| key up, flags-changed | no |
| periodic, app/system/AppKit-defined, cursor, mouse enter/exit | no |
| magnify / rotate / swipe | yes |

The SDL fallback hooks classify the same way: in the 1.17 binary both take the
`NSEvent` as their second argument (`0x102517d54`/`0x102514c9d`
`movq %rsi, %rbx` before `-[NSEvent type]`/`-[NSEvent keyCode]`).

The boost is a **one-shot window**, separate from the active ratio.  A genuine
event arms `boost_until = now + HOI4_SHIM_RENDER_INPUT_MS`; the next frame draws
and consumes the window (reset the ratio), and the following frames run the
ratio again even though the input was recent.  A burst never extends an active
window, and after a consumed window the next arm waits a full window from the
previous arm.  So input can draw a frame immediately, but it cannot force every
frame.

## Why a ratio, not a time cap

The first policy capped the active rate at 30 FPS: skip when the last draw was
less than 33.3 ms ago.  A 40-minute late-game run with the layer enabled shows
what that does:

```
render: drawn=97408 skipped=0 boost=86789 active=1/0 full=10618 ticks=2196
        input=418400 tick_stamps=2202 swizzle=1
```

`skipped=0`.  Late-game frames already take longer than 33.3 ms, so the
"33.3 ms since the last draw" test was always true and the cap never skipped a
single frame - exactly in the heavy case where freeing main-thread time for the
simulation matters most.  The active policy is therefore a ratio: draw one
frame out of every `HOI4_SHIM_RENDER_EVERY` (default 2), independent of how long
a frame takes.  Input still draws immediately and resets the ratio; paused and
speed 1-3 still run at full rate.

All addresses are unslid VM addresses of the 1.17 x86_64 build
(`LC_UUID D7EC9213-B425-327C-BE2A-2DCF08F369E4`); `fileoff = vmaddr - 0x100000000`.

## Anchors

| Site | Address | What it is | Evidence |
|---|---|---|---|
| `RENDER_FRAME` | `0x100678f00` | `CInGameIdler::Render`, vtable slot 31 | `CInGameIdler::Idle` (vtable slot 5, `0x1007436a0`) calls `callq *0xf8(%rax)` at `0x100746083`; the vtable at `0x103226910` has `0x100678f00` in slot 31 and `0x1007505d0` in slot 32 |
| `TICK_HOURLY` | `0x1006b8740` | hourly simulation tick | contains two references to the string `"Hourly tick on "` (`0x1006b8f34`, `0x1006ba2f5`); the sample PC `0x1006b9242` is inside it |
| `INPUT_MOUSE` | `0x102517d40` | SDL Cocoa mouse-event translation | reads `-[NSEvent type]` and the mouse type masks, `locationInWindow`, `buttonNumber`, timestamps |
| `INPUT_KEY` | `0x102514c70` | SDL Cocoa key translation | references SDL's `"The key you just pressed is not recognized by SDL ... Mac virtual key code is %d"` |

The per-frame context around them:

```
0x10254ef00  app loop:  for (;;) { 0x1025a0680(); 0x10254e670(1); }  -> exit()
0x10254e670  per-frame body: timing, update, 0x10254e7f9 Idle, frame-limiter sleep
0x10254e7f9    callq *0x28(%rax)      -> CInGameIdler::Idle (0x1007436a0)
0x100746083   callq *0xf8(%rax)      -> CInGameIdler::Render (0x100678f00)
0x100679083   callq *0x100(%rax)     -> vtable slot 32 (0x1007505d0), 2D tree render
...
0x1026a5310   graphics batch: GL state + iterate draw list (0x1026a59f0)
0x10273d1b0   sprite/vertex submit (top frame, 11.8% of main in the sample)
```

The Cocoa event pump is the platform layer around `0x102513e80` (it calls
`nextEventMatchingMask:` through `objc_msgSend`; the binary imports no
`SDL_PollEvent`, SDL is statically linked).  Audio is `SSDLAudioContext::
AudioUpdateFunc` (`0x1027a02f0`) on its own audio thread.

## Deferred sendEvent: install

The shim's constructors run before the game's threads and before AppKit's run
loop.  Looking up `NSApplication` there (even through `objc_getClass`) can run
`+[NSApplication initialize]`, and inside the mimalloc zone that initialization
recurses in `malloc` (`_malloc_type_zone_malloc_outlined` <->
`_malloc_zone_malloc_instrumented_or_legacy`) until the stack guard aborts the
process.  This was the startup crash with `HOI4_SHIM_PATCH_RENDER=1`.

Construction-time work is therefore limited to plain data, TLS and mutexes:

1. The render/tick hooks and the SDL `INPUT_MOUSE`/`INPUT_KEY` fallback hooks
   are installed from the constructor.  No Objective-C message is sent.
2. The first call of the render-frame thunk on the **main thread**
   (`pthread_main_np()`) attempts the swizzle.  A CAS on `g_swizzle_state`
   makes sure only one thread installs it and that it succeeds exactly once.
3. Before looking the class up, the installer reads the `NSApp` global with
   `dlsym(RTLD_DEFAULT, "NSApp")` - a data read, not a message - and gives up
   quietly if it is still nil.  It then requires the `NSApplication` class and
   the `sendEvent:` method to exist.
4. The SDL fallback stays installed while the swizzle is pending or
   unavailable.  After a successful exchange the fallback hooks are removed on
   the same (main) thread, so no input thunk can be executing.

The tick stamps and the limiter never depend on the swizzle: they read the same
`g_last_tick_ns` / `g_last_input_ns` atomics whether input comes from
`sendEvent:` or from the SDL hooks.

## What is skipped, and why it is safe

The hook is at the **entry** of `CInGameIdler::Render`.  At that point the only
live state is the caller's return address and the argument registers; the
prologue has not run.  The thunk was entered with a `jmp`, so a plain `return`
goes straight back to `Idle` at `0x100746089` - no unwinding, no half-built
frame.  On the draw path the thunk tail-jumps (`musttail`) into the trampoline,
which runs the relocated prologue and continues at `0x100678f08`.

* **No pending tasks.** Nothing is enqueued before the hook point.  The
  animation parallel-for at `0x100678f6e` is a synchronous dispatch + wait pair
  inside the function; skipping the whole function skips both.
* **No locks, no allocations** are taken before the entry point.
* **Animations keep wall-clock speed.** The delta time is recomputed at the top
  of every call (`0x10256d760` at `0x100678f3c`); a skipped frame simply makes
  the next update cover two frames of time.
* **Event pumping and audio are outside.** The pump runs in the platform layer
  from the app loop, and audio runs on its own thread, so a skipped visual
  frame cannot block either (no beach ball, no audio stutter).
* **Tooltips / focus.** Input and UI state handling happen in `Idle` before the
  `Render` call.  Anything that is only advanced inside `Render` is delayed by
  at most one skipped frame (every 2nd frame by default; 66 ms at 15 FPS in
  quiet mode) and is fully refreshed on the next drawn frame; it can never stay
  stale forever.  This is the one property static analysis cannot prove
  exhaustively - the in-game A/B check below must confirm tooltips, focus and
  the cursor.

The trailing code of `Render` (`0x100679089`..`0x100679133`) only updates
smoothed timing values (`+0x1c`, `+0x20`, `+0x28`, `+0x2c`) and the `+0x579`
dirty byte; skipping leaves them unchanged for one frame.

If the in-game check shows a problem at the entry point, the narrowest
alternative is to skip only vtable slot 32 by patching the 6-byte
`callq *0x100(%rax)` at `0x100679083`, keeping the animation update and the
timing code.  That variant is documented here but not enabled.

## Modes

With `HOI4_SHIM_PATCH_RENDER=1`:

| Condition | Mode | Behaviour |
|---|---|---|
| boost window armed | boost | draw this frame, consume the window and reset the ratio counter |
| hourly tick within 80 ms | active | draw 1 of every N frames (`EVERY`, default 2), regardless of frame duration |
| paused / speed 1-3, quiet disabled | full | draw every frame (60 FPS nominal) |
| paused, `HOI4_SHIM_RENDER_QUIET=1`, no input for 2 s | quiet | cap at 15 FPS |

A tick/input stamp of 0 means "never happened yet", so a fresh process starts in
full mode.  Entering active mode always starts at sequence 0, so the first frame
draws; a boost resets the sequence as well.  `last_input_ns` is kept only for
the quiet timer; the boost decision reads the separate `boost_until_ns`.

## Environment

| Variable | Default | Meaning |
|---|---|---|
| `HOI4_SHIM_PATCH_RENDER=1` | `0` | Enable the whole layer |
| `HOI4_SHIM_RENDER_EVERY` | `2` | Active draw ratio (clamped 1-4): draw 1 of every N frames |
| `HOI4_SHIM_RENDER_QUIET_FPS` | `15` | Quiet-mode cap |
| `HOI4_SHIM_RENDER_TICK_MS` | `80` | "Time is running" window |
| `HOI4_SHIM_RENDER_INPUT_MS` | `100` | Input boost window |
| `HOI4_SHIM_RENDER_QUIET=1` | off | Enable quiet mode |
| `HOI4_SHIM_RENDER_QUIET_MS` | `2000` | Idle time before quiet mode |
| `HOI4_SHIM_RENDER_ROLLBACK=1` | off | Restore hook bytes at exit |
| `HOI4_SHIM_RENDER_STATS=1` | off | Print counters at exit |

Per-site `enabled`/`vmaddr` overrides in `sites.ini` work like every other
layer (`RENDER_FRAME`, `TICK_HOURLY`, `INPUT_MOUSE`, `INPUT_KEY`).  Each site
fails open on its own: an unresolved signature leaves native behaviour and the
rest of the layer keeps working.

## Counters

`HOI4_SHIM_RENDER_STATS=1` and the run summary print:

```
render: drawn=... skipped=... boost=... active=<draw>/<skip> quiet=<draw>/<skip>
        full=... ticks=... input_events=... input_stamps=... tick_stamps=...
        saved_ms=... swizzle=<0|1>
```

`ticks` counts hourly-tick hook entries, `tick_stamps` counts every tick stamp
(hourly hook plus the derived worker entry), `input_events` counts every event
seen by any input source (`sendEvent:` or the SDL fallback), `input_stamps`
counts the events that passed classification and stamped the clock, `swizzle`
says whether `sendEvent:` was swizzled, and `boost` counts frames drawn because
of the input boost.  In the swizzled path the gap between `input_events` and
`input_stamps` is the ignored traffic (zero-delta motion, key up, periodic,
flags-changed, ...).
`saved_ms` is an estimate: `skipped * average frame interval`, where the
interval is measured between consecutive `Render` entries (drawn or skipped).
It is not a profile; it says how much wall time the skipped frames represent.

## Offline verification

* `test/test_sites.c` checks every site's masked window at its hint against the
  real game binary (when installed) and requires a unique match.
* `test/test_render.c` drives `hoi4_shim_render_decide` with a fake clock
  through all four modes, the boundaries (80 ms tick, boost window, 66.67 ms
  quiet cap), precedence, the shared input stamp and bad arguments.  The ratio
  cases cover: active tick -> every 2nd frame skipped even when frames take
  50 ms; an armed boost draws one frame and resets the sequence, then the ratio
  resumes even with recent input; paused -> no skip; `EVERY=1` -> no skip;
  `EVERY=4`; and the 1-4 clamp.  The input cases cover the classify table
  (zero-delta motion, key up, flags-changed, periodic and app-defined are
  ignored; real motion, buttons, scroll, key down are not), the arming rule
  (no extension of an active window, one arm per window) and a sticky-burst
  scenario: 1400 irrelevant events leave `boost_until` at 0, so the 1-of-2
  active skip still engages while the tick is active; one genuine event arms a
  single window that a following burst cannot extend.
* `test/test_swizzle.m` builds a dummy ObjC class, exchanges `sendEvent:` with
  a replacement via the objc runtime, checks the replacement runs and still
  reaches the original exactly once, then restores it.
* `test/test_render_init.m` loads the shim with `HOI4_SHIM_PATCH_RENDER=1` into
  a process that links no AppKit.  A guard dylib inserted first hooks
  `objc_getClass` and aborts on an `NSApplication` lookup, so the test passes
  only if the constructor path never touches the class; it also asserts AppKit
  is not in the process.
* `test/test_hook.c` installs `RENDER_FRAME` on a synthetic stub and verifies
  both paths: the draw path returns the body's sentinel, the skip path returns
  early without entering the body, and the input boost draws again.
* `make doctor --game <hoi4.app>` resolves all 21 sites as `hint`.

## In-game A/B check

1. Load the 1946 save, speed 5, run 30 game days with
   `HOI4_SHIM_PATCH_RENDER=0` and `HOI4_SHIM_RENDER_STATS=1`.
2. Repeat with `HOI4_SHIM_PATCH_RENDER=1` (same save, same speed).
3. Take a new 10 s `sample` of the main thread in both runs.
4. Expected: `skipped` is now greater than 0 during active late-game ticks
   (with the old 30 FPS cap it was 0), `active` shows roughly equal draw/skip,
   `boost` is much smaller than `drawn` (one frame per armed window, not every
   frame), `input_stamps` is much smaller than `input_events` in the swizzled
   path, `saved_ms` is a large fraction of the run, the render/UI-gfx share of
   the main thread falls by about half while time is running, and 30-day wall
   time is lower with the layer on.  Audio, tooltips, focus and the cursor
   behave normally.
5. Also check: paused and speed 1 stay at full rate (`active`/`quiet` counters
   do not grow), moving the mouse or pressing a key wakes the frame instantly
   (`boost` grows), and quiet mode (if enabled) drops to 15 FPS only after 2 s.
