# hoi4-shim

An x86_64 (Rosetta 2) compatibility shim for **Hearts of Iron IV** on Apple
Silicon macOS.  It is a dylib injected with `DYLD_INSERT_LIBRARIES`; it never
modifies the game on disk.

The shim is deliberately fail-open: every hook is resolved from a byte
signature, verified before it is installed, and skipped (leaving the native
code untouched) when the running game build does not match.

## Layers

| Layer | What it does | Why |
|---|---|---|
| stat cache | Caches successful `stat`/`lstat`/`access` probes under the game directory | HOI4 probes thousands of asset paths at startup; under Rosetta each syscall is expensive |
| CPU clamp | Clamps `hw.logicalcpu`, `hw.ncpu`, `sysctl` MIB and `sysconf` to the number of P-cores | TBB sizes its pool from the logical CPU count, which oversubscribes on hybrid Apple CPUs |
| zlib-ng | Redirects the game's statically linked zlib 1.2.8 entry points to zlib-ng (`ZLIB_COMPAT`) with 5-byte jumps | zlib-ng is faster on x86_64; stream ownership is tracked so native streams keep working |
| mimalloc | Installs the mimalloc malloc zone and wraps its entry points | Faster allocation, and foreign pointers are forwarded to their owning zone |
| xchg patch | Rewrites two `xchg` state-release stores to plain `mov` stores | On x86_64 TSO a `mov` store is already a release store; `xchg` is a locked operation |
| worker patch | Removes the mutex-protected `lock inc/dec` reference transfer in `CTaskThread::Run` | The consumer can take the queue slot's reference directly; two locked ops per task become none |
| peace batching | Holds one refcounted theatre rebuild across `CPeaceConference::vFunc_5`, releasing it on every exit | The rebuild fires per treaty/state flip; batching makes it once per peace round |
| render throttle | Caps the visual frame rate while the simulation is running (30 FPS), boosts on input, keeps full rate when paused; optional 15 FPS quiet mode | The render stage costs ~28% of the main thread at speed 5; skipping half its frames removes about half of that without touching input or audio |

### Feature status

| Feature | Default | Status |
|---|---|---|
| stat cache, CPU clamp, zlib-ng, mimalloc, xchg, worker | on | Enabled in production; validated by live runs |
| peace batching (`HOI4_SHIM_PATCH_PEACE`) | off | Implemented and unit-tested; the in-game replay test has not been run |
| render throttle (`HOI4_SHIM_PATCH_RENDER`) | off | Implemented and unit-tested; no clean A/B yet (see [docs/PROFILE_1946.md](docs/PROFILE_1946.md)) |

