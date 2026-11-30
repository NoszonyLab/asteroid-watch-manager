#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Builds asteroid-btsyncd with sanitizers and runs the test: check.sh <btsyncd> <mlite> <amber-mpris> <build directory>
# <btsyncd> is a clone with the patch on it. Needs the container image of test/Containerfile: podman build -t wm-set-dev -f test/Containerfile test
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
btsyncd=$(realpath "$1") mlite=$(realpath "$2") amber=$(realpath "$3")
for f in "$root"/watch/protocol/wm_*.[ch]; do cmp "$f" "$btsyncd/src/${f##*/}"; done
mkdir -p "$4"
out=$(realpath "$4")
exec podman run --rm --userns=keep-id --security-opt label=disable --security-opt seccomp=unconfined --cap-add SYS_PTRACE \
    -v "$root:$root" -v "$btsyncd:$btsyncd:ro" -v "$mlite:$mlite:ro" -v "$amber:$amber:ro" -v "$out:$out" \
    --tmpfs /usr/share/asteroid-launcher:mode=777 --tmpfs /etc/asteroid:mode=777 --tmpfs /usr/share/supported-languages:mode=777 \
    localhost/wm-set-dev bash -c "cmake -G Ninja -S '$here/test' -B '$out' -DSANITIZE=ON -DBTSYNCD='$btsyncd' -DMLITE='$mlite' -DAMBER='$amber' >/dev/null \
        && ninja -C '$out' && python3 '$here/test/run.py' '$out/asteroid-btsyncd' '$root/test/vectors/vectors.json' ${*:5}"
