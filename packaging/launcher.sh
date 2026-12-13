#!/bin/sh
# HOI4 Shim launcher.
#
# Starts Hearts of Iron IV with the shim injected.  It never modifies the game:
# the shim is loaded for this process only through DYLD_INSERT_LIBRARIES.
#
# Configuration (optional): ~/Library/Application Support/hoi4-shim/config
#   GAME_APP=/path/to/hoi4.app
#   HOI4_SHIM_PATCH_RENDER=0
#   HOI4_SHIM_CPUS=4
# One KEY=VALUE per line; '#' starts a comment.  Only GAME_APP and known
# HOI4_SHIM_* keys are exported to the game.
#
# All arguments are passed through to the game binary.

set -u

CONFIG_DIR="$HOME/Library/Application Support/hoi4-shim"
CONFIG="$CONFIG_DIR/config"
SHIM="$CONFIG_DIR/shim.dylib"

dialog() {
    # Escape double quotes for AppleScript.
    msg=$(printf '%s' "$1" | sed 's/"/\\"/g')
    /usr/bin/osascript -e "display dialog \"$msg\" with title \"HOI4 Shim\" buttons {\"OK\"} default button \"OK\" with icon stop" >/dev/null 2>&1 || true
}

# --- read the config (last assignment wins) --------------------------------
# Generic KEY=VALUE parser.  GAME_APP selects the bundle; only the known
# HOI4_SHIM_* knobs below are exported, so a typo or an unrelated variable in
# the file can never leak into the game's environment.
GAME_APP=""
if [ -f "$CONFIG" ]; then
    while IFS= read -r line || [ -n "$line" ]; do
        line=$(printf '%s' "$line" | tr -d '\r')
        entry=$(printf '%s' "$line" | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
        case "$entry" in
            ''|'#'*) continue ;;
            *=*) ;;
            *) continue ;;
        esac
        key=${entry%%=*}
        val=${entry#*=}
        key=$(printf '%s' "$key" | tr -d '[:space:]')
        val=$(printf '%s' "$val" | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
        case "$val" in
            \"*\") val=${val#\"}; val=${val%\"} ;;
            \'*\') val=${val#\'}; val=${val%\'} ;;
        esac
        if [ "$key" = "GAME_APP" ]; then
            GAME_APP=$val
            continue
        fi
        case "$key" in
            HOI4_SHIM_STAT|HOI4_SHIM_CPUS|HOI4_SHIM_STATS|HOI4_SHIM_ZLIB| \
            HOI4_SHIM_QOS|HOI4_SHIM_P_CORES| \
            HOI4_SHIM_ZLIB_STATS|HOI4_SHIM_MIMALLOC| \
            HOI4_SHIM_MIMALLOC_STATS|HOI4_SHIM_PATCH_XCHG| \
            HOI4_SHIM_PATCH_WORKER|HOI4_SHIM_PATCH_PEACE| \
            HOI4_SHIM_PATCH_RENDER|HOI4_SHIM_PATCH_STATS| \
            HOI4_SHIM_PEACE_STATS|HOI4_SHIM_RENDER_EVERY| \
            HOI4_SHIM_RENDER_QUIET_FPS|HOI4_SHIM_RENDER_TICK_MS| \
            HOI4_SHIM_RENDER_INPUT_MS|HOI4_SHIM_RENDER_QUIET| \
            HOI4_SHIM_RENDER_QUIET_MS|HOI4_SHIM_RENDER_ROLLBACK| \
            HOI4_SHIM_RENDER_STATS|HOI4_SHIM_LOG|HOI4_SHIM_LOG_LEVEL| \
            HOI4_SHIM_REPORT|HOI4_SHIM_SITES_INI|HOI4_SHIM_SITES_STATS)
                export "$key=$val"
                ;;
        esac
    done < "$CONFIG"
fi

# --- fall back to the usual install locations ------------------------------
# GAME_APP may name the .app bundle or the hoi4 executable itself.
if [ -z "$GAME_APP" ] || { [ ! -d "$GAME_APP" ] && [ ! -f "$GAME_APP" ]; }; then
    for candidate in \
        "/Applications/hoi4.app" \
        "$HOME/Applications/hoi4.app" \
        "$HOME/Documents/hoi4.app" \
        "$HOME/Library/Application Support/Steam/steamapps/common/Hearts of Iron IV/hoi4.app" \
        "/Applications/Hearts of Iron IV.app"
    do
        if [ -d "$candidate" ]; then
            GAME_APP="$candidate"
            break
        fi
    done
fi

if [ -z "$GAME_APP" ] || { [ ! -d "$GAME_APP" ] && [ ! -f "$GAME_APP" ]; }; then
    dialog "Hearts of Iron IV.app was not found.

Set GAME_APP=/path/to/hoi4.app in:
$CONFIG"
    exit 1
fi

# The real Steam/direct install nests the runnable bundle under Contents/Game/,
# so never assume just Contents/MacOS.  Print the first runnable executable.
find_game_bin() {
    app=$1
    if [ -f "$app" ] && [ -x "$app" ]; then
        printf '%s\n' "$app"
        return 0
    fi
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
    # Bounded fallback for another nesting level; spaces in the path are fine.
    found=$(find "$app" -maxdepth 5 -type f -name hoi4 -perm -111 2>/dev/null | head -n 1)
    if [ -n "$found" ]; then
        printf '%s\n' "$found"
        return 0
    fi
    return 1
}

GAME_BIN=$(find_game_bin "$GAME_APP" || true)
if [ -z "$GAME_BIN" ]; then
    dialog "Found $GAME_APP but not its hoi4 executable.

Check GAME_APP in:
$CONFIG"
    exit 1
fi

if [ ! -f "$SHIM" ]; then
    dialog "The shim is missing:
$SHIM

Run install.sh again."
    exit 1
fi

export DYLD_INSERT_LIBRARIES="$SHIM"
exec "$GAME_BIN" "$@"
