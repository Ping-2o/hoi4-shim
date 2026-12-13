# Developing hoi4-shim

This document is for people changing the shim.  User documentation is in
[../README.md](../README.md).

## What this is

`shim.dylib` is an x86_64 dylib injected into the x86_64 HOI4 process running
under Rosetta 2 on Apple Silicon.  It has no install-time effect on the game:
all changes are in-process and all of them are guarded by byte signatures.

The shim is fail-open by design.  A site that cannot be verified is skipped and
the native code keeps running.  The only unsafe outcome the code explicitly
avoids is mixing native zlib state with zlib-ng state, which is why the stream
group is all-or-nothing.

## File map

```
src/
  shim.c       stat/lstat/access cache, sysctl/sysconf CPU clamp, stat counters
  hook.c       zlib near-5 hooks, stream ownership tracking, trampolines
  patch.c      xchg -> mov and worker ref-transfer byte patches, rollback
  peace.c      peace-conference batching hooks (off by default)
  peace_scope.h  header-only TLS scope bookkeeping for peace.c and its test
  alloc.c      mimalloc zone install + foreign-pointer forwarding
  sites.c      the site table, masked matcher/scanner, sites.ini, fingerprint
  sites.h      site descriptors, resolution states, public helpers
  hook.h       zlib hook ids + exported test entry points
  patch.h      patch layer API
  render.c/.h  render throttle, input classification, ObjC swizzle
  qos.c/.h     P/E-core QoS pinning (pthread_create interposer, budget state)
  log.c/.h     leveled logging (stderr + rotating file)
  report.c/.h  end-of-run summary (last-run.txt / HOI4_SHIM_STATS)
  version.h    shim version string
  exports.txt  symbols exported from the dylib (test ABI only)
tools/
  doctor.c     offline install/signature checker (links sites.o + log.o)
test/
  test_prog.c  stat cache + CPU clamp through the injected shim
  test_hook.c  zlib hook install + stream routing (test_stubs.S supplies code)
  test_alloc.c mimalloc zone + foreign pointers
  test_patch.c xchg -> mov semantics and refusal paths
  test_sites.c masked scanner + sites.ini parser
  test_peace.c peace TLS bookkeeping, prologue windows, patch bytes
  test_render.c limiter core with a fake clock
  test_qos.c   QoS decision table + live pthread QoS read-back;
               libtbb_fake.c builds a libtbb-named dylib for classification
packaging/     launcher app, install/uninstall, QUICKSTART, config templates
```

## Startup order

Every layer is a `__attribute__((constructor))` in the dylib:

1. `report_start` records the monotonic start time.
2. `shim_init` resolves the interposed originals, computes the game prefix and
   the CPU limit.
3. `alloc_init` installs the mimalloc zone.
4. `zlib_hook_init` assigns thunks, calls `hoi4_shim_sites_init()` once, and
   installs the zlib hooks.
5. `patch_init` calls `hoi4_shim_sites_init()` (idempotent) and applies the
   byte patches.
6. `peace_init` resolves the three peace sites and, only when
   `HOI4_SHIM_PATCH_PEACE=1`, installs the batching hooks (all-or-nothing).
7. `qos_init` reads the P-core budget, raises the main thread to
   `USER_INTERACTIVE` and enables the `pthread_create` interposer (the
   interposer itself passes through until this point).  It is linked last so
   the stat-cache locks already exist when it logs; every constructor still
   runs before the game creates a thread.

`hoi4_shim_sites_init()` is idempotent and must stay callable from any
constructor: it loads the config, reads the fingerprint, resolves every site,
applies the stream-group rule and logs the result.

At exit, each layer's destructor prints its optional per-layer stats
(`*_STATS`), and `report_finish` writes the summary.  Destructor order does not
matter for the summary because it only reads counters that live in static
storage.

## QoS pinning

`qos.c` interposes `pthread_create` (same `__DATA,__interpose` pattern as
`alloc.c`; the original comes from the replacee slot, never `dlsym`).  The
caller is classified with `dladdr(__builtin_return_address(0))`: an image path
containing `libtbb` is a TBB worker, everything else is background.  The main
thread is raised to `USER_INTERACTIVE` in the constructor.

