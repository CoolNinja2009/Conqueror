# The takes that capture.py records. Coordinates are logical pixels of a 1280 x 720 window.
from capture import Take

S = r'C:\Studio'
LIGHT, DARK = 'liquid-light', 'liquid-dark'
ROW = dict(Backups=196, Documents=234, Downloads=272, orbit=310, Photos=348, pond=386, Renders=424, Videos=538)


def cmd(t, text, cps=60):
    return t.key('ctrl+l').wait(.15).type(text, cps).wait(.1).key('enter')


def all_takes():
    out = []

    def T(*a, **k):
        t = Take(*a, **k)
        out.append(t)
        return t

    # The setup run: it leaves saved views for Photos and Videos. Use its state folder for the other takes.
    t = T('setup', 7, S + r'\Photos')
    cmd(t.at(.8), ':view extralarge')
    cmd(t.wait(.6), S + r'\Videos')
    cmd(t.wait(.8), ':view extralarge')

    # 1. The first look. The pointer opens the wrong folder, goes back, and opens the correct one.
    t = T('hero', 8, S)
    t.at(1.2).move(520, ROW['Backups'], .5).move(430, ROW['Renders'], .5).click(twice=True)
    t.wait(.55).key('alt+left').wait(.35).click(420, ROW['Photos'], .5, twice=True).wait(1.0)
    t.move(700, 420, .5).wheel(620, 1.3)

    # 2. The address bar takes a command, and the Tree view opens.
    t = T('tree', 11, S)
    t.at(1.0).click(560, 92, .5).wait(.25).type(':view tree', 11).wait(.35).key('enter')
    t.wait(1.0).move(380, 440, .7).move(620, 480, .7).move(1090, 536, .6).click(twice=True).wait(1.4).move(760, 480, .7)

    # 3. Clean finds node_modules.
    t = T('clean', 9, S, look=DARK)
    t.at(1.0)
    cmd(t, ':clean extreme C:/Studio', 30)
    t.wait(3).move(560, 330, .7).wait(.4).move(600, 420, .5)

    # 4. The wrong file goes to the Recycle Bin. Ctrl+Z brings it back.
    t = T('undo', 8, S + r'\Documents')
    t.at(1.2).click(480, 576, .6).wait(.4).key('delete').wait(.7).click(828, 391, .45).wait(1.6).key('ctrl+z')

    # 5. Git.
    t = T('git', 13, S + r'\orbit', look=DARK)
    t.at(1.4).move(560, 186, .6).move(1000, 183, 1.9).move(842, 184, .8).wait(.5)
    t.click(1229, 169, .7).wait(1.6).key('left', 4, .28).wait(.6).key('ctrl+g').wait(1.2).move(500, 420, .6).wheel(1400, 1.6)

    # 6. Short clips.
    t = T('zip', 6, S + r'\Downloads')
    t.at(1.1).click(430, 196, .45, twice=True).wait(1.0).click(430, 234, .45, twice=True)
    t = T('quick', 7, S + r'\Photos', look=DARK)
    t.at(1.2).click(420, 300, .4).wait(.3).key('space').wait(.9).key('right', 5, .45)
    t = T('code', 6, S + r'\pond', look=DARK)
    t.at(1.0)
    cmd(t, ':coder C:/Studio/pond/koi.c')
    t.wait(.8).move(700, 400, .4).wheel(3200, 2.2)
    t = T('videos', 7, S + r'\Videos', look=DARK)
    t.at(.6)
    cmd(t, ':view extralarge')
    t.wait(2.2).move(640, 330, .6).wheel(500, 1.0)
    t = T('split', 6, S)
    t.at(1.0)
    cmd(t, ':split')
    t.wait(.6).move(960, 300, .5)
    t = T('palette', 6, S)
    t.at(1.1).key('ctrl+k').wait(.35).type('git', 9).wait(.5).key('backspace', 3, .08).type('dark', 9).wait(.35).key('enter')
    t = T('term', 6, S + r'\orbit', look=DARK)
    t.at(1.0)
    cmd(t, ':term')
    t.wait(1.6).type('git log --oneline -8', 22).key('enter')

    # 7. The same folder in each appearance.
    for n, look in [('light', LIGHT), ('nexus', 'nexus'), ('ember', 'theme-ember'), ('normal', 'normal-light'),
                    ('dark', DARK), ('paper', 'theme-paper')]:
        T('skin_' + n, 3.2, S, look=look)

    # 8. What you are.
    t = T('who', 6, S)
    t.at(1.2).click(926, 122, .6).wait(1.2).move(560, 214, .6)
    return out
