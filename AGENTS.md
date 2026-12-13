# AGENTS.md

Guidance for AI coding agents working on **hoi4-shim**.

## What this is

An x86_64 (Rosetta 2) shim dylib that loads into Hearts of Iron IV on macOS via
`DYLD_INSERT_LIBRARIES` and applies runtime-only optimizations:

- stat/lstat/access cache for read-only game paths
- CPU-count clamp to P-cores (`sysctlbyname`, `sysctl(3)`, `sysconf`)
- zlib-ng redirect with per-stream ownership tracking
- mimalloc zone with foreign-pointer handling
- `xchg -> mov` patches in the worker loop
- a signature-resolved site table (`sites.ini` overrides)

## Hard rules

1. **Never modify the game binary or its bundle on disk.** All hooks and patches
   are runtime-only (`VM_PROT_COPY`, trampolines, interpose).
2. **Never launch the game** as part of automated work. Verify offline with
   `make test`, `make doctor`, and unit tests.
3. **Fail open.** If a signature does not resolve uniquely, skip the site, log
   it, and keep native behavior. Never guess an address.
4. x86_64 only, `-mmacosx-version-min=10.13`.
5. Keep `make test` green and `make doctor` OK on the 1.17 binary.

## Layout

```
src/shim.c      stat cache, CPU clamp, entry point
src/hook.c      near-5 hook engine, zlib thunks, stream ownership
src/patch.c     in-place byte patches (xchg->mov)
src/peace.c     peace-conference batching hooks (off by default)
src/peace_scope.h  header-only TLS scope bookkeeping (unit-tested)
src/alloc.c     mimalloc zone install and malloc interposition
src/sites.c     central site table, masked-signature resolver, sites.ini
src/log.c       leveled logging (stderr + rotating file)
src/report.c    run summary (last-run.txt)
tools/doctor.c  offline site/signature checker
packaging/      launcher, install/uninstall, QUICKSTART, templates
test/           offline tests for every layer
docs/           DEVELOPING.md
```

## Build and test

```
make            # shim.dylib + test binaries
make test       # all offline tests
make dist       # end-user bundle in dist/
make doctor     # offline signature check against a game app
make fmt        # clang-format if installed
```

The first build fetches zlib-ng and mimalloc into `third_party/`, so it needs
network. `clang` and `cmake` are required.

## Adding or updating a site

1. Add an entry to the table in `src/sites.c` (`vmaddr_hint`, masked signature,
   kind, group, patch offset/bytes, thunk).
2. Implement or reuse the thunk in `src/hook.c` / `src/patch.c`.
3. Run `make dist && ./dist/hoi4-shim-doctor --game <hoi4.app>` and confirm the
   site resolves (`hint` or unique `scan`).
4. Add or extend a test in `test/`.

## Rosetta / macOS gotchas already hit

- `dlsym(RTLD_NEXT, ...)` returns the interposer itself under Rosetta. Read the
  original from the `__DATA,__interpose` table's `replacee` slot instead.
- `_dyld_get_image_header(0)` returns the inserted dylib, not the game. Use
  `_NSGetMachExecuteHeader()` and derive the slide from `__TEXT.vmaddr`.
- `__PAGEZERO` spans the low 4 GB and is not mapped. Require `VM_PROT_READ`
  (and `VM_PROT_EXECUTE` for hints) and advance `cmdsize` before any `continue`.
- `xchg r/m32, r32` has an implicit `LOCK`. `mov` is a valid release store on
  x86 TSO only because the returned old value is discarded; re-verify if the
  site changes.
- The zlib stream group is **all-or-nothing**: one unresolved member disables
  the whole group to avoid mixed zlib/zlib-ng state.
- Addresses in the table are unslid VM addresses for the 1.17 build
  (`LC_UUID D7EC9213-B425-327C-BE2A-2DCF08F369E4`).

## Environment knobs

`HOI4_SHIM_STAT`, `HOI4_SHIM_CPUS`, `HOI4_SHIM_QOS`, `HOI4_SHIM_P_CORES`,
`HOI4_SHIM_STATS`, `HOI4_SHIM_ZLIB`,
`HOI4_SHIM_ZLIB_STATS`, `HOI4_SHIM_MIMALLOC`, `HOI4_SHIM_MIMALLOC_STATS`,
`HOI4_SHIM_PATCH_XCHG`, `HOI4_SHIM_PATCH_WORKER`, `HOI4_SHIM_PATCH_PEACE`,
`HOI4_SHIM_PATCH_RENDER`, `HOI4_SHIM_RENDER_EVERY`, `HOI4_SHIM_RENDER_QUIET`,
`HOI4_SHIM_RENDER_STATS`, `HOI4_SHIM_PATCH_STATS`, `HOI4_SHIM_PEACE_STATS`,
`HOI4_SHIM_PEACE_REL32`,
`HOI4_SHIM_LOG`,
`HOI4_SHIM_LOG_LEVEL`, `HOI4_SHIM_REPORT`, `HOI4_SHIM_SITES_INI`,
`HOI4_SHIM_FORCE_RESCAN`, `HOI4_SHIM_NO_HINTS`.
