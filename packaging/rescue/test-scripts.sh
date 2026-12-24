#!/bin/sh
# test-scripts.sh: tests rescue-share and rescue-drivers with false programs that record their arguments. It needs only a POSIX
# shell: no root, no container, no network. It writes only in a temporary folder.
here=$(cd "$(dirname "$0")" && pwd); bin=$here/rootfs/usr/local/bin
t=$(mktemp -d); trap 'rm -rf "$t"' EXIT
mkdir -p "$t/fake" "$t/media" "$t/run"
for p in mount umount sshfs dpkg insmod depmod udevadm foot; do
    printf '#!/bin/sh\necho "%s $*" >> "%s/log"\n[ ! -e "%s/fail-%s" ]\n' "$p" "$t" "$t" "$p" > "$t/fake/$p"
    chmod +x "$t/fake/$p"
done
PATH=$t/fake:$PATH; export PATH
export RESCUE_AS= RESCUE_MEDIA="$t/media" RESCUE_RUN="$t/run" RESCUE_CMDLINE="$t/cmdline" RESCUE_STICK="$t/stick"
bad=0
check() { if ! eval "$2"; then echo "FAILED: $1"; bad=1; fi; }
share() { : > "$t/log"; rm -rf "$t/media"; mkdir "$t/media"; printf "$1" | sh "$bin/rescue-share" > "$t/out" 2>&1; }

share '1\npc\nPhotos\nanna\n5\n'
check "smb" 'grep -qF "mount -t cifs //pc/Photos $t/media/Photos -o uid=1000,gid=1000,nosuid,nodev,username=anna" "$t/log"'
share '1\npc\nPhotos\n\n5\n'
check "smb guest" 'grep -q "nodev,guest" "$t/log"'
share '2\nnas\n/srv/data\n5\n'
check "nfs" 'grep -qF "mount -t nfs -o nosuid,nodev nas:/srv/data $t/media/data" "$t/log"'
share '3\nnas\nbob\n\n5\n'
check "ssh" 'grep -qF "sshfs bob@nas: $t/media/nas -o allow_other" "$t/log"'
# refusals: no mount program starts
for in in '1\n-o\n5\n' '1\npc,x\n5\n' '1\npc\na/b\n5\n' '1\npc\n..\n5\n' '1\npc\ns\nu,dir_mode=0\n5\n' '1\npc\ns\n-u\n5\n' '2\nnas\nsrv\n5\n' '2\nnas\n/a$(id)\n5\n' '2\nn;id\n5\n' '3\nnas\n\n5\n' '3\nnas\n-oProxyCommand=x\n5\n' '4\n..\n5\n'; do
    share "$in"
    check "refused: $in" '[ ! -s "$t/log" ]'
done
touch "$t/fail-mount"
share '2\nnas\n/srv/data\n5\n'
check "a failed mount leaves no folder" '[ ! -e "$t/media/data" ] && grep -q "could not be connected" "$t/out"'
rm "$t/fail-mount"

# drivers
mkdir -p "$t/stick/live" "$t/stick/drivers"
echo "boot=rescue cqr.part=0a1b-2c3d quiet" > "$t/cmdline"
touch "$t/stick/drivers/net.deb" "$t/stick/drivers/disk.ko" "$t/stick/drivers/-x.deb" "$t/stick/drivers/a b.deb" "$t/stick/drivers/readme.txt"
: > "$t/log"
sh "$bin/rescue-drivers" fetch
printf '\n' | sh "$bin/rescue-drivers" ask > "$t/out"
check "only Enter loads nothing" '[ ! -s "$t/log" ] && grep -q "net.deb" "$t/out"'
check "strange names are not listed" '! grep -q -e "-x.deb" -e "a b.deb" -e readme "$t/out"'
printf 'y\n\n' | sh "$bin/rescue-drivers" ask > "$t/out"
check "y loads" 'grep -q "^dpkg -i $t/run/drivers/net.deb\$" "$t/log" && grep -q "^insmod $t/run/drivers/disk.ko" "$t/log"'
touch "$t/fail-insmod"
printf 'y\n\n' | sh "$bin/rescue-drivers" ask > "$t/out"
check "a module that fails is told" 'grep -q "Not all drivers loaded" "$t/out"'
: > "$t/log"; rm -rf "$t/run"; mkdir "$t/run"; rm "$t/stick/drivers/"*
sh "$bin/rescue-drivers"; sh "$bin/rescue-drivers"
check "no drivers, no question" '! grep -q foot "$t/log"'

for f in "$bin"/rescue-* "$here"/rootfs/etc/initramfs-tools/scripts/rescue "$here"/rootfs/etc/initramfs-tools/hooks/rescue; do
    sh -n "$f" || { echo "FAILED: syntax of $f"; bad=1; }
done
[ $bad = 0 ] && echo "All tests passed."
exit $bad
