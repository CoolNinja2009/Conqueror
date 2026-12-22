#!/bin/bash
# test_a11y.sh: a screen reader reads and uses Conqueror. The test uses the Atspi library, as Orca does, on a private bus: the
# tree, names, states and positions, the events of the focus and of the text, a press, a double click and a text in a field.
[ -n "$INSIDE" ] || INSIDE=1 GSETTINGS_BACKEND=memory exec env -u AT_SPI_BUS_ADDRESS -u NO_AT_BRIDGE dbus-run-session -- bash "$0" "$@"
. "$(cd "$(dirname "$0")" && pwd)/x11_session.sh"
rmdir "$R/from here" "$R/to"; mkdir -p "$R/folder a"; echo one > "$R/one.txt"; echo two > "$R/two ünï.txt"; echo in > "$R/folder a/inside.txt"
# Conqueror starts first: it must find the screen reader that comes later
"$B" "$R" > /tmp/xs-cq.log 2>&1 & CQ=$!
sleep 3; W=$(win conqueror); xdotool windowsize $W 1000 600; xdotool windowfocus $W; sleep 1
cat > /tmp/xs-a11y.py <<'PY'
import subprocess, sys, time, gi
gi.require_version('Atspi', '2.0')
from gi.repository import Atspi, Gio, GLib
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
def reader(on):
    for name in ('IsEnabled', 'ScreenReaderEnabled'):       # the second one is not there in each version
        try: bus.call_sync('org.a11y.Bus', '/org/a11y/bus', 'org.freedesktop.DBus.Properties', 'Set', GLib.Variant('(ssv)', ('org.a11y.Status', name, GLib.Variant('b', on))), None, 0, 5000)
        except GLib.Error: pass
bad = 0
def check(what, ok, seen=''):
    global bad
    print('ok  ' if ok else 'FAIL', what, str(seen)[:150]); bad |= not ok
Atspi.init(); reader(True)
events, ctx = [], GLib.MainContext.default()
def on(e):
    try: events.append((e.type, e.detail1, e.source.get_name(), e.any_data if isinstance(e.any_data, str) else ''))
    except GLib.Error: events.append((e.type, e.detail1, None, ''))
listener = Atspi.EventListener.new(on)
for t in ('object:state-changed', 'object:text-changed', 'object:text-caret-moved', 'object:selection-changed', 'object:property-change', 'object:announcement', 'window'): listener.register(t)
def spin(s):
    end = time.time() + s
    while time.time() < end:
        while ctx.pending(): ctx.iteration(False)
        time.sleep(.01)
def key(*k): subprocess.run(['xdotool', *k], check=True); spin(.7)
def app():
    d = Atspi.get_desktop(0)
    for i in range(d.get_child_count()):
        a = d.get_child_at_index(i)
        if a and 'onqueror' in ((a.get_name() or '')): return a
def walk(n, depth=0):
    yield n, depth
    for i in range(n.get_child_count()):
        c = n.get_child_at_index(i)
        if c: yield from walk(c, depth + 1)
def find(role, name=None, part=False):
    for n, d in walk(app()):
        try:
            if n.get_role_name() == role and (name is None or (name in (n.get_name() or '') if part else n.get_name() == name)): return n
        except GLib.Error: pass
