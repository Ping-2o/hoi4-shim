# Peace-conference main-thread freeze: vFunc_5 and the theatre rebuild bundle

Status: **batching hooks implemented behind `HOI4_SHIM_PATCH_PEACE=1`, off by
default.**  The hooks are runtime-only, signature-guarded and fail-open; the
in-game replay test below has not been run yet, so the knob stays off until it
passes.  This document records the call-graph findings, the one coalescing
mechanism that does exist in 1.17, the implemented hook design, its counters,
and the replay test that must prove the deferral before the knob is enabled by
default.

All addresses are unslid VM addresses of the 1.17 x86_64 build
(`LC_UUID D7EC9213-B425-327C-BE2A-2DCF08F369E4`), disassembled with
`otool -tvV` (or `llvm-objdump --disassemble`) on the binary file (no Binary
Ninja, no game run).

## TL;DR

* `sub_101248200` is `CPeaceConference::vFunc_5`, a **command
  deserializer/dispatcher**: it switches on a 16-bit command id in `edx`
  (32-entry jump table at `0x10124ac54`) and, per command, reads arguments from
  a binary stream and calls a stored callback.
* Every one of its 263 call instructions is either an STL/boost support
  routine (map lookup, string/vector growth, `operator new`, `memcpy`,
  `std::function` construction) or a virtual/`boost::function` dispatch whose
  target is runtime data.  **There is no direct call to an area/theatre
  rebuild** in this function.
* The state flips happen behind the two `boost::function` invocations at
  `0x101248bc8` and `0x10124a29b`, and behind virtual calls on command
  objects.  Their targets are not statically resolvable, so "called once per
  treaty" vs "called once per area" cannot be established statically.
* The **actual bundle mechanism exists in 1.17** even though the names
  `BeginBundle`/`EndBundle` do not: `0x100a674b0` (begin) and `0x100a67540`
  (end) refcount two globals and run the rebuild `0x100a65a50` only when the
  counters reach zero.  This is the natural coalescing point, and the design
  below extends that refcount across a peace round.
* There are 14 begin/end call-site pairs in the image, including controller
  changes and diplomatic actions.  Whether the peace path opens one bundle per
  treaty/state (the freeze case) or one per round can only be settled with a
  runtime trace, which the replay test covers.

## 1. Function layout

| property | value |
| --- | --- |
| entry | `0x101248200` |
| code end (last real instruction) | `0x10124ac51` |
| jump table (data) | `0x10124ac54`, 32 x rel32 |
| next function | `0x10124ace0` |
| extent | `0x4a54` code bytes (19,028) |
| basic blocks (leader analysis) | 350 |
| call instructions | 263 (about 150 direct, the rest virtual/`*` calls) |
| returns | one shared epilogue at `0x10124a878` |

The sole reference to `0x101248200` in the image is the vtable slot at
`0x10329ed68`, in a function-pointer table with address point
`0x10329ed40`; `0x10329ed68` is slot 5, consistent with the reported
`vFunc_5`.

Note: the briefing's "10,062 bytes / 337 blocks / 256 calls" matches the block
and call counts closely but not the extent; the measured code extent above
runs to the switch table at `0x10124ac54`.

### Dispatch structure

`edx` is compared against command ids.  The handled ids are:

| id | body | shape |
| --- | --- | --- |
| `0xdd` | `0x101249f15` | tail call `0x1029b6fb0` |
| `0x2835` | `0x1012489fd` | loop b73 (beneficiary list) |
| `0x292e` | `0x10124a2ac` | single object |
| `0x292f` | `0x10124a895` | single object |
| `0x296b` | `0x101249f37` | tail call `0x1029b75f0` |
| `0x2aad` | `0x101249066` | tail call `0x1029b75f0` |
| `0x2efd` | `0x101249c67` | store int at `this+0x18` |
| `0x2efe` | `0x101249c80` | store int at `this+0x1c` |
| `0x2f66` | `0x101248314` | loop b13 |
| `0x3108` | `0x10124825c` | single object |
| `0x3120` | `0x1012490bb` | loop b135 |
| `0x3121` | `0x1012493d2` | loop b161 |
| `0x3125` | `0x1012496f2` | loop b187 |
| `0x3127` | `0x10124995c` | loop b202 |
| `0x320d` | `0x101249f57` | loop b254 |
| `0x32db` | `0x101249066` | tail call `0x1029b75f0` |
| `0x32e0` | `0x101249c99` | loop b225 |
| `0x3af6` | `0x10124863d` | loop b42 |
| `0x4b89` | `0x101249f0c` | tail call `0x1029b75f0` |

