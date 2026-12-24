"""Tests the Open and Save dialogs of a Chromium browser with the real registration, the dialog DLL and the real picker.

    python tools/test_dialogs_browser.py <folder of Conqueror.exe> [browser.exe] [--keep]

Without a browser, the script uses the first of Brave, Chrome and Edge that is installed. It needs the Python package
"websockets". The browser runs on hidden desktops with an empty profile, so the browser of the user is not used:
  1. "windows": the setting is off. The browser must show the Windows dialog.
  2. "upload" and "save": the setting is on before these two browsers start. The picker must give the file.
The script registers the DLL for this user for a few seconds and undoes it. It stops when the setting is already on.
"""
import asyncio, ctypes, json, os, pathlib, shutil, subprocess, sys, tempfile, time, urllib.request, winreg
from concurrent.futures import ThreadPoolExecutor

import websockets

import test_stale_list as h

BROWSERS = [r'%ProgramFiles%\BraveSoftware\Brave-Browser\Application\brave.exe', r'%ProgramFiles%\Google\Chrome\Application\chrome.exe',
            r'%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe']
# Edge asks about a download in a panel of its own, so the page uses showSaveFilePicker. Brave does not have it. Edge then
# writes no file, because Chromium blocks %LOCALAPPDATA% there. So for Edge the answer of the DLL to the browser decides.
PAGE = """<title>page</title><a id=save download=note.txt href="data:text/plain,hello"
 onclick="if (window.showSaveFilePicker) { document.title = 'no download'; showSaveFilePicker({ suggestedName: 'note.txt' }); return false; }">save</a>
<p><input id=upload type=file onchange="document.title = 'got ' + this.files[0].name">"""
# the full path: the file must never go to a folder of the user
KEYS = {'upload': '60:key:alt+n; 66:text:one.txt; 80:key:enter', 'save': '60:text:{files}\\note.txt; 80:key:enter', 'windows': ''}
GIVEN = 'end 1 hr 0x00000000'   # the picker ended with OK, and Show gave S_OK to the browser
EACH = ctypes.WINFUNCTYPE(ctypes.c_bool, ctypes.c_void_p, ctypes.c_void_p)
h.k32.CreateJobObjectW.restype = h.w.HANDLE
h.k32.AssignProcessToJobObject.argtypes = [h.w.HANDLE, h.w.HANDLE]
h.k32.TerminateJobObject.argtypes = [h.w.HANDLE, h.w.UINT]
h.k32.ResumeThread.argtypes = [h.w.HANDLE]
h.u32.EnumDesktopWindows.argtypes = [ctypes.c_void_p, EACH, ctypes.c_void_p]


def windows_dialog(desk):
    """True when a dialog of Windows (class #32770) is visible on the desktop."""
    found = []

    def one(wnd, _):
        name = ctypes.create_unicode_buffer(32)
        h.u32.GetClassNameW(ctypes.c_void_p(wnd), name, 32)
        if name.value == '#32770' and h.u32.IsWindowVisible(ctypes.c_void_p(wnd)):
            found.append(wnd)
        return True
    h.u32.EnumDesktopWindows(desk, EACH(one), None)
    return bool(found)


