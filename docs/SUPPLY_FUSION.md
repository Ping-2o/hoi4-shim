# Supply fusion: `$_9` + `$_10` in `CSupplySystem::UpdateSupply(bool)`

Status: **analysis only, no runtime patch shipped.**

This branch adds no patch because the two regions cannot be proven safe to
fuse from the binary alone (see "Hazard analysis"). The instructions require a
design note instead of a guess in that case.

All addresses are unslid vmaddr for the 1.17 x86_64 build
(`LC_UUID D7EC9213-B425-327C-BE2A-2DCF08F369E4`).
`fileoff = vmaddr - 0x100000000` for every address below.

## 1. Target

| item | value |
|---|---|
| function | `CSupplySystem::UpdateSupply(bool)` |
| address | `0x10156b2b0` - `0x10156ead8` (439 basic blocks) |
| parallel regions | 19 lambdas `$_3` .. `$_24` |

Disassembled with
`objdump --disassemble --start-address=... --stop-address=... <game binary>`
(no Binary Ninja; the shared server was not used).

## 2. The two `start_for` constructions

Both regions iterate the same `blocked_range<int>` `[0, count)`, where
`count` is reloaded from `-0x174(%rbp)` (`r13d` at `0x10156c478`,
`r12d` at `0x10156c58a`). Both are guarded by `count > 0`
(`jle 0x10156c661`).

### `$_9`

| what | address (fileoff) | bytes / note |
|---|---|---|
| region build | `0x10156c4bc` .. `0x10156c57e` | first `start_for` |
| vtable LEA | `0x10156c509` (`0x156c509`) | `48 8d 05 20 b8 d4 01` -> `0x1032b7d30` |
| vtable store | `0x10156c510` | `49 89 07` (`movq %rax,(%r15)`) |
| capture +0x18 | `0x10156c52e` | `4d 89 77 18` <- `-0x140(%rbp)` |
| capture +0x20 | `0x10156c539` | `4d 89 6f 20` <- `-0x180(%rbp)` |
| scheduler call | `0x10156c57b` | `ff 50 10` (`callq *0x10(%rax)`) |
| task free | `0x10156c585` | |
| RTTI name | `0x102cefec7` | `...Z23PdxParallelForContainerIR9CPdxArrayIiiEZN13CSupplySystem12UpdateSupplyEbE3$_9...` |

### `$_10`

| what | address (fileoff) | bytes / note |
|---|---|---|
| region build | `0x10156c58a` .. `0x10156c655` | second `start_for`, immediately after the first |
| vtable LEA | `0x10156c5ee` (`0x156c5ee`) | `48 8d 05 83 b7 d4 01` -> `0x1032b7d78` |
| vtable store | `0x10156c5f5` | `49 89 07` |
| capture +0x18 | `0x10156c60c` | `4d 89 77 18` <- same `-0x140(%rbp)` |
| capture +0x20 | `0x10156c610` | `4d 89 6f 20` <- same `-0x180(%rbp)` |
| scheduler call | `0x10156c652` | `ff 50 10` |
| task free | `0x10156c65c` | |
| RTTI name | `0x102ceffa5` | `...ZN13CSupplySystem12UpdateSupplyEbE4$_10...` |

The capture layout is therefore identical: `+0x18` is the
`CPdxArray<CPdxScopedPtr<CCountrySupplySystem>>` (`i_35`) and `+0x20` is the
`CPdxArray<int32_t>` (`i_16`).

## 3. Lambda bodies (verified)

Both bodies have a parallel clone and a serial clone:

| lambda | parallel loop | per-element call | serial loop | per-element call |
|---|---|---|---|---|
| `$_9` | `0x10158158d` | `0x101581575` -> `sub_10152d880` | `0x101581668` | `0x101581654` -> `sub_10152d880` |
| `$_10` | `0x101581b9d` | `0x101581b85` -> `sub_10152e770` | `0x101581c78` | `0x101581c64` -> `sub_10152e770` |

Both bodies have the same shape:

```
i35 = *(this + 0x18);          // element array
i16 = *(this + 0x20);          // index array
idx = i16.data[i];
base = *(i35);                // element table at base + 0x108
call CALLEE(base[idx]);        // each i visited exactly once
```

This confirms the prior analysis: the two lambdas visit the same indices of
the same element array; there is no shared-array argument.

## 4. Callees

| lambda | callee | extent | notes |
|---|---|---|---|
| `$_9` | `sub_10152d880` | `0x10152d880` - `0x10152dabd` | normal path tail-jumps to `0x10152e4f0`; helpers `sub_10152dac0`, `sub_10152dbf0`, `sub_10152df50` |
| `$_10` | `sub_10152e770` | `0x10152e770` - `0x10152e7f7` | tail-jumps to `sub_10152e800` |
| `$_10` | `sub_10152e800` | `0x10152e800` - `0x10152e9a2` | calls 7 large functions |

