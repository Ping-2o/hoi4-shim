# Changelog

## Unreleased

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

Render throttle (`HOI4_SHIM_PATCH_RENDER`, default on).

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
