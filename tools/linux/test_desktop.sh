#!/bin/sh
# test_desktop.sh <cargo target folder>: the parts of ConquerorRemote that need a service of the desktop, each with a service of
# its own: a keyring in a temporary home folder on a private D-Bus, the clipboard of an Xvfb, and mDNS on this network.
cd "$(dirname "$0")/../../remote" || exit 1
export CARGO_TARGET_DIR=$1; unset CONQUEROR_NO_KEYRING
exe=$(cargo test --locked --lib --no-run 2>&1 | sed -n 's/.*Executable.*(\(.*\))/\1/p'); [ -x "$exe" ] || exit 1
run() { "$exe" --ignored --exact "win::tests::$1" --nocapture 2>&1 | grep "^test \|panicked\|Found" ; }
home=$(mktemp -d); mkdir -m 700 "$home/run"
HOME=$home XDG_RUNTIME_DIR=$home/run XDG_DATA_HOME=$home/data EXE=$exe dbus-run-session -- sh -c \
    'printf fixture | gnome-keyring-daemon --unlock --components=secrets --daemonize > /dev/null 2>&1; sleep 1; "$EXE" --ignored --exact win::tests::keyring 2>&1' | grep "^test win\|panicked"
rm -rf "$home"
Xvfb :78 -screen 0 640x480x24 > /dev/null 2>&1 & x=$!
sleep 1
(env -u WAYLAND_DISPLAY DISPLAY=:78 HOLD=4 "$exe" --ignored --exact win::tests::clipboard 2>&1 | grep "^test win\|panicked") & t=$!
sleep 2; echo "another program reads: $(DISPLAY=:78 timeout 5 xclip -o -selection clipboard 2>&1 | tr '\n' '|')"
wait $t; kill $x
run mdns
