# License

Copyright (C) 2026 Jakub Mendyka

This repository is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version.

It is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

The full license text is in [`COPYING`](COPYING).

SPDX-License-Identifier: `GPL-3.0-or-later`

## Third-party components

- `watch/settings/0001-Add-a-settings-service.patch` changes [asteroid-btsyncd](https://github.com/AsteroidOS/asteroid-btsyncd), Copyright (C) Florent Revest and others, licensed under the GNU General Public License, version 3. The files it adds may be used under version 3 or later.

## Not in this repository

| | Used by | License |
|---|---|---|
| libsystemd (sd-bus, sd-event) | `watch-packaged` | LGPL-2.1-or-later |
| libcap, through libsystemd | `watch-packaged` | BSD-3-Clause or GPL-2.0-only, used under BSD-3-Clause |
| libarchive | `watch-packaged`, `watch-package-job` | BSD-2-Clause |
| zlib, bzip2, liblzma, through libarchive | the same | Zlib, bzip2-1.0.6, 0BSD |
| zstd, through libarchive | the same | BSD-3-Clause or GPL-2.0-only, used under BSD-3-Clause |
| libstdc++, libgcc | all three programs | GPL-3.0-or-later with the GCC Runtime Library Exception |
| glibc | all three programs | LGPL-2.1-or-later |
| Qt, mlite, amber-mpris | `asteroid-btsyncd` | LGPL-3.0-only, LGPL-2.1-or-later, LGPL-2.1-only |
| opkg | run by `watch-package-job` as a program of its own | GPL-2.0-or-later |
| Debian, Python, python3-dbus, python3-gi, python3-cbor2, libFuzzer | tests | their own |
