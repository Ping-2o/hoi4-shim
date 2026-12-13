# Profile: 1946 save, speed 5

Single-save macOS `sample` captures of Hearts of Iron IV 1.17 (x86_64 under
Rosetta 2) loaded from a 1946 save at speed 5.  **These are noisy,
single-run samples, not a controlled benchmark.**  Treat every share below as
an indication of where time goes, not as a repeatable measurement.

Labels used in this document:

* **measured** - a count or address read directly from the capture/binary.
* **classified** - a share whose stack frames were grouped into a category by
  an agent (or by hand); the samples are measured, the category is a judgement.
* **claimed** - a number supplied by the user and not independently re-derived
  here.
* **uncertain** - the number exists but the method or window makes it unsafe to
  compare.

## Baseline (main thread)

| Share | Category | Confidence |
|---:|---|---|
| 28.4% | render/UI-gfx | measured samples, **classified**; an exact-anchor recount gives **22.2%** |
| 15.8% | AI update | measured samples, **classified** |
| 4.8% | Cocoa UI | measured samples, **classified** |
| 1.5% | trigger eval | measured samples, **classified** |
| 0.6% | supply | measured samples, **classified** |

The two render numbers differ because the 28.4% bucket includes frames grouped
by proximity/heuristics while the 22.2% recount only counts stacks anchored
exactly on the render/UI symbols.  The exact-anchor number is the more
conservative one; the gap (6.2 points) is the classification uncertainty.

## Baseline (whole process)

| Share | Category | Confidence |
|---:|---|---|
| 50.3% | idle wait | measured samples, **classified** |
| 2.6% | trigger eval | measured samples, **classified** |

The main-thread trigger-eval share (1.5%) and the whole-process share (2.6%)
are not directly comparable: one is a fraction of main-thread samples, the
other a fraction of all sampled threads.

## Render-throttle run

| Measure | Value | Confidence |
|---|---:|---|
| render/UI union | 11.1% | measured samples, **classified** |
| draw-submit | 4.2% -> 4.5% | **uncertain** (overlapping windows; the delta is inside the noise) |
| main-thread sample totals | 670 vs 1366 | measured |

This is **NOT a clean A/B**:

* the capture windows interacted with user input during the run, so the
  simulation shares are not comparable between the two captures;
* the main-thread sample totals differ by roughly a factor of two (670 vs
  1366), which alone changes every percentage;
* draw-submit moved slightly *up* (4.2% -> 4.5%), which is the opposite of the
  expected direction and is best read as noise.

The only suggestive number is the render/UI union (11.1%) against the
baseline's 28.4%/22.2% render share, but because of the above it must not be
quoted as a speedup.  A clean A/B needs the same save, speed, camera and input
sequence, and equal capture length.

## Peace-conference basis

| Fact | Value | Confidence |
|---|---|---|
| render/UI + Cocoa UI | 33.2% | **claimed** by the user; consistent with the baseline rows above (28.4% + 4.8%) but not re-measured |
| `CPeaceConference::Apply` | `0x10124f620`, called from `sub_10124d5b0` | **verified** in Binary Ninja from the 1.17 image |
| `CPeaceConference::vFunc_5` | `0x101248200`, persistent-stream dispatcher | **verified** in Binary Ninja: no direct callers, only vtable dispatch; not on the live conference path |
| theatre bundle begin | `0x100a674b0` | **measured** (resolves by signature hint) |
| theatre bundle end | `0x100a67540` | **measured** (resolves by signature hint) |
| theatre rebuild | `0x100a65a50` | called by the bundle end on the zero transition (BN) |

The peace layer does not claim a CPU percentage.  Its target is the frequency
of the theatre rebuild, not a share of samples: the rebuild is refcounted and
runs on the zero transition.  The game already holds one bundle across the
whole `Apply` (begin at the end of `sub_10125ef60`, end at the end of
`sub_10125fb20`), so batching one extra hold across `Apply` only extends the
deferral over the preparation phase before the game's own begin.  Whether that
is a win, neutral, or a regression is exactly what the in-game replay test
(still pending) must decide; see [peace-conference.md](peace-conference.md).

## Reproduce

1. Load the same 1946 save at speed 5 and let the game settle.
2. Capture with `sample Hearts of Iron IV 10 -file baseline.txt` for the
   baseline, then again with `HOI4_SHIM_PATCH_RENDER=1` (and separately
   `HOI4_SHIM_PATCH_PEACE=1`) for each variant.
3. Keep the save, speed, camera, window size and input sequence identical, and
   capture for the same wall time.
4. Compare only same-size captures; if the sample totals differ by more than a
   few percent, discard the run.

Use `HOI4_SHIM_RENDER_STATS=1` / `HOI4_SHIM_PEACE_STATS=1` to get the shim's
own counters alongside the sample.
