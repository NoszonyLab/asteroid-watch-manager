# Settings service

A patch for `asteroid-btsyncd` that adds the settings service of [`docs/protocol.md`](../../docs/protocol.md): settings, watchfaces and wallpapers.

- `settingstable.cpp`: the one table SCHEMA is made of and SET is checked against.
- `settingsbackend.h`, `settingsbackends.h`: a backend knows the values of its keys while a phone is in a session. A key it does not have is left out of SCHEMA.
- `settingsservice.cpp`: the GATT service and the messages.
- `wm_cbor.c`, `wm_frame.c`: copies of [`watch/protocol`](../protocol).

| Backend | What it talks to |
|---|---|
| `DconfBackend` | dconf, and the files of `asteroid-launcher` |
| `MceBackend` | MCE |
| `VolumeBackend` | `com.Meego.MainVolume2` on PulseAudio's own bus |
| `TimeBackend` | `org.freedesktop.timedate1` |
| `LanguageBackend` | `org.nemomobile.lipstick`, `org.freedesktop.locale1` |
| `ConnmanBackend` | connman; an agent only while it connects |
| `UsbBackend` | `com.meego.usb_moded` |
| `SshBackend` | `org.asteroidos.Ssh1`, of [meta-fresh](https://github.com/NoszonyLab/meta-fresh) |
| `PowerBackend` | `org.freedesktop.login1` |
| `BluetoothBackend`, `AboutBackend` | BlueZ, files; read only |

## Test

A phone made of Python writes to the characteristics of the real daemon, with stubs of the services behind it and a real dconf.

    git clone https://github.com/AsteroidOS/asteroid-btsyncd && git -C asteroid-btsyncd am ../0001-Add-a-settings-service.patch
    podman build -t wm-set-dev -f test/Containerfile test
    ./check.sh asteroid-btsyncd <mlite> <amber-mpris> <build directory>

`mlite` and `amber-mpris` are sources, in the revisions of meta-asteroid.
