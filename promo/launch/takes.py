# The takes that capture.py records. Coordinates are logical pixels of a 1280 x 720 window.
import os

from capture import Take

S, CARD, TRIP = r'C:\Studio', r'C:\Card\DCIM', 'G:/Trip'
LIGHT, DARK = 'liquid-light', 'liquid-dark'


def cmd(t, text, cps=60):
    return t.key('ctrl+l').wait(.15).type(text, cps).wait(.1).key('enter')


def all_takes():
    out = []

    def T(*a, **k):
        k['settings'] = {'storage.show': '0', **k.get('settings', {})}   # its row would move the list
        t = Take(*a, **k)
        out.append(t)
        return t

    # The setup run: it leaves saved views for Photos and Videos. Use its state folder for the other takes.
    t = T('setup', 7, S + r'\Photos')
    cmd(t.at(.8), ':view extralarge')
    cmd(t.wait(.6), S + r'\Videos')
    cmd(t.wait(.8), ':view extralarge')

    # 1. The headline: 100 GB from a slow source are ready at once (instant files). The copy stops after the take.
    # Conqueror would start the player with the environment of the recording, so the player here is a program that ends.
    t = T('instant', 14, CARD, env=dict(CONQUEROR_INSTANT_LIMIT='90000'), clear=TRIP,
          settings={'player.mpv': r'C:\Windows\System32\where.exe'})
    cmd(t.at(.3), ':split', 200)
    t.wait(.3).click(960, 400, .2)
    cmd(t.wait(.2), TRIP, 200)
    t.wait(.5).click(300, 400, .3).key('ctrl+a')
    t.at(3.4).key('ctrl+k').wait(.35).type('copy other', 14).wait(.3).key('enter').wait(.2).click(850, 392, .5)
    t.at(7.4).move(1000, 420, .5).wheel(1600, .8).wait(.3).click(832, 606, .5, twice=True)

    # 2. The address bar takes a command, and the Tree view opens.
    t = T('tree', 11, S)
    t.at(1.0).click(480, 79, .5).wait(.25).type(':view tree', 11).wait(.35).key('enter')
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
    t.at(1.4).move(560, 165, .6).move(1000, 165, 1.9).move(842, 165, .8).wait(.5)
    t.click(1224, 150, .7).wait(1.6).key('left', 4, .28).wait(.6).key('ctrl+g').wait(1.2).move(500, 420, .6).wheel(1400, 1.6)

    # 6. Short clips.
    t = T('zip', 6, S + r'\Downloads')
    t.at(1.1).click(430, 186, .45, twice=True).wait(1.0).click(430, 224, .45, twice=True)
    t = T('quick', 9, S + r'\Photos', look=DARK)
    t.at(1.2).click(420, 300, .4).wait(.3).key('space').wait(.9).key('right', 5, 1.1)
    t = T('code', 6, S + r'\pond', look=DARK)
    t.at(1.0)
    cmd(t, ':coder C:/Studio/pond/koi.c')
    t.wait(.8).move(700, 400, .4).wheel(3200, 2.2)
    t = T('palette', 6, S)
    t.at(1.1).key('ctrl+k').wait(.35).type('git', 9).wait(.5).key('backspace', 3, .08).type('dark', 9).wait(.35).key('enter')
    t = T('term', 9, S + r'\orbit', look=DARK)
    t.at(1.0)
    cmd(t, ':term')
    t.wait(1.6).type('git log --oneline -8', 22).key('enter')

    # The features of December 23 (features.py makes the folders).
    t2 = Take('seeded', 11, r'G:\Old projects', settings={'storage.show': '1'})
    t2.at(3.4).move(430, 402, .8).wait(1.6)
    cmd(t2, ':seeds', 14)
    t = T('seeds', 14, r'G:\Old projects', seeds=5, after=t2, settings={'seeds.places': 'F:\\Old projects\n', 'storage.show': '1'})
    t.at(1.0).click(430, 420, .5).key('ctrl+a').wait(.4)
    cmd(t, ':shrink', 20)
    t.wait(2.6).click(915, 554, .7).wait(1).move(760, 520, .6)
    t = T('storage', 9, r'G:\Studio', settings={'storage.show': '1'})
    t.at(1.0).move(860, 160, .8).move(925, 158, 1.0).wait(.6).click(1224, 160, .7).wait(1.2).move(776, 163, .8)
    t = T('library', 7, r'G:\Movies', look=DARK, settings={'library.folders': 'G:\\Movies\n'})
    cmd(t.at(.6), ':library')
    t = T('docs', 7, r'G:\Paperwork')
    cmd(t.at(.6), ':search contents')
    t.wait(.5).type('deposit', 12)
    t = T('games', 7, S, look=DARK, env=dict(CONQUEROR_GAMES_ROOT=os.environ['TEMP'] + r'\conq-launch\games'), settings={'games.online': '0'})
    cmd(t.at(.6), ':games')

    # The disk manager is not in master yet: use a build of its branch. The disks are made up, and no job runs on a disk.
    t = T('disks', 12, S, env=dict(CONQUEROR_DISKS_SAMPLE='normal'))
    cmd(t.at(.6), ':disks')
    t.wait(1.4).click(603, 678, .7).wait(.9).move(816, 370, .6).drag(794, 370, .5).wait(.1).drag(838, 370, .9).wait(.6).click(876, 509, .6).wait(2.5)

    # 7. The same folder in each appearance.
    for n, look in [('light', LIGHT), ('nexus', 'nexus'), ('ember', 'theme-ember'), ('normal', 'normal-light'),
                    ('dark', DARK), ('paper', 'theme-paper')]:
        T('skin_' + n, 3.2, S, look=look)

    # 8. What you are.
    t = T('who', 6, S)
    t.at(1.2).click(939, 111, .6).wait(1.2).move(560, 214, .6)
    return out
