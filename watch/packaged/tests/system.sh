#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# The parts that need opkg, systemd and a bus. Usage: system.sh IMAGE (Debian with what the Makefile says)
set -eu
here=$(cd "$(dirname "$0")/.." && pwd)
top=$(cd "$here/../.." && pwd)
image=$1
engine=${ENGINE:-podman}
options=(--rm --security-opt label=disable -v "$top:$top" -w "$here/tests" ${OPTIONS:-})

$engine run "${options[@]}" -w "$here" "$image" make -s -j4 all build/san/watch-packaged build/san/watch-package-job build/san/watch-wallpaper
$engine run "${options[@]}" --tmpfs /small:size=80m --tmpfs /usr/share/t-fill:size=8m "$image" python3 opkg.py ../build/san

# As it is installed, and with sanitizers, which need more than the unit gives
for kind in plain san; do
    c=$($engine run -d "${options[@]}" --cap-add SYS_ADMIN,NET_ADMIN,SYS_PTRACE,AUDIT_WRITE --systemd=always "$image" /lib/systemd/systemd)
    trap '$engine kill "$c" >/dev/null' EXIT
    $engine exec "$c" bash -euc '
        until systemctl is-system-running 2>/dev/null | grep -qE "running|degraded"; do sleep 0.2; done
        useradd -m ceres
        useradd -r -M -s /bin/sh watchman
        cp ../../bridge/data/watch-packaged.socket /usr/lib/systemd/system/
        cp bluez.conf /etc/dbus-1/system.d/
        make -s -C .. install
        if [ '$kind' = san ]; then
            cp ../build/san/watch-* /usr/libexec/
            for unit in watch-packaged watch-wallpaper; do
                mkdir -p /etc/systemd/system/$unit.service.d
                printf "[Service]\nMemoryMax=infinity\nSystemCallFilter=\nEnvironment=ASAN_OPTIONS=detect_leaks=0\n" > /etc/systemd/system/$unit.service.d/san.conf
            done
        fi
        systemctl daemon-reload
        systemctl reload dbus
        python3 bus.py || { journalctl -b --no-pager | tail -40; exit 1; }
        # It comes back after the bus is lost
        systemctl kill -s KILL dbus.service
        for i in $(seq 30); do sleep 0.5; systemctl is-active -q watch-packaged 2>/dev/null && [ $i -gt 14 ] && echo "bus loss: ok" && exit; done
        systemctl status watch-packaged --no-pager; exit 1'
    $engine kill "$c" >/dev/null
    trap - EXIT
done