def has(n, s): return n.get_state_set().contains(getattr(Atspi.StateType, s))
spin(2); a = app()
check('the application is on the bus', a and a.get_name() == 'Conqueror', a and a.get_name())
if not a: sys.exit(1)
w = a.get_child_at_index(0)
check('the window', w and w.get_role_name() == 'frame' and has(w, 'ACTIVE'), w and (w.get_role_name(), w.get_name()))
t0 = time.time(); every = list(walk(a)); t1 = time.time() - t0
roles = {}
for n, d in every: roles[n.get_role_name()] = roles.get(n.get_role_name(), 0) + 1
check('a tree of nodes', len(every) > 40 and 'unknown' not in roles, '%d in %.2f s: %s' % (len(every), t1, roles))
names = [n.get_name() for n, d in every if n.get_role_name() in ('push button', 'button', 'toggle button')]
check('each button has a name', names and all(names), '%d buttons' % len(names))
f = find('table row', 'folder a', True) or find('list item', 'folder a', True)
check('a folder in the list', f, f and (f.get_role_name(), f.get_name(), f.get_description(), f.get_attributes()))
u = find('table row', 'two ünï', True) or find('list item', 'two ünï', True); check('a name with other letters', u, u and u.get_name())
at = f.get_attributes(); check('its position in the list', at.get('posinset') == '1' and at.get('setsize') == '3', at)
e = f.get_extents(Atspi.CoordType.WINDOW); check('its rectangle', 0 < e.x < 1000 and 0 < e.y < 600 and e.width > 50 and e.height > 10, (e.x, e.y, e.width, e.height))
hit = w.get_accessible_at_point(e.x + 20, e.y + e.height // 2, Atspi.CoordType.WINDOW)
while hit and hit != f and hit.get_role_name() != 'table row' and hit.get_role_name() != 'list item': hit = hit.get_parent()
check('the item at a point', hit and hit.get_name() == f.get_name(), hit and hit.get_name())
del events[:]; key('key', 'Down'); key('key', 'Down')
foc = [x for x in events if x[0] == 'object:state-changed:focused' and x[1]]
check('the arrow key moves the focus', foc and any('txt' in (x[2] or '') or 'folder' in (x[2] or '') for x in foc), foc)
check('and selects', any(x[0] == 'object:state-changed:selected' and x[1] for x in events), [x for x in events if 'select' in x[0]])
sel = [n for n, d in walk(a) if n.get_role_name() in ('table row', 'list item') and has(n, 'SELECTED') and 'txt' in (n.get_name() or '')]
check('the state of the selected item', len(sel) == 1, [n.get_name() for n in sel])
f = find('table row', 'folder a', True) or find('list item', 'folder a', True)
acts = [f.get_action_name(i) for i in range(f.get_n_actions())]; check('the actions of a folder', acts == ['select', 'open'], acts)
f.do_action(1); spin(1.5)
check('"open" opens the folder', find('table row', 'inside', True) or find('list item', 'inside', True), w.get_name())
b = find('push button', 'Back', True) or find('button', 'Back', True); check('the Back button', b and b.get_n_actions() == 1, b and (b.get_name(), b.get_attributes()))
b.do_action(0); spin(1.5); check('a press on Back', find('table row', 'one', True) or find('list item', 'one', True))
key('key', 'ctrl+k'); spin(1); ent = [n for n, d in walk(a) if n.get_role_name() == 'entry' and has(n, 'FOCUSED')]
check('the field of the command palette has the focus', len(ent) == 1 and has(ent[0], 'EDITABLE'), ent and (ent[0].get_name(), ent[0].get_role_name()))
if ent:
    p = ent[0]; del events[:]; key('type', 'hall'); spin(.5)
    ins = [x for x in events if x[0].startswith('object:text-changed:insert')]
    check('typed text comes as events', ''.join(x[3] for x in ins) == 'hall', ins)
    n = Atspi.Text.get_character_count(p); check('the text of the field', Atspi.Text.get_text(p, 0, n) == 'hall' and n == 4 and Atspi.Text.get_caret_offset(p) == 4, (Atspi.Text.get_text(p, 0, n), n, Atspi.Text.get_caret_offset(p)))
    p.set_text_contents('néw folder'); spin(1); n = Atspi.Text.get_character_count(p)
    check('a screen reader writes in the field', Atspi.Text.get_text(p, 0, n) == 'néw folder', Atspi.Text.get_text(p, 0, n))
    s = Atspi.Text.get_string_at_offset(p, 5, Atspi.TextGranularity.WORD); check('the word at a place', (s.content, s.start_offset, s.end_offset) == ('folder', 4, 10), (s.content, s.start_offset, s.end_offset))
    Atspi.Text.set_caret_offset(p, 3); spin(.7); check('it moves the caret', Atspi.Text.get_caret_offset(p) == 3, Atspi.Text.get_caret_offset(p))
key('key', 'Escape'); spin(.5)
del events[:]; reader(False); spin(1.5); check('it leaves when the screen reader stops', app() is None)
reader(True); spin(2); check('and comes back', app() is not None)
sys.exit(bad)
PY
python3 /tmp/xs-a11y.py 2> /tmp/xs-a11y.log; r=$?; grep -v Warning /tmp/xs-a11y.log | tail -5; pic a11y; kill -0 $CQ 2>/dev/null || { echo "FAIL Conqueror stopped"; r=1; }
finish; exit $r
