# HOI4 Shim - quick start

1. Double-click `install.sh`? No - open Terminal once and run:

       sh install.sh

   It installs everything under `~/Library/Application Support/hoi4-shim/`
   and puts `HOI4 Shim.app` in `/Applications` (or `~/Applications`).

2. Start Hearts of Iron IV from **HOI4 Shim.app** instead of the normal icon.

3. If the game is somewhere unusual, edit:

       ~/Library/Application Support/hoi4-shim/config

   and set `GAME_APP=/path/to/hoi4.app`.

## Configuration

The same file takes one `KEY=VALUE` per line (`#` comments and blank lines are
ignored).  Only `GAME_APP` and known `HOI4_SHIM_*` keys are exported.  The
shipped template lists every knob commented out with its default; uncomment a
line to override it for launches from **HOI4 Shim.app**:

    HOI4_SHIM_PATCH_RENDER=1   # render throttle (default 0, no clean A/B yet)
    HOI4_SHIM_PATCH_PEACE=1    # peace-conference batching (default 0)
    HOI4_SHIM_PATCH_WORKER=1   # worker ref-transfer patches (default 1)
    HOI4_SHIM_PATCH_XCHG=1     # xchg -> mov patches (default 1)
    HOI4_SHIM_ZLIB=1           # zlib-ng redirect (default 1)
    HOI4_SHIM_MIMALLOC=1       # mimalloc zone (default 1)
    HOI4_SHIM_STAT=1           # stat cache (default 1)
    HOI4_SHIM_CPUS=4           # worker threads (default: P-core count)

`HOI4_SHIM_REPORT=0` stops the end-of-run summary from being written, and
`HOI4_SHIM_LOG_LEVEL=debug` makes the log verbose.  See README.md for the full
list and docs/PROFILE_1946.md for the current profile results.

## Starting from Steam

Steam launches the game directly, so the launcher app is bypassed.  Either:

- add the launcher as a non-Steam shortcut, or
- in Steam: Hearts of Iron IV -> Properties -> Launch Options, set:

      DYLD_INSERT_LIBRARIES="$HOME/Library/Application Support/hoi4-shim/shim.dylib" %command%

  (remove it again to start the game without the shim).

## Checking an install

    ~/Library/Application\ Support/hoi4-shim/hoi4-shim-doctor \
        --game /Applications/hoi4.app

The doctor never starts the game.  Exit code 0 means every site signature
matched the binary on disk.

## Removing

    sh uninstall.sh

`sites.ini` is backed up to `~/Library/Application Support/hoi4-shim-backup/`.

Logs: `~/Library/Logs/hoi4-shim.log`
Last run summary: `~/Library/Application Support/hoi4-shim/last-run.txt`