Every other id branches to `0x10124a879` (the shared error/return path).

### Outer loops

Back edges found in the function (header <- latch).  The b13/b42/b73/b135/
b161/b187/b225/b253 families are the eight command bodies; the two-block loops
are container move/destroy loops.

| header | latches | role |
| --- | --- | --- |
| `0x101248340` b13 | b34 | case `0x2f66` outer loop |
| `0x101248361` b15 | b36 | nested stream-parse loop |
| `0x101248660` b42 | b64 | case `0x3af6` outer loop |
| `0x101248668` b43 | b68 | nested stream-parse loop |
| `0x101248a40` b73 | b84 | case `0x2835` outer loop |
| `0x101248a48` b74 | b122,b123 | case `0x2835` work loop |
| `0x101248be0` b89 | b108-b111 | inner loop over beneficiary vector |
| `0x101248d60` b101 | b102 | array move loop |
| `0x1012490d0` b135 | b146 | case `0x3120` |
| `0x101249260` b150 | b151 | array move loop |
| `0x1012493f0` b161 | b172 | case `0x3121` |
| `0x101249580` b176 | b177 | array move loop |
| `0x101249710` b187 | b198 | case `0x3125` |
| `0x1012498a0` b202 | b203 | array move loop |
| `0x101249cc0` b225 | b236 | case `0x32e0` |
| `0x101249e50` b240 | b241 | array move loop |
| `0x101249cc8` b226 | b247 | nested loop |
| `0x101249f80` b253 | b275 | case `0x320d` |
| `0x101249f88` b254 | b276,b279 | nested loop |

## 2. Call graph

### Direct callees (dominant, by call count)

| target | calls | size | classification |
| --- | --- | --- | --- |
| `0x1029abd30` | 27 | 10 B | accessor `lea rax,[rdi+0x18]; ret` |
| `0x10018e950` | 21 | 1157 B | container/string support (memcpy/memmove paths) |
| `0x102a64d72` | 13 | 6 B | import thunk -> `memcpy` |
| `0x1029b5a70` | 12 | 1122 B | container/string support |
| `0x10018ede0` | 12 | 754 B | container/string support |
| `0x1029b4cb0` | 9 | 59 B | container support |
| `0x1029bfa50` | 9 | 10 B | `operator new` thunk |
| `0x10115f6d0` | 8 | 10 B | accessor -> `0x10115f3e0` |
| `0x1029b61d0` | 6 | 1465 B | stream/container read support |
| `0x102a10ed0` | 2 | 347 B | **`boost::function` invoke** (callback dispatch) |
| `0x1012679b0` | 1 | 288 B | `std::map::find` (red-black walk) |
| `0x100e76060` | 1 | 288 B | `std::map::find` (red-black walk) |
| `0x10124ace0` | 1 | 285 B | lookup in vector of pairs by id |
| `0x101009d80` | 1 | 287 B | `lower_bound` over sorted ints |
| `0x101232350` | 1 | 262 B | `std::function`/container ctor |
| `0x101238a80` | 1 | 107 B | `std::function` ctor |
| `0x1012383a0` | 1 | 93 B | `std::function` ctor |
| `0x1029c2820` | 1 | 156 B | assert/exception helper |

The two `boost::function` invokes are the only callback dispatches in the
function:

* `0x101248bc8` inside the case `0x2835` loop (b73/b74), passes the newly
  built beneficiary object stored at `[this+0x218]`.
* `0x10124a29b` inside the case `0x320d` loop (b253/b254).

### Virtual calls

* Stream reads on `[arg1+0x28]`: vtable slots `+0x10` / `+0x18` (read/cache),
  e.g. `0x101248371`, `0x1012483c3`, `0x1012483ff`.  This is I/O bookkeeping
  (cached flag at `+0x64`, position `+0x18`, buffer `+0x20`, size `+0x2c`), not
  game state.
* A process singleton: `[0x1031bc600]` -> object `0x10341def0` -> vtable
  `0x1033d6ee0`; slots `+0x10` = `0x10078ff30`, `+0x18` = `0x10078ff50` are
  allocator/locale-style infrastructure.
