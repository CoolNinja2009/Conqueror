#!/bin/sh
# run.sh <test_servers> <ConquerorRemote>: starts real servers in containers (SFTP, FTP, WebDAV, S3), runs the test against each
# one and stops them. The ports are 2022, 2121, 21100 to 21110, 8088 and 9009 of this computer.
here=$(cd "$(dirname "$0")" && pwd); ip=$(ip -4 route get 1.1.1.1 | sed -n 's/.* src \([0-9.]*\).*/\1/p')
podman build -q -t conq-servers "$here" > /dev/null || exit 1
podman run -d --rm --name conq-servers -p 2022:2022 -p 2121:2121 -p 21100-21110:21100-21110 -p 8088:8088 conq-servers > /dev/null
podman run -d --rm --name conq-s3 -p 9009:9009 --entrypoint sh docker.io/rclone/rclone -c \
    'mkdir -p /data/box && rclone serve s3 --auth-key ana,fixture-pass --addr :9009 /data' > /dev/null
trap 'podman stop -t 1 conq-servers conq-s3 > /dev/null 2>&1' EXIT
sleep 3; bad=0
export CONQUEROR_NO_KEYRING=1 CONQUEROR_STATE_DIR=$(mktemp -d)
"$1" "$2" "sftp://127.0.0.1:2022/home/ana" /home/ana || bad=1
"$1" "$2" "ftp://127.0.0.1:2121/" /home/ana || bad=1
"$1" "$2" "dav://127.0.0.1:8088/" "" || bad=1
"$1" "$2" "s3+http://127.0.0.1:9009/box" "" || bad=1
rm -r "$CONQUEROR_STATE_DIR"
exit $bad
