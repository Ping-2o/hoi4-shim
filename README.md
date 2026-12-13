# hoi4-shim

An x86_64 (Rosetta 2) compatibility shim for **Hearts of Iron IV** on Apple
Silicon macOS.  It is a dylib injected with `DYLD_INSERT_LIBRARIES`; it never
modifies the game or its bundle on disk.

The shim is fail-open: every hook is found by a byte signature, checked before
it is installed, and skipped (leaving native code untouched) when the running
game build does not match.  It currently knows **21 sites** across five layers.

---

## Start here (users)

### What it does, in plain words

Hearts of Iron IV on macOS is an Intel program running under Rosetta 2.  The
shim gives that process faster file checks, faster memory allocation and
unpacking, and removes a few unnecessary locked operations in the game's
worker threads.  Two optional experimental layers can also cap the frame rate
while time is running and batch peace-conference work.

Everything happens inside the running game process.  Nothing is written into
the game's files, and removing the shim restores the original behaviour.

### Requirements

* An Apple Silicon Mac with **Rosetta 2** available (macOS offers to install it
  the first time an Intel app runs).
* Hearts of Iron IV for macOS, from Steam or a direct install.  The game binary
  must be the x86_64 build.
* No `sudo`: the installer writes only to your home folder and (when possible)
  `/Applications`.

The shim itself is built for macOS 10.13 or newer; the game has its own, higher
macOS requirements.

### Install

The release folder (`dist/`) contains `install.sh`, the shim, the doctor, the
two apps and the default config.  In Terminal:

```sh
cd dist
sh install.sh
```

The installer:

* copies `shim.dylib`, `hoi4-shim-doctor`, `sites.ini` and `config` to
  `~/Library/Application Support/hoi4-shim/`;
* installs **HOI4 Shim.app** (the launcher) and **HOI4 Shim Settings.app** in
  `/Applications` when that folder is writable, otherwise in `~/Applications`;
* looks for the game in the usual Steam/direct locations and writes
  `GAME_APP` into the config.

If the shim is already installed and you only want the apps, copy the two
`.app` bundles to `/Applications` (or `~/Applications`).  They read the shim
and config from `~/Library/Application Support/hoi4-shim/`.

### Launch the game

Start Hearts of Iron IV from **HOI4 Shim.app**, not from the normal icon.  The
launcher injects the shim and passes all arguments through to the game.

From Steam, the normal Play button bypasses the launcher.  Either add
**HOI4 Shim.app** as a non-Steam shortcut, or set Steam
**Hearts of Iron IV -> Properties -> Launch Options** to:

```sh
DYLD_INSERT_LIBRARIES="$HOME/Library/Application Support/hoi4-shim/shim.dylib" %command%
```

Remove that line to launch the game without the shim.

### Settings app

**HOI4 Shim Settings.app** opens a small window with checkboxes.  It edits the
same
`~/Library/Application Support/hoi4-shim/config` file as the launcher, keeps a
backup as `config.bak`, and **never launches the game**.

| Toggle (UI) | What it does | Key | Default |
|---|---|---|---|
| Worker thread speedup | Removes an unnecessary locked reference transfer in worker threads | `HOI4_SHIM_PATCH_WORKER` | **on** |
| Fast atomic operations | Rewrites two locked `xchg` stores to plain `mov` stores | `HOI4_SHIM_PATCH_XCHG` | **on** |
| Fast unpacking (zlib-ng) | Routes the game's zlib calls to zlib-ng | `HOI4_SHIM_ZLIB` | **on** |
| Fast memory manager | Installs the mimalloc malloc zone | `HOI4_SHIM_MIMALLOC` | **on** |
| File check cache | Caches read-only file checks under the game folder | `HOI4_SHIM_STAT` | **on** |
| Skip extra frames | Caps the visual frame rate while the simulation runs | `HOI4_SHIM_PATCH_RENDER` | **off** (experimental) |
| Peace conference speedup | Batches one theatre rebuild per peace round | `HOI4_SHIM_PATCH_PEACE` | **off** (experimental) |
| CPU cores | CPU limit given to the game | `HOI4_SHIM_CPUS` | performance-core count |