* Command-object virtuals created in the case bodies (slots `+0x8`, `+0x10`,
  `+0x18`, `+0x20`), which are the game-logic calls.  They cannot be resolved
  statically because the objects are constructed from vtables chosen at run
  time and the calls go through `std::function` storage.

## 3. The rebuild bundle that does exist in 1.17

The strings `theatremanager.endbundle` and
`FATAL ERROR: Theatre rebuild scope is locked!` live at `0x102f91aed` and
`0x102f91a68`.  Their only code references lead to this pair:

* **begin** `0x100a674b0`: `incl 0x103431a70` and `incl 0x103431ad8`, set
  `0x103431ae0 = 1`.  Debug builds assert both counters were `> 0` when
  nesting.  14 callers.
* **end** `0x100a67540`: `decl` both counters; if either reaches `<= 0` it
  flushes, otherwise returns.  14 callers.

On the zero transition the end path does the real work:

1. `0x100a65a50(&0x103431a10)` and `0x100a65a50(&0x103431a78)` - flush two
   pending structures.  Each flush walks a pending array (`+0x0`/`+0xc`) and
   for each entry calls `0x10115f260`, then for `[entry+0x144]` children calls
   `0x100a56ba0(child, 0)`; it also calls `0x100a621d0`, `0x100a62620` and
   `0x100a62ee0` when the structure is marked dirty (`+0x64`).
2. `0x102a648c8` on two global arrays (`0x103431a58`/`0x103431a64` and
   `0x103431ac0`/`0x103431acc`) - likely buffer free/reset.
3. `0x100a677a0(&0x103431ae0)` and clear the dirty flags.

So the game already has the "refcounted BeginBundle/EndBundle" equivalent, with
nesting: any begin/end pair executed while the counters are non-zero does no
rebuild.  The coalescing question is therefore exactly: **does the peace path
open and close the bundle once per state flip, or once per round?**

The 14 begin and 14 end call sites pair up by proximity as follows (pairing
inferred from the surrounding function, not from symbols):

| begin | end | neighbourhood |
| --- | --- | --- |
| `0x1000f8dbe` | `0x1000f92e7` | chat-sync region |
| `0x10014176c` | `0x100141a1e` | chat-sync region |
| `0x1001fee87` | `0x1001ff030` | `CSetCountryControllerType` execution |
| `0x1006befce` | `0x1006bf5c2` | game-application callback |
| `0x1006c1a22` | `0x1006c1b22` | game-application callback |
| `0x1007430ac` | `0x1007430e5` | `CSetDLCs` region (short scope) |
| `0x1007430f7` | `0x100743146` | `CSetDLCs` region (short scope) |
| `0x100ed4c28` | `0x100ed4d7b` | diplomatic-action command |
| `0x101005f7f` | `0x101005fd3` | derived-variable visitor region |
| `0x10113af34` | `0x10113ba1a` | long scope |
| `0x10113c595` | `0x10113c906` | long scope |
| `0x101165327` | `0x101165338` | very short scope |
| `0x10125f922` | `0x1012605af` | long scope near the peace-conference code |
| `0x101fd92d7` | `0x101fd946d` | UI item |

Several of these already hold one bundle across a large block of work, which is
evidence that the game treats deferral across many mutations as valid.  But
none of them is provably "one per treaty/state" without a runtime trace.

## 4. Why the patch is off by default

A safe coalescing patch must prove three things statically:

1. the deferred work is pure recomputation from game state (so running it once
   at the end gives the same final state),
2. no code between flips reads the derived theatre/area state,
3. no other thread mutates the bundle counters meanwhile.

