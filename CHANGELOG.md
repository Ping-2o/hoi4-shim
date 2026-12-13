# Changelog

## Unreleased

Render throttle input boost.

* `sendEvent:` no longer stamps every event.  Only genuine activity counts
  (mouse motion with a non-zero delta, buttons, scroll with a delta, key down,
  gestures); zero-delta motion, key up, flags-changed, periodic and
  app-defined events are ignored.  The boost is a one-shot window that draws
  one frame and resets the ratio, and a burst cannot extend it.  A 197 s run
  had `skipped=0 boost=4768` because continuously polled events kept the boost
  alive; the render line now reports `input_events` and `input_stamps`
  separately.

Render throttle policy.

* The active-mode cap is now an activity-driven ratio instead of a 30 FPS
  time window: while the tick is active, draw 1 of every `N` frames
  (`HOI4_SHIM_RENDER_EVERY`, default 2, clamped 1-4).  A late-game run showed
  the time cap never skipped (`skipped=0`) because frames already take longer
  than 33.3 ms.  Input still draws immediately and resets the ratio; paused and
  speed 1-3 keep full rate.  The render line gains an estimated `saved_ms`
  counter (`skipped * average frame interval`).  `HOI4_SHIM_RENDER_FPS` is
  retired.

Peace batching retarget.

* The peace scope hook now wraps `CPeaceConference::Apply` (`0x10124f620`)
  instead of `CPeaceConference::vFunc_5` (`0x101248200`).  A live run with the
  old target logged `rounds=0`: `vFunc_5` is the persistent-stream member
  dispatcher (only reachable through the vtable, i.e. save load / net sync),
  not part of a live conference.  `Apply` is the treaty application called
  from `sub_10124d5b0` and already holds one theatre bundle across its body
  (begin at the end of `sub_10125ef60`, end at the end of `sub_10125fb20`).
  The site is now `PEACE_APPLY`; see `docs/peace-conference.md`.

Update resilience.

* `sites.ini` is versioned by the main executable's `LC_UUID`.  On a mismatch
  every hint/override is ignored, `__TEXT` is rescanned (unique match per
  site), and the file is atomically rewritten with a `.bak`, preserving
  `enabled` flags and manual vmaddr overrides.  `HOI4_SHIM_FORCE_RESCAN=1`
  forces it; `HOI4_SHIM_NO_HINTS=1` disables hints.  A failed rewrite is only
  a warning: the in-memory resolution still applies.
* Input detection now swizzles `-[NSApplication sendEvent:]` (objc runtime);
  the SDL Cocoa mouse/key hooks remain the fallback.
* The render throttle also stamps tick activity from `CTaskThread::Run`,
  derived from the already-resolved `WORKER_INC` site (no new signature).
* `HOI4_SHIM_PEACE_REL32=1` resolves the peace begin/end targets by decoding
  `call rel32` from a caller anchor, with the AOB resolution as fallback.

Productionization.

* Merged the peace-conference and render-throttle branches: the shared site
  table now has 21 sites (14 zlib/worker/xchg + 3 peace + 4 render), and
  `SITE_LAYER_PEACE=4` / `SITE_LAYER_RENDER=5` keep both layers distinct.
* `HOI4_SHIM_PATCH_RENDER` now defaults to `0` (like
  `HOI4_SHIM_PATCH_PEACE`): neither layer has a clean A/B yet.  Enable either
  with the environment or the launcher config.
* The launcher config parses generic `KEY=VALUE` lines, ignores comments and
  blank lines, and exports only known `HOI4_SHIM_*` keys (plus `GAME_APP`);
  the shipped template documents every knob and its default.
* Added `docs/PROFILE_1946.md` (1946 save, speed 5) with measured, classified
  and uncertain numbers clearly separated.
* `make test` and the doctor run with `HOI4_SHIM_REPORT=0` so they never
  overwrite the real `last-run.txt` of a game session.

Peace batching (`HOI4_SHIM_PATCH_PEACE`, default off).

* Added `docs/peace-conference.md`: call-graph analysis of
  `CPeaceConference::vFunc_5` (`0x101248200`), the 1.17 theatre rebuild
  bundle (`0x100a674b0` / `0x100a67540`), the coalescing hook design and its
  replay test.
* Added the peace batching hooks (`HOI4_SHIM_PATCH_PEACE=1`, off by default):
  a thread-local scope around `vFunc_5` that suppresses the inner theatre
  begin/end pairs and replays one flush at the end, with counters
  (`HOI4_SHIM_PEACE_STATS=1`) and all-or-nothing fail-open installation.
  The in-game replay test has not been run, so the knob stays off.

Render throttle (`HOI4_SHIM_PATCH_RENDER`, default off until a clean A/B).

* Added four near-5 hook sites: `RENDER_FRAME` (`CInGameIdler::Render`,
  `0x100678f00`), `TICK_HOURLY` (`0x1006b8740`), `INPUT_MOUSE`
  (`0x102517d40`) and `INPUT_KEY` (`0x102514c70`), with masked signatures
  verified unique against the 1.17 binary.
* Caps the visual frame rate at 30 FPS while the simulation is running
  (detected from the hourly tick, not from speed/pause memory), boosts
  immediately on mouse/key input, keeps full rate when paused or at speed 1-3,
  and offers an optional 15 FPS quiet mode after 2 s of idle.
* Added `hoi4_shim_render_decide` (pure limiter core), per-mode telemetry,
  `HOI4_SHIM_RENDER_*` knobs, run-summary counters and rollback.
* Added `test_render` (fake-clock limiter test), a render-hook case in
  `test_hook`, and a real-binary signature check in `test_sites`.

## 1.1.0 - 2026-12-13

Packaging, diagnostics and developer experience.

* Added leveled logging (`error`/`warn`/`info`/`debug`/`trace`) via
  `HOI4_SHIM_LOG_LEVEL`, written to stderr and to a rotating file
  (`HOI4_SHIM_LOG`, default `~/Library/Logs/hoi4-shim.log`, 2 MB, one backup).
* Added the end-of-run summary in
  `~/Library/Application Support/hoi4-shim/last-run.txt`: game UUID/version,
  per-site resolution, per-layer counters and elapsed time.  `HOI4_SHIM_STATS=1`
  prints it to stderr.
* Added `hoi4-shim-doctor`, an offline checker for the game path/version, shim
  architecture, sites.ini and every site signature against the binary on disk.
* Added `make dist`: `HOI4 Shim.app` launcher, `install.sh`, `uninstall.sh`,
  config/sites templates and a QUICKSTART.  The launcher locates `hoi4.app`
  from a configurable path or the usual Steam/direct locations, passes its
  arguments through, and shows a dialog when the game or shim is missing.
* Added `make doctor` and `make fmt` targets.
* Rewrote the README and added `docs/DEVELOPING.md`.

## 1.0.0 - 2026-12-12

First working shim (x86_64 / Rosetta 2).

* stat/lstat/access cache with 64 sharded, direct-mapped path-keyed slots.
* CPU-count clamp for TBB (`sysctlbyname`, `sysctl` MIB, `sysconf`).
* zlib-ng redirect for ten zlib entry points with per-stream ownership
  tracking and native trampolines.
* mimalloc malloc zone with foreign-pointer forwarding in both directions.
* `xchg` -> `mov` byte patches for the two state-release stores.
* Central data-driven site table with masked signatures, hint-or-scan
  resolution, a `sites.ini` override file, and an all-or-nothing stream group.
* Offline tests for the stat cache, zlib hooks, mimalloc zone, byte patches and
  the masked scanner/config parser.
