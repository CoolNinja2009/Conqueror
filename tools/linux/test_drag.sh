#!/bin/bash
# test_drag.sh x11|wayland: drags a file out of the window of Conqueror into a GTK 3 program, twice (the second time shows that
# the button is free again after the first drag). It needs GTK 3 for Python, and xdotool with Xvfb and xfwm4, or KWin.
[ -n "$INSIDE" ] || INSIDE=1 GSETTINGS_BACKEND=memory exec dbus-run-session -- bash "$0" "$@"
dir=$(cd "$(dirname "$0")" && pwd)
case $1 in x11) . "$dir/x11_session.sh" ;; wayland) . "$dir/kwin_session.sh" ;; *) echo "x11 or wayland?"; exit 2 ;; esac
export CONQUEROR_DND_LOG=/tmp/xs-dnd.log
echo one > "$R/from here/one ä.txt"; echo two > "$R/from here/two.txt"
cat > /tmp/xs-target.py <<'PY'
import gi; gi.require_version("Gtk", "3.0"); gi.require_version("Gdk", "3.0")
from gi.repository import Gtk, Gdk
w = Gtk.Window(title="target"); w.add(Gtk.Label(label="drop")); w.resize(300, 300)
w.drag_dest_set(Gtk.DestDefaults.ALL, [Gtk.TargetEntry.new("text/uri-list", 0, 0)], Gdk.DragAction.COPY | Gdk.DragAction.MOVE)
w.connect("drag-data-received", lambda w, c, x, y, d, i, t: print("got", *d.get_uris(), flush=True))
w.show_all(); Gtk.main()
PY
python3 /tmp/xs-target.py > /tmp/xs-target.log 2>&1 & OTHERS=$!
sleep 1.5
"$B" "$R/from here" > /tmp/xs-cq.log 2>&1 & CQ=$!
sleep 3
if [ $1 = x11 ]; then
    D=$(xdotool search --onlyvisible --name "^target$" | tail -1); xdotool windowmove $D 950 550
    W=$(win conqueror); xdotool windowsize $W 900 500; xdotool windowmove $W 0 0; sleep .5
    drag() {
        focus $W; xdotool mousemove 340 $(($1 + 40)); sleep .2; xdotool mousemove 340 $1; sleep .3; xdotool mousedown 1; sleep .4
        xdotool mousemove_relative 6 3; sleep .3
        for i in 1 2 3 4 5 6 7 8; do xdotool mousemove $((340 + 90 * i)) $(($1 + (700 - $1) * i / 8)); sleep .08; done
        sleep .5; xdotool mousemove_relative 4 4; sleep .5; xdotool mouseup 1; sleep 1.5
    }
else
    drag() {     # the target is at the left of the window of Conqueror
        inp "move 620 $(($1 + 60)); sleep 200; move 620 $1; sleep 300; down 0; sleep 400; move 628 $(($1 + 4)); sleep 300; move 450 $1; sleep 100; move 280 200; sleep 100; move 160 190; sleep 1500; move 170 195; sleep 100; move 160 190; sleep 500; up 0; sleep 1500"
    }
fi
drag 251; pic drag1; drag 289; pic drag2       # the two rows below the storage graph
got=$(grep -c "^got file:///tmp/xs-fix/from%20here/\(one%20%C3%A4\|two\)\.txt$" /tmp/xs-target.log)
[ "$got" = 2 ] || cat /tmp/xs-target.log /tmp/xs-dnd.log
finish
echo "$1: $got of 2 drops"; [ "$got" = 2 ]