`hoi4_shim_qos_decide()` is the pure state machine shared by the live wrapper
and `test_qos`:

* main -> `USER_INTERACTIVE`
* TBB worker that holds a P slot -> `USER_INITIATED` (promoted)
* TBB worker without a slot -> `UTILITY` (capped)
* background -> `UTILITY`

The budget is `hw.perflevel0.physicalcpu` (or `HOI4_SHIM_P_CORES`), so the main
thread plus the promoted workers exactly fill the P cluster.

Promotion is a live slot pool, not a monotonic counter.  `free_slots` starts at
`p_budget - 1` and a TBB worker takes one with CAS; `live_promoted` and
`peak_promoted` track the holders.  The thread registers a `pthread_key_t`
whose destructor returns the slot when it exits, so TBB's create/retire churn
across startup, menu and save load reuses the same budget.  `_Thread_local
tls_has_slot` makes a repeated acquire on an already-promoted thread
zero-atomic.  A worker that finds no free slot is set to `UTILITY` once (TLS
guarded) and counted in `capped_total`; it cannot promote later because it has
already run.

The `qos:` report line carries `p_budget`, `main_qos`, `live_promoted`,
`peak_promoted`, `promotions_total`, `capped_total`, `tbb_workers_created` and
`background_demoted`.  The healthy case is `peak_promoted <= p_budget - 1` and
`capped_total == 0` unless TBB genuinely had more workers alive at once than
the budget allows; `live_promoted` is 0 at exit when TBB has torn its pool
down.  `test_qos` checks the decision table, then creates real pthreads
through the shim and reads the assigned class back with
`pthread_get_qos_class_np` (a `libtbb-fake.dylib` makes the TBB path testable).
It covers TBB churn (two waves), concurrent oversubscription, and the
`HOI4_SHIM_QOS=0` pass-through.

## Site resolution

`site_desc` (in `src/sites.h`) describes one place in the game image:

* `sig` / `mask` / `window_len` - the masked byte window.
* `vmaddr_hint` - the unslid address in the build the signature came from.
* `kind` - `NEAR_HOOK` (5-byte JMP) or `BYTE_PATCH`.
* `group` - `STREAM` (all-or-nothing), `STATELESS`, or `NONE`.
* `patch_off`, `from_byte`, `to_byte` - for `BYTE_PATCH`.
* `copy_len`, `need_trampoline` - for `NEAR_HOOK`.

Resolution (`resolve_site`):

1. If the hint (or configured `vmaddr`) lies in an executable segment and the
   masked signature matches there, the site is `HINT`.
2. Otherwise scan the executable `__TEXT` range for the masked signature.
   Exactly one match is `SCAN`; zero is `MISS`; more than one is `AMBIGUOUS`.
3. Disabled sites are `DISABLED`.  A resolved stream site whose group was
   turned off becomes `GROUP_OFF`.

`hoi4_shim_scan_masked` anchors on the first exact byte and uses `memchr`, so
the common case is a fast pass over the text segment.

### Versioned `sites.ini`

`hoi4_shim_sites_init()` reads the main executable's `LC_UUID` through
`_NSGetMachExecuteHeader()` (`_dyld_get_image_header(0)` is the inserted dylib
under Rosetta) and compares it with the top-level `uuid = ...` line in
`sites.ini`:

* **match** - hints (and configured `vmaddr` overrides) are tried first, as
  before.
* **mismatch** - the game updated: every hint and `vmaddr` override is ignored,
  `__TEXT` is fully scanned, and each site still needs exactly one masked
  match.  Ambiguity leaves the site unresolved and an all-or-nothing group with
  an unresolved member goes `group_off`.
* After a mismatch the file is rewritten atomically (temp file + `fsync` +
  `rename`, previous content in `sites.ini.bak`) with the new uuid and the
  scanned addresses.  The merge keeps comments, unknown keys, `enabled` flags
  and manual `vmaddr` lines; only `vmaddr = ... # auto` lines are regenerated.
  A read-only home or a non-regular `HOI4_SHIM_SITES_INI` (e.g. `/dev/null`)
  only logs a warning: the in-memory resolution is still applied.
