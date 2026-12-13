# Changelog

## Unreleased

* Added `docs/peace-conference.md`: call-graph analysis of
  `CPeaceConference::vFunc_5` (`0x101248200`), the 1.17 theatre rebuild
  bundle (`0x100a674b0` / `0x100a67540`), and a proposed coalescing hook
  design with its replay test.  No runtime behavior changed and no patch was
  added, because no deferral could be proven safe statically.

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
