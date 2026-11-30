# watch-packaged

Files and packages from the phone, over GATT: the service `00003071` of [`docs/protocol.md`](../../docs/protocol.md).
From a computer the same over a Unix socket, which [`watch-bridge`](../bridge) brings.

| Program | Runs as | Does |
|---|---|---|
| `watch-packaged` | root without capabilities, always | the GATT service, the socket, receives files, checks |
| `watch-package-job` | root, during a job | `opkg install` or `opkg remove`, the result |
| `watch-wallpaper` | `ceres`, for a moment | saves a picture in the user's folder of wallpapers |

The first one starts the other two as units of systemd, with what they need in `/var/lib/watch-packaged` (0700).
A job goes on without a phone and without the daemon, which can be what is installed. Its result stays there until
the phone has it.

## Build and test

```sh
make            # libsystemd, libarchive
make check      # unit tests with sanitizers
make fuzz       # clang
make check-system IMAGE=…  # opkg, systemd and a D-Bus with a BlueZ made in the test, in throwaway containers
```

The image for `check-system` is Debian with a compiler, opkg of the tree, systemd, `python3-dbus`, `python3-gi`,
`python3-cbor2`, `sudo`, `xz` and `zstd`. The package is built by [`layer/`](../../layer).

## Rights

A paired phone is root on the watch by decision: it installs packages, and their scripts do what they want.
The limits below are against mistakes, in this code and in what it reads before a job starts.

`watch-packaged`:

| Gets | For |
|---|---|
| uid 0 | to start the two units; BlueZ's calls are accepted from root and from the owner of `org.bluez` only |
| no capabilities, `NoNewPrivileges` | it needs none: what it reads is readable, what it writes is its own |
| `/var/lib/watch-packaged`, `/run/watch-packaged` | the received file and the job; the name of a wallpaper |
| everything else read-only, `/home` hidden | `/var/lib/opkg`, `/etc/opkg`, `.desktop` files, the battery and the screen in `/sys` are only read |
| `AF_UNIX`, no network | the system bus, the socket it is given |
| `@system-service` without `@privileged` and `@resources` | it receives bytes, writes files and reads archives |

The last row needs a systemd with seccomp (`systemctl --version` shows `+SECCOMP`); without it `SystemCallFilter`
and the other settings made of seccomp filters (`RestrictAddressFamilies`, `MemoryDenyWriteExecute`, `RestrictNamespaces`
and the like) have no effect. The capabilities, the read-only file system, the hidden `/home` and the missing network do not depend on it.

It has no name on the bus and no methods for anybody but BlueZ, and the socket is for root and the user of the bridge, so a program of the user cannot ask it for anything.

`watch-package-job` is not limited: scripts of packages enable units, add users, load modules. Nothing of it
comes from the phone but the package and the name of one; there is no shell in between.

`watch-wallpaper` has the user's rights, writes only in `/home/ceres`, and has no capabilities and no network. The daemon
would otherwise need a way into a home where the user can put links.

## What opkg 0.9.0 does

Why a job looks at the list of packages instead of at the exit status of opkg:

- A package whose scripts failed makes every later run fail with 255, for other packages too.
- With a full disk files are cut off or empty with their full size, and the exit status is 0.
- The list of packages is written in place and may be cut off. A job keeps the one from before until it is done.
- `remove` of a package that is not there succeeds. Killed, it forgets what it has unpacked; installing again repairs that.
- Into a pipe it prints everything at the end; a job gives it a terminal.
