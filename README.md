# asteroid-watch-manager

Managing an [AsteroidOS](https://asteroidos.org) watch from the phone, over Bluetooth LE. This is the watch's
side; the phone's is in a [fork of AsteroidOSSync](https://github.com/NoszonyLab/AsteroidOSSync).

- the settings of the watch, as in its settings app
- watchfaces with previews, wallpapers, also from a picture on the phone
- apps: list, install from an `.ipk`, remove

A paired phone is root on the watch: it installs packages, and nothing is asked on the watch.

## Requirements

- A build of AsteroidOS that `layer/` is added to, and a watch that runs it.
- The fork of AsteroidOSSync with the watch manager, paired with the watch.

## Install

Build the packages as described below and install them on the watch, as root:

```sh
opkg install watch-packaged_*.ipk
opkg install --force-reinstall asteroid-btsyncd_*.ipk
```

and as the user `ceres`:

```sh
systemctl --user restart asteroid-btsyncd
```

`opkg remove watch-packaged` and an `asteroid-btsyncd` without the patch take it away again.

## How it works

Two processes register GATT services in the same BlueZ, so that the phone sees one database:

- **Settings**, in `asteroid-btsyncd`, as the user: a patch. The phone gets a schema, and sets keys of one closed
  table; it never gives a path, a `dconf` key or a command.
- **Files and packages**, in `watch-packaged`, a daemon of its own as root, without capabilities and without an
  interface for programs on the watch. opkg runs in a separate unit, which goes on when the phone or the daemon
  is gone. See [`watch/packaged`](watch/packaged/README.md).

Characteristics need an encrypted and authenticated connection. Files go by write without response, with
acknowledgements of our own, and go on where a broken connection left them. The messages are in
[`docs/protocol.md`](docs/protocol.md).

| Directory | |
|---|---|
| [`docs`](docs) | the protocol |
| [`watch/protocol`](watch/protocol) | framing and CBOR, shared by both services |
| [`watch/settings`](watch/settings) | the patch for `asteroid-btsyncd` |
| [`watch/packaged`](watch/packaged) | `watch-packaged` |
| [`test/vectors`](test/vectors) | test vectors of the protocol |
| [`layer`](layer) | Yocto layer |

## Build

Add `layer/` to `bblayers.conf` of an AsteroidOS build and run:

```sh
bitbake watch-packaged asteroid-btsyncd
```

The recipe of `watch-packaged` builds the last commit on `main`. The packages are in `tmp/deploy/ipk/`.

Tests: `make check` in `watch/protocol` and `watch/packaged`, `check.sh` in `watch/settings`.

## License

GPL-3.0-or-later, see [`LICENSE.md`](LICENSE.md).