class Browser:
    def __init__(self, exe, root, name):
        self.base = os.path.join(root, name)
        # a desktop for each browser: two on one desktop take the focus from each other, and then a click opens nothing
        desk_name = f'cq-browser-{os.getpid()}-{name}'
        self.desk = h.u32.CreateDesktopW(desk_name, None, None, 0, 0x10000000, None)
        if not self.desk:
            raise ctypes.WinError(ctypes.get_last_error())
        self.files, profile = os.path.join(self.base, 'files'), os.path.join(self.base, 'profile')
        os.makedirs(self.files)
        os.makedirs(os.path.join(profile, 'Default'))
        pathlib.Path(self.files, 'one.txt').write_text('one')
        page = pathlib.Path(self.base, 'page.html')
        page.write_text(PAGE)
        pathlib.Path(profile, 'Default', 'Preferences').write_text(json.dumps(
            {'download': {'prompt_for_download': True, 'default_directory': self.files},   # never the Downloads folder of the user
             'savefile': {'default_directory': self.files}, 'selectfile': {'last_directory': self.files}}))
        self.trace, self.port = os.path.join(self.base, 'trace.txt'), os.path.join(profile, 'DevToolsActivePort')
        env = {**os.environ, 'CONQUEROR_DIALOG_TRACE': self.trace, 'CONQUEROR_STATE_DIR': os.path.join(self.base, 'state'),
               'CONQUEROR_NET_DIR': os.path.join(self.base, 'net'), 'CONQUEROR_NET_SHEET': 'none',
               'BARE_EVENTS': KEYS[name].replace('{files}', self.files),
               'BARE_CAPTURE': os.path.join(self.base, 'picker.bmp'), 'BARE_CAPTURE_FRAMES': '300'}
        block = ''.join(f'{k}={v}\0' for k, v in sorted(env.items())) + '\0'
        line = subprocess.list2cmdline([exe, f'--user-data-dir={profile}', '--remote-debugging-port=0', '--no-first-run',
                                        '--no-default-browser-check', '--disable-sync', '--disable-background-networking',
                                        '--disable-component-update', page.as_uri()])
        si = h.STARTUPINFO(cb=ctypes.sizeof(h.STARTUPINFO), desktop=desk_name)
        self.pi = h.PROCESS_INFORMATION()
        # 0x404: the environment is Unicode, and the process waits for ResumeThread
        if not h.k32.CreateProcessW(None, ctypes.create_unicode_buffer(line), None, None, False, 0x404,
                                    ctypes.create_unicode_buffer(block), None, ctypes.byref(si), ctypes.byref(self.pi)):
            raise ctypes.WinError(ctypes.get_last_error())
        self.job = h.k32.CreateJobObjectW(None, None)   # all processes of this browser, and the picker
        h.k32.AssignProcessToJobObject(self.job, self.pi.process)
        h.k32.ResumeThread(self.pi.thread)

    def close(self):
        h.k32.TerminateJobObject(self.job, 1)
        h.k32.CloseHandle(self.job)
        h.k32.CloseHandle(self.pi.thread)
        h.k32.CloseHandle(self.pi.process)

    def page(self, seconds):
        """The debug address of the page, or None."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            try:
                port = pathlib.Path(self.port).read_text().split()[0]
                for t in json.load(urllib.request.urlopen(f'http://127.0.0.1:{port}/json', timeout=5)):
                    if t['type'] == 'page' and t['url'].startswith('file:'):
                        return t['webSocketDebuggerUrl']
            except (OSError, IndexError, ValueError):
                pass
            time.sleep(0.3)
        return None

    def click(self, url, target, seconds, done):
        """Clicks an element with the mouse and waits until done(title)."""
        async def run():
            async with websockets.connect(url, max_size=None) as ws:
                count = 0

                async def call(method, **params):
                    nonlocal count
                    count += 1
                    await ws.send(json.dumps({'id': count, 'method': method, 'params': params}))
                    while True:
                        m = json.loads(await asyncio.wait_for(ws.recv(), 20))
                        if m.get('id') == count:
                            return m.get('result', {})

                async def value(js):
                    return (await call('Runtime.evaluate', expression=js)).get('result', {}).get('value')
                end = time.monotonic() + seconds
                while not await value(f"document.readyState == 'complete' && !!document.getElementById('{target}')"):
                    if time.monotonic() > end:
                        return False
                    await asyncio.sleep(0.2)
                r = json.loads(await value(f"JSON.stringify(document.getElementById('{target}').getBoundingClientRect())"))
                for kind in ('mousePressed', 'mouseReleased'):
                    await call('Input.dispatchMouseEvent', type=kind, x=r['x'] + 8, y=r['y'] + r['height'] / 2, button='left', clickCount=1)
                while time.monotonic() < end:
                    if done(await value('document.title')):
                        return True
                    await asyncio.sleep(0.3)
                return False
        return asyncio.run(run())

    def traced(self, text):
        return os.path.exists(self.trace) and text in pathlib.Path(self.trace).read_text()


def setting_is_on():
    try:
        winreg.CloseKey(winreg.OpenKey(winreg.HKEY_CURRENT_USER, r'Software\Conqueror\Dialogs\Saved'))
        return True
    except OSError:
        return False


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    helper = os.path.join(os.path.abspath(args[0]), 'ConquerorOpen.exe')
    exe = args[1] if len(args) > 1 else next((p for p in map(os.path.expandvars, BROWSERS) if os.path.exists(p)), None)
    if not exe:
        sys.exit('no browser found')
    if setting_is_on():
        sys.exit('The setting is on for this user. Turn it off first, because this test turns it off at its end.')
    root = tempfile.mkdtemp(prefix='cq-browser-')
    browsers, results = [], []

    def start(name):
        b = Browser(exe, root, name)
        browsers.append(b)
        return b, b.page(40)
    try:
        b, url = start('windows')
        shown = bool(url) and b.click(url, 'upload', 20, lambda _: windows_dialog(b.desk))
        results.append(('setting off: the Windows dialog', shown and not os.path.exists(b.trace)))
        browsers.remove(b)
        b.close()
        if subprocess.run([helper, '--set-dialogs']).returncode:
            sys.exit('the registration failed')
        try:
            with ThreadPoolExecutor(2) as pool:
                (up, up_url), (save, save_url) = pool.map(start, ('upload', 'save'))
                note = os.path.join(save.files, 'note.txt')

                def saved(title):
                    return os.path.exists(note) or title == 'no download' and save.traced(GIVEN)
                a = pool.submit(up.click, up_url, 'upload', 25, lambda title: title == 'got one.txt') if up_url else None
                c = pool.submit(save.click, save_url, 'save', 25, saved) if save_url else None
                results.append(('upload: the picker gives the file',
                                bool(a) and a.result() and up.traced('create open') and up.traced(GIVEN)))
                results.append(('save: the picker gives the name',
                                bool(c) and c.result() and save.traced('create save') and save.traced(GIVEN)))
        finally:
            undone = subprocess.run([helper, '--undo-dialogs']).returncode == 0 and not setting_is_on()
            results.append(('the setting is off again', undone))
    finally:
        for b in browsers:
            b.close()
    print(os.path.basename(exe))
    for title, ok in results:
        print('ok  ' if ok else 'FAIL', title)
    good = all(ok for _, ok in results)
    if '--keep' in sys.argv or not good:
        print('kept:', root)
    else:
        # the browser releases its profile a moment after its end
        for _ in range(20):
            shutil.rmtree(root, ignore_errors=True)
            if not os.path.exists(root):
                break
            time.sleep(0.5)
        else:
            print('Windows still uses some files, delete this folder later:', root)
    return 0 if good else 1


if __name__ == '__main__':
    sys.exit(main())