* `HOI4_SHIM_FORCE_RESCAN=1` forces the rescan and `HOI4_SHIM_NO_HINTS=1`
  disables hint use without rewriting.  `sites.ini` is only rewritten when at
  least one site resolved, so a non-game process never clobbers it.

## Adding a site

1. Add an id to `enum site_id` in `src/sites.h`.  **Do not reorder the zlib
   ids**: `test/test_hook.c` uses them as an ABI.
2. Add a row to `g_table` in `src/sites.c` with a signature copied from the
   game binary.
3. If it is hooked, add runtime state in the owning layer and a thunk, then
   `hoi4_shim_sites_set_thunk(id, thunk)` in that layer's `assign_thunks()`.
4. Add a section name to the `sites.ini` template comment in `write_template()`
   and in `packaging/sites.ini`.
5. Add it to the report if it has counters.
6. Run `make test` and `./hoi4-shim-doctor --game /path/to/hoi4.app`.

## How the layers work

### stat cache (`shim.c`)

`__DATA,__interpose` replaces `stat$INODE64`, `lstat$INODE64`, `access`,
`sysctlbyname`, `sysctl` and `sysconf`.  64 shards x 256 direct-mapped slots,
keyed by a string (`s:<path>`, `l:<path>`, `a:<path>:<mode>`).  Only successful
lookups are cached, and paths under
`~/Documents/Paradox Interactive/Hearts of Iron IV/` are never cached (the game
writes saves there).  `fstat` is never cached.

### CPU clamp (`shim.c`)

`hw.perflevel0.logicalcpu` (P-core count) is read with the original
`sysctlbyname` and used as the limit for `hw.logicalcpu`, `hw.logicalcpu_max`,
`hw.ncpu`, `hw.physicalcpu`, `hw.physicalcpu_max`, the equivalent `sysctl` MIBs
and `_SC_NPROCESSORS_ONLN`/`_SC_NPROCESSORS_CONF`.  `HOI4_SHIM_CPUS` overrides
the limit.

### zlib (`hook.c`)

Each of the ten zlib entry points gets a 5-byte relative `JMP` to a thunk.
`z_stream` state must never cross implementations, so a stream is recorded as
inflate/deflate-owned when it is initialised through our thunk.  Process/end/
reset thunks route owned streams to zlib-ng and unowned streams to the native
function through a relocated trampoline (the first `copy_len` bytes are copied
and followed by a jump back).

Installation is rolled back if any member of the stream group fails.  The stateless
entries (`crc32`, `adler32`) are independent.

### mimalloc (`alloc.c`)

`_mi_macos_override_malloc()` registers the zone; `alloc.c` then wraps its
`malloc`/`free`/`size`/`realloc`/... entry points.  Pointers inside the
mimalloc heap go to mimalloc.  Foreign pointers are dispatched by walking the
zone registry and asking each zone's `claimed_address()`, with the saved
default zone as fallback.  `malloc_zone_from_ptr()` is deliberately not used:
it can call the zone's `size()`, which is our wrapper, which would recurse.

### xchg patch (`patch.c`)

The game's state-release store is `mov eax, imm32; xchg [rbx+0x48], eax`.  On
x86_64 TSO a `mov` store is already a release store, and the discarded return
value of `xchg` is never used, so `0x87` can be rewritten to `0x89` in place.
Both encodings are `87|89 43 48`.  The whole window (including the `mov`) is
verified first; a mismatch refuses the site.

## Rosetta 2 gotchas found so far

These are the reasons the code looks the way it does.  Do not "simplify" them
without re-testing under Rosetta.

* **`dlsym(RTLD_NEXT, ...)` resolves to our own replacement.**
  Under Rosetta the process-wide interposition applies to `dlsym`'s lookup, so
  asking for `sysctlbyname` returns `shim_sysctlbyname`.  Assigning that to
  `orig_*` makes the replacement call itself until the stack overflows.  Worse,
  libSystem calls `stat`/`sysctlbyname` from its own initializer before our
  constructor runs, and `dlsym` at that point can deadlock on dyld's lock.
  The fix: read the original from the interpose table's replacee slot, which
  dyld binds before any initializer.  `interpose_original()` does exactly that.
