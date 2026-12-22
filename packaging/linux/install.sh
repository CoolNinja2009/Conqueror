#!/bin/sh
# install.sh [remove]: adds Conqueror to the menu of your user account, or removes it. The program stays in this folder.
# It needs no administrator rights. Conqueror also runs without it: start ./Conqueror.
set -e
here=$(cd "$(dirname "$0")" && pwd)
data=${XDG_DATA_HOME:-$HOME/.local/share}; bin=$HOME/.local/bin
if [ "$1" = remove ]; then
    rm -f "$data/applications/conqueror.desktop" "$data/icons/hicolor/256x256/apps/conqueror.png" "$data/icons/hicolor/scalable/apps/conqueror.svg"
    [ "$(readlink "$bin/conqueror")" = "$here/Conqueror" ] && rm -f "$bin/conqueror"
    echo "Conqueror is not in the menu now. You can delete this folder."
else
    mkdir -p "$data/applications" "$data/icons/hicolor/256x256/apps" "$data/icons/hicolor/scalable/apps" "$bin"
    # "Exec" needs quotes, and \ ` $ and " in the path need a backslash
    p=$(printf '%s' "$here/Conqueror" | sed 's/[\\"`$]/\\\\&/g; s/%/%%/g')
    awk -v p="$p" '/^Exec=/ { print "Exec=\"" p "\" %f"; next } { print }' "$here/share/conqueror.desktop" > "$data/applications/conqueror.desktop"
    cp "$here/share/graphite.png" "$data/icons/hicolor/256x256/apps/conqueror.png"
    cp "$here/share/graphite.svg" "$data/icons/hicolor/scalable/apps/conqueror.svg"
    ln -sf "$here/Conqueror" "$bin/conqueror"
    echo "Conqueror is in the menu now. To remove it: $here/install.sh remove"
fi
command -v update-desktop-database > /dev/null && update-desktop-database "$data/applications" 2> /dev/null || true
