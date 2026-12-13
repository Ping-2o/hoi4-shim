# Peace-conference main-thread freeze: the Apply path and the theatre rebuild bundle

Status: **batching hooks retargeted to `CPeaceConference::Apply`, behind
`HOI4_SHIM_PATCH_PEACE=1`, off by default.**  The hooks are runtime-only,
signature-guarded and fail-open.  The in-game replay test in section 7 has not
been run, so the knob stays off.

All addresses are unslid VM addresses of the 1.17 x86_64 build
(`LC_UUID D7EC9213-B425-327C-BE2A-2DCF08F369E4`).  The verification in this
revision was done with Binary Ninja on the full image
(`hoi4.bndb`), not with `otool` on the file.

## TL;DR

* The old hook target `0x101248200` is `CPeaceConference::vFunc_5`, the
  **persistent-stream member dispatcher**: it switches on a 16-bit member id
  and reconstructs fields of `this` from the reader passed in `arg2`.  Its
  sibling `vFunc_3` (`0x101247810`) serializes exactly the same ids.  It has
  **no direct callers** in the image; it is only reached through the vtable,
  which happens when a `CPeaceConference` is read from a stream (save load /
  multiplayer sync), not during a live single-player conference.
* A live run with the old target logged `rounds=0 inner_ends=0 ...`: the thunk
  was never entered.  The install itself was fine (log: `batching hooks
  installed`; a 5-byte jump at the confirmed vtable target).
* The function that actually runs during a normal conference is
  `CPeaceConference::Apply` at **`0x10124f620`**, reached from
  `sub_10124d5b0` (`0x10124d5b0`) after the winners/losers are computed.
* Apply **already holds one theatre bundle** for almost its whole body:
  `sub_10125ef60` ends with `sub_100a674b0()` (begin), and `sub_10125fb20`
  ends with `sub_100a67540()` (end).  The rebuild `0x100a65a50` therefore
  already runs once per Apply, on the zero transition.  The shim's extra hold
  only extends the deferral over the preparation phase before the game's own
  begin; the counters in section 6 measure whether that matters.
* The hook was moved from `PEACE_VFUNC5` to `PEACE_APPLY`
  (`0x10124f620`); the `vFunc_5` site was removed.

## 1. `vFunc_5` in the CPeaceConference vtable

