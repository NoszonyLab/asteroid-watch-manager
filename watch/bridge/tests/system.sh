#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The bridge behind a real sshd, with the real services: system.sh <build directory of watch/settings/check.sh>
# Needs podman build -t wm-bridge-dev -f tests/Containerfile tests
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
top=$(cd "$here/../.." && pwd)
settings=$(realpath "$1")
engine=${ENGINE:-podman}
c=$($engine run -d --rm --memory 6g --security-opt label=disable -v "$top:$top" -v "$settings:$settings:ro" -w "$here" --cap-add SYS_ADMIN,NET_ADMIN,SYS_PTRACE,AUDIT_WRITE \
    --systemd=always localhost/wm-bridge-dev /lib/systemd/systemd)
trap '$engine kill "$c" >/dev/null' EXIT
$engine exec "$c" bash -euc '
    until systemctl is-system-running 2>/dev/null | grep -qE "running|degraded"; do sleep 0.2; done
    useradd -m -u 1000 -s /bin/bash ceres && passwd -q -d ceres && mkdir -p /var/lib/systemd/linger && touch /var/lib/systemd/linger/ceres
    # As the recipe makes it
    groupadd -r watchman && useradd -r -M -d /var/lib/watchman -s /usr/libexec/watch-bridge -p "*" -g watchman watchman && mkdir /var/lib/watchman
    export BUILD=/tmp/build
    make -s all && make -s -C ../packaged BUILD=/tmp/packaged install
    install -m 0755 "'"$settings"'/watch-settings" /usr/libexec/watch-settings
    python3 tests/system.py || { journalctl -b --no-pager | grep -vE "sudo|pam_|session" | tail -25; exit 1; }'
