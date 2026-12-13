#!/bin/sh
# Remove hoi4-shim for the current user.  The game itself is never touched.
# sites.ini is backed up before the config directory is removed.
set -eu

DEST="$HOME/Library/Application Support/hoi4-shim"
BACKUP="$HOME/Library/Application Support/hoi4-shim-backup"
LOG="$HOME/Library/Logs/hoi4-shim.log"

if [ -f "$DEST/sites.ini" ]; then
    mkdir -p "$BACKUP"
    STAMP=$(date +%Y%m%d-%H%M%S)
    cp "$DEST/sites.ini" "$BACKUP/sites.ini.$STAMP"
    cp "$DEST/sites.ini" "$BACKUP/sites.ini"
    echo "Kept a backup of sites.ini in $BACKUP/"
fi

rm -rf "$DEST"
rm -f "$LOG" "$LOG.1"

for app in "/Applications/HOI4 Shim.app" "$HOME/Applications/HOI4 Shim.app" \
           "/Applications/HOI4 Shim Settings.app" "$HOME/Applications/HOI4 Shim Settings.app"; do
    if [ -d "$app" ]; then
        if rm -rf "$app" 2>/dev/null; then
            echo "Removed $app"
        else
            echo "Could not remove $app (permission); remove it manually." >&2
        fi
    fi
done

echo "hoi4-shim uninstalled."