RTTI: the type name string is `6CPeaceConference` at `0x102cd6381`
(`_typeinfo_for_CPeaceConference` = `0x10329ed98`, vtable address point
`0x10329ed40`, symbol `_vtable_for_CPeaceConference{for `CReferenceObject'}`).

| slot | function | role (evidence) |
| --- | --- | --- |
| 0 | `0x101266cf0` | complete-object destructor (tail-calls `sub_101267190`) |
| 1 | `0x101266d00` | deleting destructor (destructor + `operator delete`) |
| 2 | `0x1029b9330` | small wrapper: `sub_1029b2bc0`; call `(*this+0x18)`; `sub_1029b2c80` |
| 3 | `0x101247810` | **serializer**: writes member ids `0x292e 0x292f 0x3af6 0x32db 0x4b89 0x3127 0x296b 0xdd 0x2efd 0x2efe 0x3120 0x3108 ...` |
| 4 | `0x1029b9370` | generic stream reader loop (reads from `[arg2+0x28]`, dispatches members through the object's own vtable) |
| 5 | `0x101248200` | **member dispatcher**: switches on the id in `arg3`, rebuilds fields from the reader in `arg2`; the read counterpart of slot 3 |
| 6 | `0x1029b9ae0` | default no-op (returns 0) |
| 7 | `0x1029b9af0` | default no-op |
| 8 | `0x10124ae00` | update/fixup: stamps a timestamp, walks a map, recomputes, calls `sub_10124af00`/`b2e0`/`b720`/`bb00` |
| 9 | `0x1029b9b10` | default no-op |
| 10 | `0x102582330` | allocates a persistent object id (`CPersistent` id source) |

`vFunc_5` is 19,028 code bytes with a 32-entry jump table at `0x10124ac54`; the
handled ids are exactly the ones slot 3 writes.  There is no direct call to an
area/theatre rebuild in it, and its only callbacks go through
`boost::function` / command-object virtuals.

Why the old hook never fired: the only reference to `0x101248200` in the image
is the vtable slot.  A live Apply never calls it, so `rounds` stayed 0.

## 2. The real conference path

The constructor/entry point for a conference object is
`sub_101279330` (`operator new(0x2b8)`, `sub_101247800` = constructor, then
`(*result)->vFunc_10(result)` and `sub_10124d5b0(result)`).  It has five
callers (`sub_10013fbf0`, `sub_100e93230`, `sub_100fe1480`, `sub_100fe21f0`,
`sub_101120ec0`).

```
sub_101279330   create CPeaceConference (0x2b8 bytes), ctor sub_101247800
  sub_10124d5b0  compute winners/losers (sub_10124d990), assert strings from
                 peaceconference.cpp:0x293/0x294/0x29a/0x29d
    sub_10124f620  Apply (0x10124f620): void(this, bool)
      sub_10125ef60  prepare winners/losers/states; ends with:
         sub_100a674b0()      <-- theatre bundle BEGIN  (callsite 0x10125f922)
         sub_100a67f20(0)     <-- flushes only if the relation counter is 0
      ... participant apply virtuals (CConferenceSubject/ForceGovernment/
          Liberated/Winner/Loser Participant) ...
      sub_10125fa00
      sub_10125fb20  transfer states + war relations; ends with:
         sub_100a67540()      <-- theatre bundle END    (callsite 0x1012605af)
            on zero: sub_100a65a50(&0x103431a10)
                     sub_100a65a50(&0x103431a78)
                     bzero pending arrays, sub_100a677a0(...)
      sub_101fdc4c0(...)
```

`sub_10124f620` is also called from `sub_10124f300` (the variant that runs when
the conference state is dirty), `sub_101253090` and `sub_101278cd0`.

### Evidence that this is the treaty application

* `sub_10124f620` applies one participant object per entry of the winner,
  loser, subject, force-government and liberated lists.
* `sub_10125ef60` builds winner/loser state lists from `this+0x50`/`+0x5c`
  and `+0x68`/`+0x74`, and carries the assert
  `"A winner and loser within a peace conference do not have a war relation."`
  (`peaceconference.cpp`, line `0xdaa`).
* `sub_10125fb20` walks the same state lists and calls `sub_10117a360` for
  every state pair in both directions, plus a pairwise loop over state indices.
  That nested loop is O(states^2) war-relation work - the plausible source of a
  late-game stall - and it contains no theatre rebuild call.
* `sub_10117a360` (`0x10117a360`) touches country/state entries and war
  relations; its callees are `sub_101164340`, `sub_1006c61f0`,
  `sub_10115ff80`, `sub_1011777b0` - no `0x100a*` rebuild.

## 3. The rebuild bundle

The strings `theatremanager.endbundle` and
`FATAL ERROR: Theatre rebuild scope is locked!` lead to the pair:

* **begin** `0x100a674b0`: `data_103431a70 += 1`, `data_103431ad8 += 1`,
  `data_103431ae0 = 1` (the dirty flag).  Debug asserts the counters were
  `>= 0` and then `> 0` (`theatre.cpp:0x15f7`).  14 callers.
* **end** `0x100a67540`: decrements both counters; if either is `<= 0` it runs
  `sub_1029e60f0(&log, 0, "theatremanager.endbundle", 1)`, then
  `sub_100a65a50(&0x103431a10)` and `sub_100a65a50(&0x103431a78)`, resets the
  counters and pending arrays, and calls `sub_100a677a0(&data_103431ae0)`.
  14 callers.

`0x100a65a50` walks a pending array (`+0x0`/`+0xc`); for each entry it calls
`0x10115f260`, and for each child at `[entry+0x144]` it calls
`0x100a56ba0(child, 0)`; when the structure is dirty (`+0x64`) it also calls
`0x100a621d0`, `0x100a62620` and `0x100a62ee0`.

The 14 begin/end caller pairs (BN caller lists) are:

| begin caller | end caller |
| --- | --- |
| `sub_1000f7b60` | `sub_1000f7b60` |
| `sub_1001412e0` | `sub_1001412e0` |
| `sub_1001fee70` | `sub_1001fee70` |
| `sub_1006bba80` | `sub_1006bba80` |
| `sub_1006c0ed0` | `sub_1006c0ed0` |
| `sub_100742c70` (x2) | `sub_100742c70` (x2) |
| `sub_100ed4c10` | `sub_100ed4c10` |
| `sub_101005c50` | `sub_101005c50` |
| `sub_101139e00` | `sub_101139e00` |
| `sub_10113c490` | `sub_10113c490` |
| `sub_101164340` | `sub_101164340` |
| **`sub_10125ef60`** | **`sub_10125fb20`** |
| `sub_101fd92b0` | `sub_101fd92b0` |

Only the peace pair is split across two functions, because the conference keeps
the bundle open while it prepares and applies the treaty.

## 4. What the batching can and cannot buy

Within one Apply the game already defers every nested begin/end pair: while its
bundle is open, an inner end can never reach the zero transition, so the
rebuild runs once, at the end of `sub_10125fb20`.  `sub_100a67f20` itself checks
`data_103431ad8 <= 0` before flushing, so the begin-then-flush sequence at the
end of `sub_10125ef60` does not rebuild either.

The shim's hold is issued *before* the game's begin, so it only adds coverage of
the preparation phase (state lists, war relations, participants) that runs
before `sub_10125ef60` reaches `sub_100a674b0`.  If nothing in that phase
requests a rebuild, the hold is neutral: the same one rebuild happens, just
inside the shim's end instead of the game's end.  If Apply runs several times
per conference, each call still gets one rebuild; coalescing across calls would
need an outer scope, and the game gives no safe one.

This is why the counters matter: they distinguish "neutral" from "suppressed
some rebuilds in the preparation phase" instead of assuming either.

## 5. Hook design

| site | address | prologue (verified bytes) | copy_len | thunk |
| --- | --- | --- | --- | --- |
| `PEACE_APPLY` | `0x10124f620` | `55 48 89 e5 41 57` | 6 | batch scope |
| `THEATRE_BEGIN` | `0x100a674b0` | `55 48 89 e5 48 83 ec 10` | 8 | depth |
| `THEATRE_END` | `0x100a67540` | `55 48 89 e5 53` | 5 | depth / defer |

Whole-instruction check (asserted by `test_peace`):

* `PEACE_APPLY`: `push rbp` (1) + `mov rbp,rsp` (3) + `push r15` (2) = 6.
* `THEATRE_BEGIN`: `push rbp` (1) + `mov rbp,rsp` (3) + `sub rsp,0x10` (4) = 8.
* `THEATRE_END`: `push rbp` (1) + `mov rbp,rsp` (3) + `push rbx` (1) = 5.

The 32-byte `PEACE_APPLY` window is
`55 48 89 e5 41 57 41 56 41 55 41 54 53 48 83 ec 28 80 bf cd 00 00 00 00 0f 85
a2 03 00 00 49 89`; it extends past the relocated prologue so the signature is
unique in `__TEXT` even without the address hint.

Mechanism (thread-local scope, main thread only; `src/peace.c` and
`src/peace_scope.h`):

```
peace_apply_thunk(self, arg):
    if peace_enter(tls):           # outermost only
        hold_begin()              # trampoline_begin(); depth++
    frame = cleanup(peace_leave)  # runs on return and on unwinding
    trampoline_apply(self, arg)

cleanup(peace_leave):
    if peace_leave(tls):          # outermost only
        hold_end()                # trampoline_end(); depth--
                                  # (depth == 0 here means we flushed)

theatre_begin_thunk():            # the game's own inner pairs keep running
    depth++; trampoline_begin()

theatre_end_thunk():
    depth--; trampoline_end()
    if in_scope and depth > 0: suppressed++
    if in_scope and depth == 0: re-begin()   # unbalanced inner pair consumed
                                            # our held reference: re-arm
```

The shim only adds a balanced begin/end pair, so the game's counters never go
negative and the debug assert never fires.  A non-main thread passes straight
through: the bundle counters are plain globals owned by the game thread.

Knobs and integration:

* `HOI4_SHIM_PATCH_PEACE=0|1` (default `0` until the replay test passes),
  `HOI4_SHIM_PEACE_STATS=1` for the counters.
* `HOI4_SHIM_PEACE_REL32=1` resolves begin/end by decoding `call rel32` from a
  caller anchor instead of the two callee scans, with the AOB resolution as
  fallback.
* Site ids `SITE_PEACE_APPLY`, `SITE_THEATRE_BEGIN`, `SITE_THEATRE_END` in
  `src/sites.h`, rows in `src/sites.c` (`SITE_LAYER_PEACE`,
  `SITE_KIND_NEAR_HOOK`, group `SITE_GROUP_PEACE`), thunks in `src/peace.c`.
  `hoi4_shim_install_site_hook()` / `hoi4_shim_remove_site_hook()` in
  `hook.c` are the generic install and rollback helpers.
* Fail-open: the resolver marks the whole PEACE group `GROUP_OFF` when any
  member is unresolved, and `peace.c` refuses to install unless all three are
  resolved.

## 6. Counters

With `HOI4_SHIM_PEACE_STATS=1` (also in the `last-run.txt` summary):

| counter | meaning | expected per Apply |
| --- | --- | --- |
| `rounds` | outermost Apply entries | 1 per Apply |
| `inner_ends` | game bundle ends seen while a scope was active | 1 (the game's end in `sub_10125fb20`) |
| `suppressed` | inner ends that did not reach depth zero | 1 |
| `flushes` | scope ends that reached depth zero (one rebuild each) | 1 |
| `rearmed` | inner ends that consumed the held reference | 0 |
| `max_batch` | deepest Apply re-entrancy seen | 1 |

A signature of `suppressed > 1` or `inner_ends > 1` means additional begin/end
pairs ran inside an Apply (the deferral covered more than the game's own pair).
`rounds > 1` for one conference means Apply runs more than once per conference,
which is the only case where batching across calls could help - and the current
hook does not do that.  `rearmed > 0` means an unbalanced inner pair and must
be treated as a failure of the deferral.

## 7. Replay test (required before enabling)

Scenario: late-game **large alliance capitulation** with the biggest possible
conference (100+ countries, 500+ states), plus one small conference as a
control.

1. Copy the save; fix the RNG seed if the peace AI is deterministic.
2. Baseline: run the conference to completion twice on the unpatched shim,
   recording per-accept wall time (main-thread stall) and writing the final
   save.
3. Patched: run `HOI4_SHIM_PATCH_PEACE=1` on the same save and choices, with
   `HOI4_SHIM_PEACE_STATS=1`.
4. Compare the post-conference saves: state owner/controller, cores/claims,
   buildings, puppets, faction membership, demilitarized zones must be
   byte-identical after the game's own save normalisation.
5. Instrumented invariants: `rearmed == 0`; real counters return to their entry
   value; every round has exactly one flush.  Record `rounds`, `inner_ends`,
   `suppressed` per conference.
6. Abort conditions: any save diff, any assert, any counter underflow, or any
   change in AI behaviour (the AI reads fronts between bids, so a stale read
   would show up as different bid choices).

If the counters show the preparation phase requested no rebuild (`inner_ends ==
1` per round), the hold is neutral and the freeze is inside the Apply work
itself - the O(states^2) loops of section 2 or the single rebuild - and the
patch should be dropped rather than enabled.

## 8. Implementation on this branch

Files: `src/peace.c` (thunks, install/rollback, counters), `src/peace_scope.h`
(header-only TLS bookkeeping, unit-tested directly), `src/peace.h` (report),
`src/sites.c` / `src/sites.h` (three site rows, `SITE_LAYER_PEACE`,
`SITE_GROUP_PEACE`), `src/hook.c` / `src/hook.h` (generic
`hoi4_shim_install_site_hook` / `hoi4_shim_remove_site_hook`),
`src/report.c` (peace section), `test/test_peace.c` +
`test/test_peace_stubs.S`.

Offline verification done in this revision:

* `test_peace` checks the TLS scope (plain, nested, inner ends with and without
  a zero transition, unwinding leave, stale leave).
* `test_peace` verifies the three embedded 1.17 windows against the binary
  when given its path, and asserts `copy_len` is a whole-instruction boundary.
* `test_peace` writes and rolls back a 5-byte jump on assembly stubs carrying
  the exact 1.17 prologues.
* `make test` is green; `make doctor` resolves all 21 sites `[hint]`.

Residual risk: a `longjmp`/`terminate` style exit that bypasses unwinding would
leave the TLS scope open (rebuilds stay suppressed until the process ends).
The game uses C++ exceptions, which the `-fexceptions` cleanup handles; this is
recorded rather than guessed around.

Still missing before enabling by default: the in-game replay in section 7.  It
must show that the deferred rebuild is pure recomputation, that no code between
flips reads derived theatre/area state, and that the post-conference save is
identical.  Until then `HOI4_SHIM_PATCH_PEACE` defaults to `0`.
