# HOI4 Shim - quick start

1. Double-click `install.sh`? No - open Terminal once and run:

       sh install.sh

   It installs everything under `~/Library/Application Support/hoi4-shim/`
   and puts `HOI4 Shim.app` in `/Applications` (or `~/Applications`).

2. Start Hearts of Iron IV from **HOI4 Shim.app** instead of the normal icon.

3. If the game is somewhere unusual, edit:

       ~/Library/Application Support/hoi4-shim/config

   and set `GAME_APP=/path/to/hoi4.app`.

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