Only (3) can be argued from the provided facts ("fully serial treaty/area
work, no TBB callees").  (1) and (2) depend on the targets of the
`boost::function` invocations and command-object virtuals, which are runtime
data in a stripped binary.  A patch that suppresses the rebuild would silently
serve stale fronts/areas if (2) fails, and the shim's fail-open rule forbids
guesswork.  Skipping a callback call outright would also skip the state
mutation itself, which is plainly wrong.

## 5. Hook design (implemented, off by default)

All three sites resolve by masked byte window and are skipped if not unique.

| site | address | prologue (verified bytes) | copy_len | thunk |
| --- | --- | --- | --- | --- |
| `PEACE_VFUNC5` | `0x101248200` | `55 48 89 e5 41 57` | 6 | batch scope |
| `THEATRE_BEGIN` | `0x100a674b0` | `55 48 89 e5 48 83 ec 10` | 8 | depth |
| `THEATRE_END` | `0x100a67540` | `55 48 89 e5 53` | 5 | depth / defer |

Whole-instruction check (re-verified with `otool -tvV` on the 1.17 binary and
asserted by `test_peace`):

* `PEACE_VFUNC5`: `push rbp` (1) + `mov rbp,rsp` (3) + `push r15` (2) = 6.
* `THEATRE_BEGIN`: `push rbp` (1) + `mov rbp,rsp` (3) + `sub rsp,0x10` (4) = 8.
* `THEATRE_END`: `push rbp` (1) + `mov rbp,rsp` (3) + `push rbx` (1) = 5.

The site signatures are longer than the copied prologues so they are unique in
`__TEXT` even without the address hint: 32 bytes for `PEACE_VFUNC5`, 23 for
`THEATRE_BEGIN`, 15 for `THEATRE_END`.  The 14 begin and 14 end call sites were
re-counted in this pass (`callq 0x100a674b0` x14, `callq 0x100a67540` x14).

Mechanism (thread-local scope, main thread only; implemented in
`src/peace.c` and `src/peace_scope.h`):

```
peace_vfunc5_thunk(self, cmd, id):
    if peace_enter(tls):            # outermost only
        hold_begin()               # trampoline_begin(); depth++
    frame = cleanup(peace_leave)   # runs on return and on unwinding
    return trampoline_vfunc5(self, cmd, id)

cleanup(peace_leave):
    if peace_leave(tls):           # outermost only
        hold_end()                 # trampoline_end(); depth--
                                   # (depth == 0 here means we flushed)

theatre_begin_thunk():             # game's own inner pairs keep running
    depth++; trampoline_begin()

theatre_end_thunk():
    depth--; trampoline_end()
    if in_scope and depth > 0: suppressed++
    if in_scope and depth == 0: re-begin()   # unbalanced inner pair consumed
                                            # our held reference: re-arm
```

Why the counters stay consistent: the shim only ever adds a balanced
begin/end pair around the scope, so the game's own counters never go negative
and the debug assert (`both > 0` at end) never fires.  Inner bundles keep their
normal refcount behaviour; they simply cannot reach the zero transition while
our reference is held.  If an outer bundle is already open at entry, our end
returns the depth to where it was and that outer bundle's end performs the
rebuild.

The begin/end hooks maintain a shadow depth so we can tell whether our end was
the zero transition (telemetry) and detect the pathological case where an
unbalanced inner end consumes the held reference; the shim then begins again
so its own end stays balanced.  Correctness never depends on the shadow being
exact: the held begin/end pair is always issued.

Exceptional exits: the cleanup attribute issues the held end on unwinding;
`peace.c` is built with `-fexceptions` so this also runs while a game exception
unwinds through the thunk.  A non-main thread passes straight through to the
trampolines: the bundle counters are plain globals owned by the game thread.

Knobs and integration:

* `HOI4_SHIM_PATCH_PEACE=0|1` (default `0` until the replay test passes),
  `HOI4_SHIM_PEACE_STATS=1` for the counters.
* `HOI4_SHIM_PEACE_REL32=1` resolves begin/end by decoding `call rel32` from a
  known caller anchor instead of the two callee scans.  The anchor is a unique
  0x20-byte masked window; at `+0x00` it calls begin and at `+0x11` it calls
  end (`target = next_rip + rel32`).  The decoded addresses must still match
  the callee signatures, otherwise the normal AOB resolution is kept.
* Site ids `SITE_PEACE_VFUNC5`, `SITE_THEATRE_BEGIN`, `SITE_THEATRE_END` in
  `src/sites.h`, rows in `src/sites.c` (`SITE_LAYER_PEACE`,
  `SITE_KIND_NEAR_HOOK`, group `SITE_GROUP_PEACE`), thunks in `src/peace.c`
  following the `hook.c` trampoline pattern.  `hoi4_shim_install_site_hook()`
  / `hoi4_shim_remove_site_hook()` in `hook.c` are the generic install and
  rollback helpers; rollback restores the saved prologue bytes under the same
  "no thread in game text" check.
* Fail-open: the resolver marks the whole PEACE group `GROUP_OFF` when any
  member is unresolved, and `peace.c` refuses to install unless all three are
  resolved (all three are needed - a begin/end hook without the scope hook
  would defer forever, a scope hook without them would double-count).

Residual risks to check in the test: cross-thread begin/end during the scope
(the flush spawns TBB work, so the scope must end before the flush), exception
unwinding out of `vFunc_5` (the thunk must flush in a cleanup path), and
re-entrancy of `vFunc_5`.

## 6. Replay test (required before enabling)

Scenario: late-game **large alliance capitulation** with the biggest possible
conference - e.g. a 1944-45 save where the USSR (or the Allies) capitulates and
100+ countries and 500+ states participate.  Also run one small conference as a
control.

Procedure:

1. Copy the save; fix the RNG seed if the peace AI is deterministic.
2. Baseline: run the conference to completion twice on the unpatched shim,
   recording per-accept wall time (main-thread stall) and writing the final
   save.
3. Patched: run `HOI4_SHIM_PATCH_PEACE=1` on the same save and choices.
4. Compare the post-conference saves: state owner/controller, cores/claims,
   buildings, puppets, faction membership, demilitarized zones must be
   byte-identical after the game's own save normalisation.
5. Instrumented invariants: at each scope end `batch == 0` and the held
   begin has been ended exactly once; `rearmed == 0`; real counters return to
   their entry value.  With the patch, `flushes` should equal the number of
   outermost rounds that started at depth zero, not the number of treaties;
   max single stall must drop and total time must not regress.
6. Abort conditions: any save diff, any assert, any counter underflow, or any
   change in AI behaviour (the AI reads fronts between bids, so a stale read
   would show up as different bid choices).

If the trace shows the peace path already holds one bundle for the whole
round, the patch is unnecessary and the freeze is elsewhere (for example the
per-entry work inside `0x100a65a50`, where the O(N+M) area matching mentioned
in the reference would live).  That alternative was not located in this pass.

## 7. Implementation on this branch

Files: `src/peace.c` (thunks, install/rollback, counters), `src/peace_scope.h`
(header-only TLS bookkeeping, unit-tested directly), `src/peace.h` (report),
`src/sites.c` / `src/sites.h` (three site rows, `SITE_LAYER_PEACE`,
`SITE_GROUP_PEACE`), `src/hook.c` / `src/hook.h` (generic
`hoi4_shim_install_site_hook` / `hoi4_shim_remove_site_hook`),
`src/report.c` (peace section), `test/test_peace.c` +
`test/test_peace_stubs.S`.

Counters (`HOI4_SHIM_PEACE_STATS=1` and the `last-run.txt` summary):

| counter | meaning |
| --- | --- |
| `rounds` | outermost `vFunc_5` entries (peace rounds) |
| `inner_ends` | game bundle ends seen while a scope was active |
| `suppressed` | inner ends that did not reach depth zero (no rebuild) |
| `flushes` | scope ends that reached depth zero (one rebuild each) |
| `rearmed` | inner ends that consumed the held reference and forced a re-begin |
| `max_batch` | deepest `vFunc_5` re-entrancy seen |

Offline verification done in this pass:

* `test_peace` checks the TLS scope (plain, nested, inner ends with and without
  a zero transition, unwinding leave, stale leave).
* `test_peace` verifies the three embedded 1.17 windows against the binary
  when given its path, and asserts `copy_len` is a whole-instruction boundary.
* `test_peace` writes and rolls back a 5-byte jump on assembly stubs carrying
  the exact 1.17 prologues.
* `make test` stays green and
  `./dist/hoi4-shim-doctor --game /Users/pauyedin/Documents/hoi4.app` reports
  all 17 sites `[hint]`, `result: OK`.

Residual risk: a `longjmp`/`terminate` style exit that bypasses unwinding would
leave the TLS scope open (rebuilds stay suppressed until the process ends).
The game uses C++ exceptions, which the `-fexceptions` cleanup handles; this is
recorded rather than guessed around.

Still missing before enabling by default: the in-game replay in section 6.
Specifically, it must show that the deferred rebuild is pure recomputation and
that no code between flips reads derived theatre/area state (the runtime
targets of the two `boost::function` invocations and the command-object
virtuals are not statically resolvable), and that the post-conference save is
identical.  Until then `HOI4_SHIM_PATCH_PEACE` defaults to `0`.
