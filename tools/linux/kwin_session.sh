# kwin_session.sh: a Wayland session in a virtual KWin (no screen, no card) with its own state folders, for tests with real
# programs. Source it in a script that "dbus-run-session -- bash script.sh" starts. KW, KH and KS are the width, the height
# and the scale. pic NAME makes a picture, inp "move X Y; down 0; up 0; key CODE 1; sleep MS" moves the pointer, finish stops all.
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
export LC_ALL=C.UTF-8 LIBGL_ALWAYS_SOFTWARE=1 SDL_AUDIODRIVER=dummy XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=KDE
rm -rf /tmp/xs-*; mkdir -p -m 700 /tmp/xs-run /tmp/xs-conf /tmp/xs-state /tmp/xs-cache /tmp/xs-cq/net /tmp/xs-pic
export XDG_RUNTIME_DIR=/tmp/xs-run XDG_CONFIG_HOME=/tmp/xs-conf XDG_STATE_HOME=/tmp/xs-state XDG_CACHE_HOME=/tmp/xs-cache
export CONQUEROR_STATE_DIR=/tmp/xs-cq CONQUEROR_NET_DIR=/tmp/xs-cq/net CONQUEROR_PORTABLE=1 CONQUEROR_NET_SHEET=none CONQUEROR_PROFILE_PANEL=none
export KWIN_WAYLAND_NO_PERMISSION_CHECKS=1 KWIN_SCREENSHOT_NO_PERMISSION_CHECKS=1
printf "[Windows]\nPlacement=Smart\n" > /tmp/xs-conf/kwinrc
gcc -o /tmp/xs-input "$here/kwin_input.c" -lwayland-client || exit 1
unset DISPLAY WAYLAND_DISPLAY
kwin_wayland --virtual --socket way-x --width ${KW:-1900} --height ${KH:-1000} > /tmp/xs-kwin.log 2>&1 & KWIN=$!
for i in $(seq 100); do [ -S /tmp/xs-run/way-x ] && break; sleep .1; done; sleep 1
export WAYLAND_DISPLAY=way-x
# "--scale" of a virtual KWin only makes the output larger, so the factor is set as the desktop settings do it
[ "${KS:-1}" = 1 ] || { QT_QPA_PLATFORM=wayland timeout 10 kscreen-doctor output.Virtual-0.scale.$KS >/tmp/xs-kscreen.log 2>&1; sleep .5; }
export GDK_BACKEND=wayland SDL_VIDEODRIVER=wayland QT_QPA_PLATFORM=wayland
B=${BIN:-~/build-conqueror/build-linux/bin/Conqueror}; R=/tmp/xs-fix; mkdir -p "$R/from here" $R/to
pic() { python3 "$here/kwin_shot.py" /tmp/xs-pic/$1.png; }
inp() { echo "$1" | tr ";" "\n" | /tmp/xs-input; }
finish() { kill $CQ $OTHERS 2>/dev/null; sleep .5; kill $KWIN; wait 2>/dev/null; }
