#!/bin/bash
# Starts Dark Reign with your own game folder.
# The first start looks for the folder near this one, or asks for it, and
# remembers it as the link "gamedata". Delete that link to choose again.
# You can also name the folder: ./dark-reign.sh --game "/path/to/the/folder"

here=$(dirname "$(readlink -f "$0")")
cd "$here" || exit 1

fail() {
    echo "$1" >&2
    if [ ! -t 2 ]; then
        if command -v kdialog >/dev/null; then kdialog --title "Dark Reign" --error "$1"
        elif command -v zenity >/dev/null; then zenity --error --no-markup --title "Dark Reign" --text "$1"; fi
    fi
    exit 1
}

is_game() { [ -d "$1" ] && [ -n "$(find -L "$1" -maxdepth 1 -iname dkreign.exe -print -quit)" ] &&
            [ -n "$(find -L "$1" -maxdepth 1 -iname dark -type d -print -quit)" ]; }

# The original source copy is left alone, because the map editor saves into the game folder.
find_game() {
    local exe folder first=
    while IFS= read -r -d '' exe; do
        folder=$(dirname "$exe")
        is_game "$folder" || continue
        if [ -e "$folder/dark/upscaled" ]; then printf '%s' "$folder"; return; fi
        [ -n "$first" ] || first=$folder
    done < <(find "$here/.." -maxdepth 6 -iname dkreign.exe -not -ipath '*/original/*' -print0 2>/dev/null)
    printf '%s' "$first"
}

use_game() {
    if [ -e gamedata ] && [ ! -L gamedata ]; then fail "\"gamedata\" in $here is a real folder, so it was left as it is."; fi
    ln -sfn "$(readlink -f "$1")" gamedata || fail "Could not write to $here."
    echo "Using the game in $(readlink -f gamedata)"
}

if [ "$1" = "--game" ]; then
    is_game "$2" || fail "There is no DKREIGN.EXE and dark folder in: $2"
    use_game "$2"
    shift 2
elif ! is_game gamedata; then
    game=$(find_game)
    if [ -z "$game" ]; then
        title="Choose the Dark Reign folder that has DKREIGN.EXE in it"
        if command -v kdialog >/dev/null; then game=$(kdialog --title "$title" --getexistingdirectory "$HOME")
        elif command -v zenity >/dev/null; then game=$(zenity --file-selection --directory --title "$title"); fi
        is_game "$game" || fail "No Dark Reign folder was chosen. It is the one with DKREIGN.EXE and the dark folder in it."
    fi
    use_game "$game"
fi

missing=$(ldd ./dkreign-re | awk '/not found/ {print $1}' | sort -u | tr '\n' ' ')
[ -z "$missing" ] || fail "The game needs a library that is not installed: $missing
On Debian and Ubuntu, run this in a terminal, then start the game again:
sudo apt install libsdl2-2.0-0 libsdl2-mixer-2.0-0"

# The first start fills the screen instead of opening a small window. A size
# larger than any screen means "use the desktop's own". The pointer stays the desktop's own too.
# Both can be changed under Settings in the game.
if [ ! -e conf ]; then
    mkdir -p conf
    config=$(find -L gamedata -maxdepth 1 -iname tactics.cfg -print -quit)
    if [ -n "$config" ] && cp "$config" conf/TACTICS.CFG && ! grep -qE '^\[(Display|Gameplay)\]' conf/TACTICS.CFG; then
        chmod u+w conf/TACTICS.CFG
        printf '\r\n[Display]\r\nWidth=16384\r\nHeight=16384\r\nMode=2\r\nScale=0\r\nUIScale=0\r\n\r\n[Gameplay]\r\nMouseCapture=0\r\n' >> conf/TACTICS.CFG
    fi
fi

exec ./dkreign-re "$@"
