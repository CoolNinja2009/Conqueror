# x11_session.sh: an X11 session under Xvfb with a window manager and its own D-Bus, for tests with real programs.
# Source it in a script that "dbus-run-session -- bash script.sh" starts. Conqueror gets state folders of its own.
# pic NAME makes a picture, win CLASS finds a window, key KEYS types, clip TYPE reads the clipboard, finish stops all.
export LC_ALL=C.UTF-8
export DISPLAY=:77 GDK_BACKEND=x11 QT_QPA_PLATFORM=xcb SDL_VIDEODRIVER=x11 LIBGL_ALWAYS_SOFTWARE=1 SDL_AUDIODRIVER=dummy
export XDG_RUNTIME_DIR=/tmp/xs-run XDG_CONFIG_HOME=/tmp/xs-conf XDG_STATE_HOME=/tmp/xs-state XDG_CACHE_HOME=/tmp/xs-cache XDG_SESSION_TYPE=x11
unset WAYLAND_DISPLAY
rm -rf /tmp/xs-*; mkdir -p -m 700 /tmp/xs-run /tmp/xs-conf /tmp/xs-state /tmp/xs-cache /tmp/xs-cq/net /tmp/xs-pic
export CONQUEROR_STATE_DIR=/tmp/xs-cq CONQUEROR_NET_DIR=/tmp/xs-cq/net CONQUEROR_PORTABLE=1 CONQUEROR_NET_SHEET=none CONQUEROR_PROFILE_PANEL=none
Xvfb :77 -screen 0 1280x1024x24 >/tmp/xs-xvfb.log 2>&1 & XP=$!
for i in $(seq 50); do xdotool getdisplaygeometry >/dev/null 2>&1 && break; sleep .1; done
xfwm4 --compositor=off >/tmp/xs-wm.log 2>&1 & WM=$!
sleep 1
for k in raise_on_click click_to_focus raise_on_focus; do xfconf-query -c xfwm4 -p /general/$k -n -t bool -s false; done
B=~/build-conqueror/build-linux/bin/Conqueror
R=/tmp/xs-fix; rm -rf $R; mkdir -p "$R/from here" $R/to
pic() { import -window root /tmp/xs-pic/$1.png; }
win() { local w; for i in $(seq 100); do w=$(xdotool search --onlyvisible --class "$1" 2>/dev/null | tail -1); [ -n "$w" ] && { echo $w; return; }; sleep .1; done; echo "no window $1" >&2; }
key() { xdotool key --clearmodifiers "$@"; sleep .4; }
focus() { timeout 4 xdotool windowactivate --sync $1; sleep .3; }
clip() { timeout 3 xclip -selection clipboard -o -t "$1" 2>&1; }
finish() { kill $CQ $OTHERS 2>/dev/null; sleep .5; kill $WM $XP 2>/dev/null; wait 2>/dev/null; }
