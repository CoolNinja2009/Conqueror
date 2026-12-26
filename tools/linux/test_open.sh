#!/bin/bash
# test_open.sh: the default file manager setting with real programs, on an X11 session and a D-Bus of its own. Conqueror turns the
# setting on and off (":fm on"), and gdbus and gio ask for folders and items as other programs do. All settings are in /tmp.
export XDG_DATA_HOME=/tmp/cq-open-data
[ -n "$INSIDE" ] || { rm -rf /tmp/cq-open-data; mkdir -p /tmp/cq-open-data; INSIDE=1 GSETTINGS_BACKEND=memory exec dbus-run-session -- bash "$0" "$@"; }
. "$(cd "$(dirname "$0")" && pwd)/x11_session.sh"
unset CONQUEROR_PORTABLE                       # portable mode refuses the setting
# as a desktop does at sign-in: a program that D-Bus starts needs the display
dbus-update-activation-environment DISPLAY GDK_BACKEND LIBGL_ALWAYS_SOFTWARE LC_ALL ${!SDL_@} ${!XDG_@} ${!CONQUEROR_@}
bad=0
is() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: \"$2\", expected \"$3\""; bad=1; fi; }
count() { xdotool search --onlyvisible --class conqueror 2>/dev/null | wc -l; }
titles() { for w in $(xdotool search --onlyvisible --class conqueror 2>/dev/null); do xdotool getwindowname $w; done | sort | tr '\n' '|'; }
expect() { for i in $(seq 80); do [ "$(count)" = "$1" ] && break; sleep .1; done; count; }
command_line() { focus $W; key ctrl+l; xdotool type --delay 20 "$1"; sleep .4; key Return; sleep 1; }
ask() { gdbus call --session -d org.freedesktop.FileManager1 -o /org/freedesktop/FileManager1 -m org.freedesktop.FileManager1.$1 "['$2']" "" 2>&1; }
L=$XDG_CONFIG_HOME/mimeapps.list S=$XDG_DATA_HOME/dbus-1/services/org.freedesktop.FileManager1.service
printf '[Default Applications]\ninode/directory=thunar.desktop;\ntext/plain=xed.desktop;\n' > $L; cp $L /tmp/xs-list
echo one > "$R/from here/one ä #1.txt"; echo two > "$R/from here/two.txt"
"$B" "$R" > /tmp/xs-cq.log 2>&1 & CQ=$!
sleep 3; W=$(win conqueror)
command_line ":fm on"; pic open-on
is "the setting is on" "$(grep ^inode $L)" "inode/directory=conqueror.desktop;thunar.desktop;"
is "the service file" "$(grep -c "^Exec=/.*/ConquerorOpen --service$" $S)" 1
is "xdg-mime knows it" "$(xdg-mime query default inode/directory)" conqueror.desktop
is "the service runs" "$(gdbus call --session -d org.freedesktop.DBus -o /org/freedesktop/DBus -m org.freedesktop.DBus.NameHasOwner org.freedesktop.FileManager1)" "(true,)"
pkill -g 0 -f 'ConquerorOpen --' ; sleep .5    # D-Bus must start it itself
is "ShowItems" "$(ask ShowItems "file://$R/from%20here/one%20%C3%A4%20%231.txt")" "()"
is "a window for it" "$(expect 2)" 2
sleep 2; pic open-item
is "ShowFolders" "$(ask ShowFolders "file://$R/to")" "()"
is "a window for the folder" "$(expect 3)" 3
is "the second item" "$(ask ShowItems "file://$R/from%20here/two.txt")" "()"
sleep 2; is "the same window took it" "$(expect 3)" 3; pic open-second
is "a folder that is not there" "$(ask ShowFolders "file:///none/here" | grep -c FileNotFound)" 1
gio open "$R/to" >/tmp/xs-gio.log 2>&1
is "gio open" "$(expect 4)" 4
xdg-open "$R/from here" >>/tmp/xs-gio.log 2>&1 &
is "xdg-open" "$(expect 5)" 5
echo "     windows: $(titles)"
command_line ":fm off"; pic open-off
is "the setting is off" "$(cmp $L /tmp/xs-list && echo same)" same
is "no service file" "$(ls $S 2>/dev/null)" ""
is "no menu file" "$(ls $XDG_DATA_HOME/applications/conqueror.desktop 2>/dev/null)" ""
is "the service stopped" "$(gdbus call --session -d org.freedesktop.DBus -o /org/freedesktop/DBus -m org.freedesktop.DBus.NameHasOwner org.freedesktop.FileManager1)" "(false,)"
OTHERS=$(pgrep -f "^$B --(fm|open) /tmp/xs-fix"); finish
exit $bad
