#!/bin/sh
# install.sh [remove]: adds Conqueror to the menu of your user account, or removes it. The program stays in this folder.
# It needs no administrator rights. Conqueror also runs without it: start ./Conqueror.
set -e
here=$(cd "$(dirname "$0")" && pwd)
data=${XDG_DATA_HOME:-$HOME/.local/share}; bin=$HOME/.local/bin
if [ "$1" = remove ]; then
    rm -f "$data/applications/conqueror.desktop" "$data/applications/conqueror-player.desktop" "$data/icons/hicolor/256x256/apps/conqueror.png" "$data/icons/hicolor/scalable/apps/conqueror.svg"
    bus=$data/dbus-1/services/org.freedesktop.FileManager1.service        # the setting "Open folders in Conqueror" made it
    grep -qs "made by Conqueror" "$bus" && rm -f "$bus"
    [ "$(readlink "$bin/conqueror")" = "$here/Conqueror" ] && rm -f "$bin/conqueror"
    echo "Conqueror is not in the menu now. You can delete this folder."
else
    mkdir -p "$data/applications" "$data/icons/hicolor/256x256/apps" "$data/icons/hicolor/scalable/apps" "$bin"
    # A path with special characters needs quotes in "Exec", and \ ` $ and " need a backslash. xdg-mime knows no quotes.
    word() { case $1 in *[!A-Za-z0-9/._+-]*) printf '"%s"' "$(printf '%s' "$1" | sed 's/[\\"`$]/\\\\&/g; s/%/%%/g')" ;; *) printf '%s' "$1" ;; esac; }
    for f in conqueror:Conqueror:"--open " conqueror-player:ConquerorPlayer:; do
        name=${f%%:*}; f=${f#*:}
        P=$(word "$here/${f%%:*}") O=${f#*:} awk '/^Exec=/ { print "Exec=" ENVIRON["P"] " " ENVIRON["O"] "%f"; next } { print }' "$here/share/$name.desktop" > "$data/applications/$name.desktop"
    done
    cp "$here/share/graphite.png" "$data/icons/hicolor/256x256/apps/conqueror.png"
    cp "$here/share/graphite.svg" "$data/icons/hicolor/scalable/apps/conqueror.svg"
    ln -sf "$here/Conqueror" "$bin/conqueror"
    echo "Conqueror is in the menu now. To remove it: $here/install.sh remove"
fi
command -v update-desktop-database > /dev/null && update-desktop-database "$data/applications" 2> /dev/null || true