* **`_dyld_get_image_header(0)` is not the main executable.**  With
  `DYLD_INSERT_LIBRARIES` image index 0 can be the inserted dylib.  Use
  `_NSGetMachExecuteHeader()`, which always returns the real main image.
* **`__PAGEZERO` spans the low 4 GB but is not mapped.**  Any "is this address
  in the image?" test must check `initprot & VM_PROT_READ` (or `EXECUTE`), or a
  bad hint/override faults on read.
* **`xchg` -> `mov` semantics.**  `xchg [mem], reg` is implicitly locked and
  returns the old value; the game discards it.  A plain `mov` is a release
  store on TSO.  The patch is only valid because the return value is unused -
  verify that before applying it to a new site.
* **Do not suspend threads while patching.**  `thread_suspend()` on Rosetta's
  helper threads can deadlock the process.  Instead the code reads every other
  thread's PC and refuses to patch while one is inside the main image's
  executable text.  Hooks are installed from constructors, before the game
  starts its own threads.

## Tests

`make test` runs five offline binaries with the shim injected via
`DYLD_INSERT_LIBRARIES`.  They never launch the game.

* `test_prog` - 1000 `stat` calls on a file, checks the cache and the CPU
  clamp.
* `test_hook` - installs zlib hooks on stub functions, checks that owned
  streams go to zlib-ng and foreign streams go to the native trampoline.
* `test_alloc` - checks the mimalloc zone is default and that foreign
  pointers can be freed/sized/reallocated.
* `test_patch` - checks the xchg -> mov rewrite preserves the stored value and
  refuses mismatches.
* `test_sites` - checks the masked scanner and the sites.ini parser.
* `test_peace` - checks the peace TLS scope bookkeeping, the 1.17 prologue
  windows (whole instructions) and a jump write/rollback on prologue stubs.
  With a game binary (argv or `HOI4_SHIM_TEST_GAME`) it also verifies the
  embedded signature windows against the file.
* `test_render` - the limiter core with a fake clock, the NSEvent classify
  table, the boost-arming rule and a sticky-burst scenario driving the same
  input path the `sendEvent:` swizzle uses.
* `test_swizzle` - an ObjC dummy class: `method_exchangeImplementations` runs
  the replacement, the replacement reaches the original exactly once, and
  unswizzling restores the method.
* `test_sites` also covers uuid parsing/compare, the rescan decision, the
  sites.ini merge (enabled flags and manual overrides) and the atomic rewrite
  in a temporary directory.

`make test` also runs `test_prog` once more in a throwaway `HOME` with
`HOI4_SHIM_LOG_LEVEL=debug` and checks that the log file and `last-run.txt`
were written.

The exported symbols used by the tests are listed in `src/exports.txt`; only
those test helpers and the pure limiter/classify functions are exported.

## Building the vendored dependencies

The Makefile downloads and builds them on demand:

```sh
make zlib-ng     # third_party/zlib-ng-build/libz.a (ZLIB_COMPAT, static)
make mimalloc    # third_party/mimalloc-build/libmimalloc.a (MI_OSX_ZONE=1)
```

Both are configured with `-DCMAKE_OSX_ARCHITECTURES=x86_64` and a 10.13
deployment target.  mimalloc is patched (`third_party/mimalloc-hoi4-shim.patch`)
so its zone override does not install itself from a constructor; `alloc.c`
decides when.

## The doctor

`tools/doctor.c` links `sites.o` + `log.o` only.  It maps the game binary from
disk, finds the x86_64 slice of a thin or fat Mach-O, locates the executable
`__TEXT` segment, and checks each site's hint and scan against the file bytes
(no slide on disk).  It never executes game code and never loads the shim.

Exit codes: `0` all checks passed, `1` a check failed, `2` usage/path error.

## Style

* C11, `-Wall -Wextra`, no C++ in the shim.
* Keep the comments that explain a non-obvious constraint (especially the
  Rosetta ones).  Remove comments that restate the code.
* `make fmt` applies `clang-format` when it is installed.