The two optional layers are off by default because neither has a clean
before/after measurement yet.  Enable one at a time with the environment
variable or the launcher config (see [Configuration](#configuration)).

## Quick start (end user)

```sh
cd dist
sh install.sh
```

This installs the shim, config, doctor and launcher under
`~/Library/Application Support/hoi4-shim/` and puts `HOI4 Shim.app` in
`/Applications` (or `~/Applications` when `/Applications` is not writable).
No `sudo` is needed.

Start the game from **HOI4 Shim.app** instead of the normal icon.  The same
install also puts **HOI4 Shim Settings.app** next to it: a small window with
checkboxes for every patch (section [Настройки](#настройки) below).

If the game lives somewhere unusual, edit the launcher config:

```
~/Library/Application Support/hoi4-shim/config
```

```
GAME_APP=/path/to/hoi4.app
```

### Настройки

`HOI4 Shim Settings.app` открывает простое окно с галочками. Оно меняет тот
же файл `~/Library/Application Support/hoi4-shim/config`, сохраняет резервную
копию `config.bak` и **не запускает игру**.

| Переключатель | Что делает | По умолчанию | Риск |
| --- | --- | --- | --- |
| Ускорение рабочих потоков | Убирает лишние блокировки между потоками игры. | Вкл | Низкий |
| Быстрые атомарные операции | Заменяет медленные атомарные операции на быстрые. | Вкл | Низкий |
| Быстрая распаковка | Быстрее распаковывает файлы игры (карты, сохранения). | Вкл | Низкий |
| Быстрый менеджер памяти | Быстрее выделяет память. | Вкл | Низкий |
| Кэш проверок файлов | Запоминает проверки файлов игры. | Вкл | Низкий |
| Пропуск лишних кадров | Пропускает лишние кадры на высокой скорости - меньше нагрузки на видеочип. | Выкл | Средний: экспериментальный |
| Ускорение мирных конференций | Ускоряет мирные конференции. | Выкл | Средний: экспериментальный |
| Ядра процессора | Сколько ядер отдать игре. | Производительные ядра | Меньше - тише и холоднее, но медленнее |

Если после изменения что-то пошло не так, верните прежний файл:

```sh
cp "$HOME/Library/Application Support/hoi4-shim/config.bak" \
   "$HOME/Library/Application Support/hoi4-shim/config"
```

### Starting from Steam

Steam launches the game directly, so the launcher app is bypassed.  Either add
the launcher as a non-Steam shortcut, or in Steam use
**Hearts of Iron IV -> Properties -> Launch Options**:

```
DYLD_INSERT_LIBRARIES="$HOME/Library/Application Support/hoi4-shim/shim.dylib" %command%
```

Remove that line to start the game without the shim.  The launcher also finds a
game installed in the default Steam library
(`~/Library/Application Support/Steam/steamapps/common/Hearts of Iron IV/hoi4.app`).

### Uninstall

```sh
sh uninstall.sh
```

It removes the launcher, shim, config and logs.  `sites.ini` is backed up to
`~/Library/Application Support/hoi4-shim-backup/` first.

## Configuration

### Launcher config

`~/Library/Application Support/hoi4-shim/config` is read by the launcher app.
It takes one `KEY=VALUE` per line; blank lines and `#` comments are ignored.
Only `GAME_APP` and known `HOI4_SHIM_*` keys are exported to the game, so an
unrelated variable in the file is harmless.  The shipped template lists every
knob commented out with its default:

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
```

### sites.ini

`~/Library/Application Support/hoi4-shim/sites.ini` (created on first run):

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
group is skipped so a native stream can never meet zlib-ng state.

### Environment variables

| Variable | Default | Meaning |
|---|---|---|
| `HOI4_SHIM_STAT=0` | `1` | Disable the stat cache |
| `HOI4_SHIM_CPUS=N` | P-core count | Override the CPU clamp |
| `HOI4_SHIM_CACHE_ANY=1` | off | Cache every path (test only) |
| `HOI4_SHIM_ZLIB=0` | `1` | Disable the zlib layer |
| `HOI4_SHIM_PATCH_XCHG=0` | `1` | Disable the xchg patches |
| `HOI4_SHIM_PATCH_WORKER=0` | `1` | Disable the worker ref-transfer patches |
| `HOI4_SHIM_PATCH_PEACE=1` | `0` | Enable peace-conference batching (needs the replay test) |
| `HOI4_SHIM_PEACE_REL32=1` | off | Resolve peace begin/end by decoding calls from a caller anchor |
| `HOI4_SHIM_PATCH_RENDER=1` | `0` | Enable the render throttle (no clean A/B yet) |
| `HOI4_SHIM_RENDER_FPS` | `30` | Render cap while the simulation runs |
| `HOI4_SHIM_RENDER_QUIET=1` | off | Drop to 15 FPS after 2 s idle when paused |
| `HOI4_SHIM_RENDER_STATS=1` | off | Render-throttle counters |
| `HOI4_SHIM_MIMALLOC=0` | `1` | Do not install the mimalloc zone |
| `HOI4_SHIM_SITES_INI=PATH` | user config | Use another sites.ini |
| `HOI4_SHIM_FORCE_RESCAN=1` | off | Ignore hints/overrides and rescan `__TEXT` |
| `HOI4_SHIM_NO_HINTS=1` | off | Never use a hint; always scan |
| `HOI4_SHIM_LOG_LEVEL=...` | `info` | `error`, `warn`, `info`, `debug`, `trace` |
| `HOI4_SHIM_LOG=PATH` | `~/Library/Logs/hoi4-shim.log` | Log file; `0` disables it |
| `HOI4_SHIM_STATS=1` | off | Print the run summary at exit |
| `HOI4_SHIM_REPORT=0` | auto | `0` never writes `last-run.txt`, `1` always |
| `HOI4_SHIM_SITES_STATS=1` | off | Log every site resolution |
| `HOI4_SHIM_ZLIB_STATS=1` | off | Per-hook zlib counters |
| `HOI4_SHIM_MIMALLOC_STATS=1` | off | mimalloc counters + heap stats |
| `HOI4_SHIM_PATCH_STATS=1` | off | Per-site patch counters |

The log file rotates at 2 MB and keeps one backup (`hoi4-shim.log.1`).

## Results

[`docs/PROFILE_1946.md`](docs/PROFILE_1946.md) has the 1946-save profile.
Short version, speed 5, main thread:

* render/UI-gfx is the largest shim-relevant cost: **28.4%** agent-classified
  (22.2% by an exact-anchor recount), then AI update 15.8%, Cocoa UI 4.8%,
  trigger eval 1.5% and supply 0.6%.
* The render-throttle run measured a render/UI union of **11.1%**, but the
  sample windows interacted with a capture and the totals differ (670 vs 1366
  main-thread samples), so it is **not a clean A/B**.
* Peace batching targets the serial 350-byte vFunc_5 dispatcher and the
  theatre begin/end bundle; it changes how often the rebuild runs, so no
  standalone percentage is claimed.

All of these numbers are noisy single-save samples, not a controlled
benchmark.

## Diagnostics

* `~/Library/Logs/hoi4-shim.log` - leveled log.
* `~/Library/Application Support/hoi4-shim/last-run.txt` - summary of the last
  game run: game UUID/version, per-site resolution, per-layer counters and
  elapsed time.  Written when at least one site resolved (i.e. inside the game)
  unless `HOI4_SHIM_REPORT` says otherwise.
* `hoi4-shim-doctor` - checks an install **without starting the game**:

```sh
"$HOME/Library/Application Support/hoi4-shim/hoi4-shim-doctor" \
    --game /Applications/hoi4.app
```

It verifies the game path and architecture, the game version fingerprint, the
shim architecture, the sites.ini syntax, and every site signature against the
`hoi4` binary on disk.  Exit code 0 means everything matched.

## Troubleshooting

**The game starts but nothing changes.**  Check `last-run.txt` and the log.  If
every site says `miss`, the game build changed - update the signatures (below).

**The launcher says the game was not found.**  Set `GAME_APP` in the launcher
config.  It must point at `hoi4.app`, not at the binary inside it.

**The game crashes immediately.**  Remove the launcher, or set
`HOI4_SHIM_ZLIB=0 HOI4_SHIM_PATCH_XCHG=0 HOI4_SHIM_MIMALLOC=0` in the
environment to isolate the layer.  The shim is fail-open, so a crash is more
likely to come from a partially matching build than from a missing signature.

**`dyld: Library not loaded` / the shim is ignored.**  The game binary must be
x86_64 and must not have a hardened runtime that forbids injection.  The
current HOI4 macOS build is x86_64 and ad-hoc signed, so injection works.  A
future signed build with library validation would refuse it.

## Updating signatures for a new game patch

1. Run the doctor against the new binary:

   ```sh
   ./hoi4-shim-doctor --game /Applications/hoi4.app
   ```

2. A site that reports `[scan]` still works: the shim scans and finds it
   automatically.  Optionally copy the printed address into `sites.ini` as
   `vmaddr` to make startup cheaper.
3. A site that reports `[miss]` needs a new signature.  Disassemble the new
   `hoi4` binary around the old address (or find the equivalent function), take
   the first bytes of the function prologue, and replace the byte array for
   that site in `src/sites.c`.  Keep the window long enough to be unique and
   short enough to survive compiler noise; wildcard bytes with a `mask` when a
   single byte varies.
4. Rebuild and re-run the doctor and `make test`.

If only addresses moved, no code change is needed - the scan resolves sites by
signature.

## Building

```sh
make            # shim, doctor and test binaries
make test       # offline hook/alloc/patch/sites/log-report tests
make doctor GAME=/Applications/hoi4.app
make dist       # end-user package in dist/
make fmt        # clang-format when available
```

Vendored dependencies live in `third_party/` (zlib-ng, mimalloc).  See
[docs/DEVELOPING.md](docs/DEVELOPING.md) for the architecture, the Rosetta
gotchas and the test layout, and
[docs/render-throttle.md](docs/render-throttle.md) for the render throttle's
anchors, safety analysis and A/B check.
