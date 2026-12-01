# asteroid-watch-manager

Managing an [AsteroidOS](https://asteroidos.org) watch from the phone, over Bluetooth LE. This is the watch's
side; the phone's is in a [fork of AsteroidOSSync](https://github.com/NoszonyLab/AsteroidOSSync).

- the settings of the watch, as in its settings app
- watchfaces with previews, wallpapers, also from a picture on the phone
- apps: list, install from an `.ipk`, remove

> **A paired phone is root on the watch.** With `watch-packaged` installed, every phone that is paired installs and
> removes packages with scripts that run as root, and so does every app on that phone that may use Bluetooth. Nothing is
> asked on the watch. Pair only your own phone. A computer with a key for `watch-bridge` is root in the same way.

## Requirements

- A nightly of AsteroidOS with Qt 6.11 on a 32-bit ARM watch. Only tested on a Samsung Galaxy Watch 4 (SM-R870).
- The [fork of AsteroidOSSync](https://github.com/NoszonyLab/AsteroidOSSync/tree/watch-manager) with the watch
  manager, paired with the watch.

## Install

`asteroid-btsyncd` replaces that of the system, with the internet service and the weather of the
[fork](https://github.com/NoszonyLab/asteroid-btsyncd/tree/feature/internet) in it. As root:

```sh
opkg install watch-packaged_*.ipk asteroid-btsyncd_*.ipk
```

and as the user `ceres`:

```sh
systemctl --user restart asteroid-btsyncd
```

For a computer, with [Asteroid Desk](https://github.com/NoszonyLab/AsteroidOSSync/tree/watch-manager/desktop), also
these as root; who gets a key is in [`watch/bridge`](watch/bridge/README.md):

```sh
opkg install watch-settings_*.ipk watch-bridge_*.ipk
```

To take it away, remove `watch-bridge`, `watch-settings` and `watch-packaged`, and put back the `asteroid-btsyncd` of AsteroidOS, from its
[feed](https://release.asteroidos.org/nightlies/ipk/armv7vehf-neon/):

```sh
opkg remove watch-bridge watch-settings watch-packaged   # those that are installed
mkdir /tmp/stock && cd /tmp/stock   # with nothing but the stock package in it
wget https://release.asteroidos.org/nightlies/ipk/armv7vehf-neon/asteroid-btsyncd_2.1%2B16%2Bgit0%2Be14fbcd9a1-r1_armv7vehf-neon.ipk
opkg install --force-downgrade ./asteroid-btsyncd_*.ipk
```

An `asteroid-btsyncd` built by the layer of [asteroid-phone-link](https://github.com/NoszonyLab/asteroid-phone-link)
alone takes the settings away again, without a question of opkg; this one has the internet service as well.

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
| [`watch/bridge`](watch/bridge) | `watch-bridge`, for a computer |
| [`test/vectors`](test/vectors) | test vectors of the protocol |
| [`layer`](layer) | Yocto layer |

## Build

Add `layer/` to `bblayers.conf` of an AsteroidOS build and run:

```sh
bitbake watch-packaged asteroid-btsyncd watch-bridge
```

The recipes of `watch-packaged` and `watch-bridge` build the last commit on `main`. The packages are in `tmp/deploy/ipk/`.
Those of the releases are built by `.github/package.sh` with the SDK.

Tests: `make check` in `watch/protocol`, `watch/packaged` and `watch/bridge`, `check.sh` in `watch/settings`.

## License

GPL-3.0-or-later, see [`LICENSE.md`](LICENSE.md).