`sub_10152e800` calls:

`0x101538d40`, `0x101539470`, `0x10153a8e0`, `0x10153dd80`,
`0x10153f3a0`, `0x101540850`, `0x1015419b0`.

Both callees operate on the same country object:

- read `country+0x78` (a global object, checks `+0x454`), `+0x70`, `+0x80`,
  `+0xac`, `+0xb0`, and the supply-node table at `country+0xa0`
  (stride `0x60`);
- write supply-node fields `+0x3c`, `+0x50`, `+0x24` and the sub-array at
  `+0x48` (both walk the table and clear those fields).

They are **not duplicates**: `$_9` and `$_10` are different pipeline stages
with different call trees. The "skip `$_10` after `$_9` has run" variant is
therefore semantically wrong and was rejected.

## 5. Hazard analysis

Let `A(c)` be the `$_9` callee on country `c` and `B(c)` the `$_10` callee.

Original order: parallel `A` over all `c`, **barrier**, parallel `B` over all
`c`.

Fusion per element: each task runs `A(c)` then `B(c)`, with a barrier only at
the end.

- **Same-country order** (`A(c)` before `B(c)`) is preserved. This matters,
  because both stages touch the same node fields of `c`.
- **Cross-country order is not preserved.** Fusion allows `A(c2)` to run
  concurrently with `B(c1)` for `c1 != c2`. That never happens in the original.
  It is safe only if `B(c1)` reads nothing written by `A(c2)` (directly or
  transitively) and there is no shared-global write/write conflict.
- **Evidence that this cannot be proven from the binary:**
  - both phases use the same global manager at `0x103431620`
    (`A` at `0x10152db8d`-`0x10152dba3`, virtual call `*0x50`; the seven `B`
    functions load it repeatedly, e.g. `0x10153952c`, `0x10153a942`);
  - both phases load the same global singletons `0x1031bc600`,
    `0x1031be8e0`, `0x1031bd6e0`, `0x10319aae0`;
  - the seven `B` functions take only country-local pointers as arguments,
    but reach global state through RIP-relative loads, so country isolation
    cannot be concluded from their signatures.

Conclusion: **not provably safe**, so no patch was shipped.

## 6. What would be needed to ship it

1. A semantic proof (static dataflow) that `B(c)` does not read state written
   by `A(c')` for `c' != c`, or an in-game replay proving equivalence.
2. Identification of the exact `operator()`/`execute()` slot in the task
   vtable. The `$_9` vtable at `0x1032b7d30` contains four code pointers
   (`0x10158f0f0`, `0x10158f100`, `0x10158f110`, `0x10158f6f0`) followed by
   `0x10` and the RTTI pointer; which slot runs the range body is unresolved.
3. Replay test:
   - a supply-heavy late-game save and a contested-supply war save;
   - baseline run with a fixed worker count (`HOI4_SHIM_CPUS=1` for
     determinism) dumping per-country supply values and node fields every day;
   - patched run from the same save, requiring byte-identical dumps every day
     and no TBB assertion;
   - then a multi-worker run comparing only supply fields of the final save
     after a fixed number of days;
   - repeat with `HOI4_SHIM_PATCH_SUPPLY=0|1` toggled.

## 7. Sketch of a future patch (not implemented)

- New site `SUPPLY_FUSE_9_10`, env knob `HOI4_SHIM_PATCH_SUPPLY=0|1`,
  fail-open on a masked window mismatch at `0x10156c509` and `0x10156c5ee`.
- Redirect `$_9`'s task `execute` to a shim thunk that loops the range and
  calls both `sub_10152d880(arr[idx])` and `sub_10152e770(arr[idx])`, and make
  `$_10`'s region a no-op (count 0 or a no-op vtable slot).
- This needs a new patch kind: the vtable entries live in `__DATA`
  (`0x1032b7d30`, `0x1032b7d78`) and are 8-byte absolute pointers, which the
  current single-byte `SITE_KIND_BYTE_PATCH` framework cannot express. A
  rip-relative 5-byte hook from the game text to the shim is only usable if
  the thunk is within +/-2 GB.

## 8. Next candidate

`$_16` + `$_23`: locate their vtables through the RTTI strings and the `LEA`
sites in `UpdateSupply`, then check for a RAW across the barrier: does
`$_23`'s callee read totals written by `$_16`'s callee? Same methodology as
above.
