# kwin_shot.py FILE: a picture of the workspace of a virtual KWin (KWIN_SCREENSHOT_NO_PERMISSION_CHECKS=1)
import os, sys
from gi.repository import Gio, GLib
from PIL import Image
r, w = os.pipe()
bus = Gio.bus_get_sync(Gio.BusType.SESSION)
fds = Gio.UnixFDList.new_from_array([w])
out, _ = bus.call_with_unix_fd_list_sync('org.kde.KWin.ScreenShot2', '/org/kde/KWin/ScreenShot2', 'org.kde.KWin.ScreenShot2', 'CaptureWorkspace',
    GLib.Variant('(a{sv}h)', ({"native-resolution": GLib.Variant("b", True)}, 0)), None, 0, 10000, fds)
i = out.unpack()[0]
need = i['stride'] * i['height']
data = b''
while len(data) < need:
    b = os.read(r, need - len(data))
    if not b: break
    data += b
Image.frombytes('RGB', (i['width'], i['height']), data, 'raw', 'RGBX', i['stride']).save(sys.argv[1])