The two experimental layers are off by default because neither has a clean
before/after measurement yet (see
[docs/PROFILE_1946.md](docs/PROFILE_1946.md)).

### Troubleshooting

**The game updated and the shim stopped helping.**  The shim reads the game's
`LC_UUID`.  When it changes, hints are ignored, the executable text is scanned
again, and `sites.ini` is rewritten with the new addresses.  Check the result:

```sh
"$HOME/Library/Application Support/hoi4-shim/hoi4-shim-doctor" \
    --game /Applications/hoi4.app
```

A site reported as `[scan]` is fine.  A `[miss]` means the signature itself
must be updated (see [Adding or updating a site](#adding-or-updating-a-site)).

**The launcher says the game was not found.**  Set `GAME_APP` in
`~/Library/Application Support/hoi4-shim/config` to the `hoi4.app` bundle (not
to the binary inside it).

**The game starts but nothing changes.**  Check `last-run.txt` and the log.  If
every site says `miss`, the game build changed.

**The game crashes at launch.**  Isolate a layer by disabling them:

```sh
HOI4_SHIM_STAT=0 HOI4_SHIM_ZLIB=0 HOI4_SHIM_MIMALLOC=0 \
HOI4_SHIM_PATCH_XCHG=0 HOI4_SHIM_PATCH_WORKER=0 \
HOI4_SHIM_PATCH_RENDER=0 HOI4_SHIM_PATCH_PEACE=0 \
"/Applications/HOI4 Shim.app/Contents/MacOS/hoi4-shim"
```

Use `~/Applications/...` instead if the app was installed there.  Re-enable
them one at a time.  A crash is more likely to come from a partially matching
game build than from a missing signature.

**The shim is ignored (`dyld: Library not loaded`).**  The game must be the
x86_64 build and must not have a hardened runtime that forbids injection.  The
current HOI4 macOS build is x86_64 and ad-hoc signed.  A future signed build
with library validation would refuse `DYLD_INSERT_LIBRARIES`.

**Disable everything.**  Set every patch key to `0` in the config (or remove
the `DYLD_INSERT_LIBRARIES` line from Steam).  Starting the game normally never
loads the shim.

**Uninstall.**

```sh
sh uninstall.sh
```

It removes the launcher, shim, config and logs.  `sites.ini` is backed up to
`~/Library/Application Support/hoi4-shim-backup/` first.

---

## Configuration

### Launcher config

`~/Library/Application Support/hoi4-shim/config` is read by the launcher and
by the Settings app.  One `KEY=VALUE` per line; blank lines and `#` comments are
ignored.  Only `GAME_APP` and known `HOI4_SHIM_*` keys are exported, so a typo
or an unrelated variable cannot leak into the game.

```sh
GAME_APP=/Applications/hoi4.app
# HOI4_SHIM_PATCH_RENDER=0
# HOI4_SHIM_PATCH_PEACE=0
# HOI4_SHIM_PATCH_WORKER=1
# HOI4_SHIM_PATCH_XCHG=1
# HOI4_SHIM_ZLIB=1
# HOI4_SHIM_MIMALLOC=1
# HOI4_SHIM_STAT=1
# HOI4_SHIM_CPUS=4
# HOI4_SHIM_QOS=1
# HOI4_SHIM_P_CORES=4
```

The shipped template lists every knob commented out with its default.

### sites.ini

`~/Library/Application Support/hoi4-shim/sites.ini` can override one site at a
time:

```ini
[inflate]
enabled = 1
# vmaddr = 0x1029922d0

[XCHG_STATE_1]
enabled = 0
```

* `enabled = 0|1` disables or enables one site.
* `vmaddr = 0x...` tries an unslid address before scanning.

Unknown sections and keys are ignored.  The zlib stream sites are
all-or-nothing: if one member of the stream group cannot be resolved, the whole
group is skipped so native zlib state can never meet zlib-ng state.

### Environment variables

| Variable | Default | Meaning |
|---|---|---|
| `HOI4_SHIM_STAT=0` | `1` | Disable the stat cache |
| `HOI4_SHIM_CPUS=N` | P-core count | Override the CPU clamp |
| `HOI4_SHIM_QOS=0` | `1` | Disable P/E-core QoS pinning |
| `HOI4_SHIM_P_CORES=N` | P-core count | Override the QoS P-core budget (testing) |
| `HOI4_SHIM_CACHE_ANY=1` | off | Cache every path (test only) |
| `HOI4_SHIM_ZLIB=0` | `1` | Disable the zlib layer |
| `HOI4_SHIM_PATCH_XCHG=0` | `1` | Disable the xchg patches |
| `HOI4_SHIM_PATCH_WORKER=0` | `1` | Disable the worker patches |
| `HOI4_SHIM_PATCH_PEACE=1` | `0` | Enable peace-conference batching |
| `HOI4_SHIM_PEACE_REL32=1` | off | Resolve peace begin/end by decoding calls |
| `HOI4_SHIM_PATCH_RENDER=1` | `0` | Enable the render throttle |
| `HOI4_SHIM_RENDER_EVERY` | `2` | Active draw ratio (1-4): draw 1 of every N frames |
| `HOI4_SHIM_RENDER_QUIET=1` | off | Enable quiet mode |
| `HOI4_SHIM_RENDER_QUIET_FPS` | `15` | Quiet-mode frame cap |
| `HOI4_SHIM_RENDER_TICK_MS` | `80` | "Simulation is running" window |
| `HOI4_SHIM_RENDER_INPUT_MS` | `100` | Input boost window |
| `HOI4_SHIM_RENDER_QUIET_MS` | `2000` | Idle time before quiet mode |
| `HOI4_SHIM_RENDER_ROLLBACK=1` | off | Restore hook bytes at exit |
| `HOI4_SHIM_RENDER_STATS=1` | off | Render-throttle counters |
| `HOI4_SHIM_MIMALLOC=0` | `1` | Do not install the mimalloc zone |
| `HOI4_SHIM_SITES_INI=PATH` | user config | Use another `sites.ini` |
| `HOI4_SHIM_FORCE_RESCAN=1` | off | Ignore hints and rescan `__TEXT` |
| `HOI4_SHIM_NO_HINTS=1` | off | Never use a hint; always scan |
| `HOI4_SHIM_LOG_LEVEL=...` | `info` | `error`, `warn`, `info`, `debug`, `trace` |
| `HOI4_SHIM_LOG=PATH` | `~/Library/Logs/hoi4-shim.log` | Log file; `0` disables it |
| `HOI4_SHIM_STATS=1` | off | Print the run summary at exit |
| `HOI4_SHIM_REPORT=0` | auto | `0` never writes `last-run.txt`, `1` always |
| `HOI4_SHIM_SITES_STATS=1` | off | Log every site resolution |
| `HOI4_SHIM_ZLIB_STATS=1` | off | Per-hook zlib counters |
| `HOI4_SHIM_MIMALLOC_STATS=1` | off | mimalloc counters and heap stats |
| `HOI4_SHIM_PATCH_STATS=1` | off | Per-site patch counters |
| `HOI4_SHIM_PEACE_STATS=1` | off | Peace-layer counters |

### P/E-core QoS pinning

On Apple Silicon the shim splits work between the performance and efficiency
clusters with macOS QoS classes:

* the main thread runs at `USER_INTERACTIVE`;
* up to `P-core count - 1` live TBB workers run at `USER_INITIATED`, so the
  main thread plus those workers exactly fill the P cluster;
* audio (FMOD), network, the Steam overlay, background I/O, engine background
  tasks, and any TBB worker that finds no free slot run at `UTILITY`, which
  macOS prefers to schedule on the E cluster.

The P-core budget is `hw.perflevel0.physicalcpu`, the same count the CPU clamp
uses.  `HOI4_SHIM_P_CORES=N` overrides it for testing and `HOI4_SHIM_QOS=0`
disables the layer.

TBB creates and retires workers across phases (startup, menu, save load), so a
P slot is held only while a worker is alive and is returned when it exits.  A
later worker can then take it; the budget is not spent once at startup.  The
`qos:` line in `last-run.txt` reports `p_budget`, `main_qos`, `live_promoted`,
`peak_promoted`, `promotions_total`, `capped_total`, `tbb_workers_created` and
`background_demoted`.

A healthy launch has `peak_promoted <= p_budget - 1`, `live_promoted` at or
below that peak (3 on a 4-P-core machine, or 0 at exit if TBB already tore its
pool down), and `capped_total == 0` unless TBB genuinely had more workers
alive at once than the P budget allows.  `promotions_total` grows with worker
churn and can exceed the budget; that is expected.

---

## Logs, run summary and doctor

* **Log:** `~/Library/Logs/hoi4-shim.log`, rotated at 2 MB with one backup
  (`hoi4-shim.log.1`).  `HOI4_SHIM_LOG_LEVEL=debug` makes it verbose;
  `HOI4_SHIM_LOG=0` disables the file (diagnostics still go to stderr).
* **Last run:** `~/Library/Application Support/hoi4-shim/last-run.txt` records
  the game UUID/version, every site resolution, per-layer counters and elapsed
  time.  It is written when at least one site resolved (i.e. inside the game)
  unless `HOI4_SHIM_REPORT` says otherwise.
* **Doctor:** checks an install without starting the game:

```sh
"$HOME/Library/Application Support/hoi4-shim/hoi4-shim-doctor" \
    --game /Applications/hoi4.app
```

It verifies the game path and architecture, the version fingerprint, the shim
architecture, the `sites.ini` syntax, and every site signature against the
`hoi4` binary on disk.  Exit code 0 means everything matched (`1` a check
failed, `2` usage/path error).

### Reading a run summary

A real example from one late-game session (710 s, 1946 save, every layer on):

```
qos:    p_budget=4 main_qos=user_interactive live_promoted=0 peak_promoted=3
        promotions_total=3 capped_total=10 tbb_workers_created=13 background_demoted=82
peace:  rounds=17 inner_ends=6 suppressed=6 flushes=0 rearmed=0 max_batch=1
render: drawn=11488 skipped=4359 boost=1184 active=5504/4359 saved_ms=181197
stat:   2.15M calls hits=603k neg_hits=545k syscall=1.88s
```

| Field | What it means |
| --- | --- |
| `qos.p_budget` | Physical P-cores; the main thread plus `p_budget-1` workers may use them. |
| `qos.peak_promoted` | Most TBB workers ever holding a P slot at once. Never above `p_budget-1`; `3` on a 4-core chip is the correct maximum. |
| `qos.capped_total` | Extra TBB workers created while the P budget was full. They run as `UTILITY` on E cores, so they cannot oversubscribe the P cluster. |
| `qos.tbb_workers_created` | Cumulative worker creations, not simultaneous threads (a sample showed only 3 alive at once). |
| `qos.live_promoted` | Workers holding a P slot at exit; `0` if TBB already tore its pool down. |
| `qos.promotions_total` | Slot acquisitions over time; it can exceed the budget as workers come and go. |
| `peace.rounds` | Calls into `CPeaceConference::Apply` wrapped by the peace layer. |
| `peace.inner_ends` / `suppressed` | The game's own bundle ends seen while we held a reference, and the rebuilds that did not run because of it. |
| `peace.flushes` | Rebuilds that ran at our end. `0` means the game's own bundle, not ours, hit zero, so the speed-up is not proven yet. |
| `peace.rearmed` | Guard against an unbalanced inner end. Must be `0`. |
| `render.skipped` | Frames not drawn while the tick was active (one of every `HOI4_SHIM_RENDER_EVERY`, default 2). |
| `render.boost` | Frames drawn immediately after genuine user input. |
| `render.saved_ms` | Estimate, `skipped x average frame interval` - not a measured wall-time win. |
| `stat.hits` / `neg_hits` | Positive cache hits and cached `ENOENT`/`ENOTDIR` results. |
| `stat.syscall` | Total time spent in real `stat`/`lstat`/`access` syscalls. |

These numbers come from single sessions, not a controlled A/B run; use them to
see which layers are doing work, and set `HOI4_SHIM_*_STATS=1` for per-layer
detail.

---

## Developing

More detail is in [docs/DEVELOPING.md](docs/DEVELOPING.md).  The render layer's
anchors, safety analysis and A/B plan are in
[docs/render-throttle.md](docs/render-throttle.md); peace batching is in
[docs/peace-conference.md](docs/peace-conference.md).

### Architecture and file map

`shim.dylib` is injected into the x86_64 game process under Rosetta 2.  Every
change is in-process and guarded by a verified byte signature.

```
src/
  shim.c         stat/lstat/access cache, sysctl/sysconf CPU clamp, counters
  hook.c         zlib near-5 hooks, stream ownership, trampolines
  patch.c        xchg -> mov and worker ref-transfer patches, rollback
  peace.c        peace-conference batching hooks (off by default)
  peace_scope.h  header-only TLS scope bookkeeping
  alloc.c        mimalloc zone install + foreign-pointer forwarding
  render.c       render throttle, input stamping, deferred sendEvent: swizzle
  sites.c        site table, masked matcher/scanner, sites.ini, LC_UUID
  sites.h        site descriptors and resolution states
  hook.h         zlib ids and test entry points
  patch.h        patch layer API
  log.c/.h       leveled logging (stderr + rotating file)
  report.c/.h    end-of-run summary
  version.h      shim version string
  exports.txt    exported test ABI
tools/doctor.c   offline install/signature checker
test/            offline tests for every layer
packaging/       launcher, install/uninstall, config templates, apps
docs/            developing notes, profiles, per-layer design
```

### The 21 sites and five layers

| Layer | Sites | Examples | Default |
|---|---|---|---|
| zlib | 10 | `inflateInit2_`, `inflate`, `deflate`, `crc32`, `adler32`, reset entry points | on |
| xchg | 2 | `XCHG_STATE_1`, `XCHG_STATE_2` | on |
| worker | 2 | `WORKER_DEC`, `WORKER_INC` | on |
| peace | 3 | `PEACE_APPLY`, `THEATRE_BEGIN`, `THEATRE_END` | off |
| render | 4 | `RENDER_FRAME`, `TICK_HOURLY`, `INPUT_MOUSE`, `INPUT_KEY` | off |

The stat cache and CPU clamp are interposed libc calls, not entries in the
site table, so the 21 counted sites are the ones the doctor resolves.

### Startup and the deferred render swizzle

Every layer is a `__attribute__((constructor))` in the dylib.  Constructors may
only do plain data/TLS/mutex work.  In particular the render layer installs its
hooks and the SDL input fallback from the constructor, but it defers the
`-[NSApplication sendEvent:]` swizzle to the first main-thread render frame:
looking up `NSApplication` too early can run `+[NSApplication initialize]`
before AppKit's run loop exists, which recurses in `malloc` under the mimalloc
zone.  The swizzle is installed once (CAS-guarded), only when `NSApp` is
non-nil, and the SDL fallback stays until it succeeds.  Tick stamping and the
frame limiter work with either input source.  Full design:
[docs/render-throttle.md](docs/render-throttle.md).

### Site resolution and LC_UUID rescan

Each site has a masked signature, an unslid `vmaddr_hint`, a kind (near hook or
byte patch) and a safety group.  Resolution first tries the hint (or a
configured `vmaddr`) when it lies in executable memory and the mask matches.
Otherwise it scans the executable `__TEXT` range: exactly one match is
`SCAN`, none is `MISS`, more than one is `AMBIGUOUS`.

`sites.ini` starts with the main executable's `LC_UUID`, read through
`_NSGetMachExecuteHeader()` (image 0 is the inserted dylib under Rosetta):

* **match** - hints and manual overrides are tried first;
* **mismatch** - the game updated: hints/overrides are ignored, `__TEXT` is
  rescanned, and the file is rewritten atomically (temp file + `fsync` +
  `rename`, old content in `sites.ini.bak`) with the new UUID and scanned
  addresses.  Comments, `enabled` flags and manual `vmaddr` lines are kept.
  A read-only home or a non-regular `HOI4_SHIM_SITES_INI` only logs a warning.

`HOI4_SHIM_FORCE_RESCAN=1` forces the rescan; `HOI4_SHIM_NO_HINTS=1` disables
hints without rewriting.  The file is only rewritten when at least one site
resolved, so a non-game process never clobbers it.

### Test suite

`make test` runs the offline binaries with the shim injected; it never launches
the game.

* `test_prog` - stat cache and CPU clamp; also checks the log and
  `last-run.txt` in a throwaway `HOME`.
* `test_hook` - zlib hook install and stream routing.
* `test_alloc` - mimalloc zone and foreign pointers.
* `test_patch` - xchg -> mov semantics and refusal paths.
* `test_sites` - masked scanner, `sites.ini` parser/merge, UUID rescan.
* `test_peace` - peace TLS bookkeeping, prologue windows, patch bytes.
* `test_render` - limiter core with a fake clock and the shared input stamp.
* `test_qos` - QoS decision table plus live pthread QoS read-back through the
  interposer: TBB churn (a second wave still promotes after the first exits),
  concurrent oversubscription (only `p_budget - 1` promoted, the rest capped)
  and `HOI4_SHIM_QOS=0` pass-through (also run with `HOI4_SHIM_P_CORES=4` and
  `2`).
* `test_swizzle` - `method_exchangeImplementations` on a dummy ObjC class.
* `test_render_init` - loads the shim with the render layer enabled into a
  process that links no AppKit; a guard dylib aborts on any `NSApplication`
  lookup during load, proving the constructor path does not touch it.

### Adding or updating a site

1. Add an id to `enum site_id` in `src/sites.h`.  Do not reorder the zlib ids:
   `test/test_hook.c` uses them as an ABI.
2. Add a row to `g_table` in `src/sites.c` with a masked signature taken from
   the game binary.
3. If it is hooked, add runtime state and a thunk in the owning layer, then
   `hoi4_shim_sites_set_thunk(id, thunk)`.
4. Add the section name to `packaging/sites.ini` and the template comment.
5. Add it to the report if it has counters.
6. Run `make test` and the doctor against the game app.

If only addresses moved, no code change is needed: the signature scan finds
them.  If a site is `[miss]`, disassemble around the old address, take the new
prologue bytes, and update the signature (wildcard bytes with a mask when one
byte varies).

### Rosetta 2 gotchas

These explain why the code looks the way it does; do not "simplify" them
without re-testing under Rosetta.

* **`dlsym(RTLD_NEXT, ...)` can return our own replacement.**  Read the
  original from the `__DATA,__interpose` table's `replacee` slot instead.
  Calling `dlsym` from a constructor can also deadlock on dyld's lock.
* **`_dyld_get_image_header(0)` is not the main executable.**  Use
  `_NSGetMachExecuteHeader()`.
* **`__PAGEZERO` spans the low 4 GB but is not mapped.**  An address check must
  require `VM_PROT_READ` (and `VM_PROT_EXECUTE` for hints).
* **`xchg` -> `mov` is valid only because the old value is discarded.**  `mov`
  is a release store on x86 TSO; re-verify that assumption for a new site.
* **Do not suspend threads while patching.**  `thread_suspend()` on Rosetta's
  helper threads can deadlock.  Hooks are installed from constructors, before
  the game starts its own threads.

### Branch and merge workflow

`main` is the stable line.  Do work on a topic branch, preferably in its own
git worktree so the main checkout stays usable:

```sh
git switch -c fix/my-change main
# edit, build, test
make test
git add -A && git commit -m "fix: ..."
git switch main
git merge --no-ff fix/my-change
```

Keep each branch focused, run `make test` before committing, and do not rewrite
history that others may have based work on.  Merge commits are the norm in this
repository.

### Build

```sh
make            # shim, doctor and test binaries
make test       # all offline tests
make doctor GAME=/Applications/hoi4.app
make dist       # end-user package in dist/
make fmt        # clang-format when available
```

The first build downloads and builds zlib-ng and mimalloc into `third_party/`
(so it needs network); `clang` and `cmake` are required.
