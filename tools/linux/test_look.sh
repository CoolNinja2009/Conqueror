#!/bin/bash
# test_look.sh: Conqueror follows the look of the desktop. A small program answers as the desktop portal does and tells changes:
# dark, light, an accent colour, high contrast and no motion. The test reads the colours from the pictures.
[ -n "$INSIDE" ] || INSIDE=1 GSETTINGS_BACKEND=memory exec dbus-run-session -- bash "$0" "$@"
. "$(cd "$(dirname "$0")" && pwd)/x11_session.sh"
cat > /tmp/xs-portal.py <<'PY'
import sys
from gi.repository import Gio, GLib
A, G = 'org.freedesktop.appearance', 'org.gnome.desktop.interface'
state = {(A, 'color-scheme'): GLib.Variant('u', 1), (A, 'contrast'): GLib.Variant('u', 0), (A, 'accent-color'): GLib.Variant('(ddd)', (1, .1, .1)), (G, 'enable-animations'): GLib.Variant('b', True)}
steps = [(A, 'color-scheme', GLib.Variant('u', 2)), (A, 'accent-color', GLib.Variant('(ddd)', (.1, .8, .2))), (A, 'contrast', GLib.Variant('u', 1)), (A, 'contrast', GLib.Variant('u', 0)), (G, 'enable-animations', GLib.Variant('b', False))]
xml = Gio.DBusNodeInfo.new_for_xml('<node><interface name="org.freedesktop.portal.Settings"><method name="ReadAll"><arg type="as" direction="in"/><arg type="a{sa{sv}}" direction="out"/></method><signal name="SettingChanged"><arg type="s"/><arg type="s"/><arg type="v"/></signal></interface></node>')
def call(con, who, path, face, method, args, inv):
    out = {}
    for (s, k), v in state.items(): out.setdefault(s, {})[k] = v
    print('ReadAll', *args.unpack()[0], flush=True)
    inv.return_value(GLib.Variant('(a{sa{sv}})', (out,)))
def on_bus(con, name): con.register_object('/org/freedesktop/portal/desktop', xml.interfaces[0], call, None, None); globals().update(con=con)
def line(ch, cond):
    if not sys.stdin.readline(): loop.quit(); return False
    s, k, v = steps.pop(0); state[s, k] = v
    con.emit_signal(None, '/org/freedesktop/portal/desktop', 'org.freedesktop.portal.Settings', 'SettingChanged', GLib.Variant('(ssv)', (s, k, v)))
    return True
Gio.bus_own_name(Gio.BusType.SESSION, 'org.freedesktop.portal.Desktop', 0, on_bus, None, None)
GLib.io_add_watch(0, GLib.IO_IN | GLib.IO_HUP, line)
loop = GLib.MainLoop(); loop.run()
PY
mkfifo /tmp/xs-fifo; python3 /tmp/xs-portal.py < /tmp/xs-fifo > /tmp/xs-portal.log 2>&1 & OTHERS=$!
exec 7> /tmp/xs-fifo; sleep 1
echo one > $R/one.txt; "$B" $R > /tmp/xs-cq.log 2>&1 & CQ=$!
sleep 3; W=$(win conqueror); xdotool windowsize $W 1000 600; sleep 1; pic look0-dark
for n in 1-light 2-green 3-contrast 4-back; do echo next >&7; sleep 1.5; pic look$n; done
echo next >&7; sleep .5; T=$(dirname "$B")/test_linux; echo "     $("$T" look)"; "$T" look > /tmp/xs-look.txt; exec 7>&-; finish
python3 - <<'PY'
from PIL import Image
bad = 0
def px(n, x, y): return Image.open('/tmp/xs-pic/look%s.png' % n).convert('RGB').getpixel((x, y))
def check(what, ok, seen):
    global bad
    print('ok  ' if ok else 'FAIL', what, seen); bad |= not ok
p = {n: px(n, 600, 450) for n in ('0-dark', '1-light', '2-green', '3-contrast', '4-back')}
check('dark at the start', sum(p['0-dark']) < 240, p['0-dark'])
check('light after the change', sum(p['1-light']) > 540, p['1-light'])
def green(n): return sum(1 for q in Image.open('/tmp/xs-pic/look%s.png' % n).convert('RGB').get_flattened_data() if q[1] > q[0] + 60 and q[1] > q[2] + 60)
a, b = green('1-light'), green('2-green')
check('a green accent', b > a + 40, (a, b))
check('high contrast is white', p['3-contrast'] == (255, 255, 255), p['3-contrast'])
check('back from high contrast', p['4-back'] == p['2-green'], p['4-back'])
t = open('/tmp/xs-look.txt').read().strip()
check('no motion', t == 'dark=0 accent=1,26,204,51 contrast=0 animations=0', t)
raise SystemExit(bad)
PY
