#!/bin/sh
# Install hoi4-shim for the current user.  No sudo, nothing outside $HOME
# except the launcher (which prefers /Applications when it is writable).
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
DEST="$HOME/Library/Application Support/hoi4-shim"
APPS="$HOME/Applications"
if [ -w /Applications ]; then
    APPS="/Applications"
fi

mkdir -p "$DEST" "$APPS"

cp "$HERE/shim.dylib" "$DEST/shim.dylib"
cp "$HERE/hoi4-shim-doctor" "$DEST/hoi4-shim-doctor"
chmod +x "$DEST/hoi4-shim-doctor"

if [ ! -f "$DEST/sites.ini" ]; then
    cp "$HERE/sites.ini" "$DEST/sites.ini"
fi

# Print the runnable game executable inside an app bundle, or nothing.  The
# Steam/direct install nests the real bundle under Contents/Game/.
game_bin() {
    app=$1
    for candidate in \
        "$app/Contents/MacOS/hoi4" \
        "$app/Contents/Game/hoi4.app/Contents/MacOS/hoi4" \
        "$app/Contents/Game/MacOS/hoi4"
    do
        if [ -f "$candidate" ] && [ -x "$candidate" ]; then
            printf '%s\n' "$candidate"
            return 0
        fi
    done
    return 1
}

# Find the game once so the launcher works out of the box.  Prefer a bundle
# that actually contains a runnable binary, not just a directory named hoi4.app.
GAME_APP=""
for candidate in \
    "/Applications/hoi4.app" \
    "$HOME/Applications/hoi4.app" \
    "$HOME/Documents/hoi4.app" \
    "$HOME/Library/Application Support/Steam/steamapps/common/Hearts of Iron IV/hoi4.app"
do
    if [ -d "$candidate" ] && [ -n "$(game_bin "$candidate" || true)" ]; then
        GAME_APP="$candidate"
        break
    fi
done

if [ ! -f "$DEST/config" ]; then
    if [ -f "$HERE/config" ]; then
        # Ship the commented template with the detected game path.
        while IFS= read -r line || [ -n "$line" ]; do
            case "$line" in
                GAME_APP=*)
                    printf 'GAME_APP=%s\n' "${GAME_APP:-/Applications/hoi4.app}"
                    ;;
                *)
                    printf '%s\n' "$line"
                    ;;
            esac
        done < "$HERE/config" > "$DEST/config"
    else
        {
            echo "# hoi4-shim launcher configuration"
            echo "# Path to Hearts of Iron IV.app (Steam or direct install)."
            echo "GAME_APP=${GAME_APP:-/Applications/hoi4.app}"
        } > "$DEST/config"
    fi
fi

rm -rf "$APPS/HOI4 Shim.app"
cp -R "$HERE/HOI4 Shim.app" "$APPS/HOI4 Shim.app"

# Settings window (Russian UI) for the same config file.
if [ -d "$HERE/HOI4 Shim Settings.app" ]; then
    rm -rf "$APPS/HOI4 Shim Settings.app"
    cp -R "$HERE/HOI4 Shim Settings.app" "$APPS/HOI4 Shim Settings.app"
fi

echo "Installed hoi4-shim:"
echo "  shim:     $DEST/shim.dylib"
echo "  config:   $DEST/config"
echo "  sites:    $DEST/sites.ini"
echo "  launcher: $APPS/HOI4 Shim.app"
echo "  settings: $APPS/HOI4 Shim Settings.app"
echo "  doctor:   $DEST/hoi4-shim-doctor"
echo
echo "Start the game from the HOI4 Shim app (or see QUICKSTART.md for Steam)."
if [ -z "$GAME_APP" ]; then
    echo
    echo "Hearts of Iron IV.app was not found; edit GAME_APP in $DEST/config."
fi
