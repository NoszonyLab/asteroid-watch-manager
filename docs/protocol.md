# Watch manager protocol

Version 1.2. Between AsteroidOS Sync (the phone) and two services on the watch:

| Service | Process | UUID |
|---|---|---|
| Settings | `asteroid-btsyncd` (`ceres`) | `00002071-0000-0000-0000-00A57E401D05` |
| Files and packages | `watch-packaged` (root) | `00003071-0000-0000-0000-00A57E401D05` |

A computer speaks the same over SSH instead of Bluetooth: [Stream transport](#stream-transport). What is said of the phone holds for it as well.

Integers outside CBOR are little endian.

## Characteristics

| UUID | Name | Flags |
|---|---|---|
| `00002001-0000-0000-0000-00A57E401D05` | settings request | `encrypt-authenticated-write` |
| `00002002-0000-0000-0000-00A57E401D05` | settings response | `encrypt-authenticated-read`, `encrypt-authenticated-notify` |
| `00003001-0000-0000-0000-00A57E401D05` | files request | `encrypt-authenticated-write` |
| `00003002-0000-0000-0000-00A57E401D05` | files response | `encrypt-authenticated-read`, `encrypt-authenticated-notify` |
| `00003003-0000-0000-0000-00A57E401D05` | file data | `write-without-response`, `encrypt-authenticated-write` |

- Requests are written with response, file data without. Every value is at most `min(MTU - 3, 512)` bytes.
  A write with an offset other than 0 is refused. A phone does not use long (prepared) writes: BlueZ hands them on as one value.
- The watch takes the MTU from the options of `WriteValue` (23 if it is missing).
- Reading a response characteristic gives an empty value; responses come only as notifications.
- A phone that does not find a service hides what depends on it.
- The services are registered for as long as their process runs.

## Framing

A message is cut into chunks, one chunk per write or notification:

    chunk:    control (u8), part of the message
    message:  body length (u16), type (u8), request id (u16), body (CBOR)

- `control`: bit 7 is set in the first chunk of a message, bits 0-6 count the chunks of the message from 0,
  modulo 128. The message header is always whole in the first chunk.
- A message without a body has length 0. Chunks of two messages in one direction are never mixed.
- A first chunk drops an unfinished message. A chunk that does not have the expected number, or that has no
  message to continue, is dropped together with the unfinished message. A chunk without message bytes,
  or with more bytes than the message still needs, is dropped in the same way.
- A chunk that is refused gets no answer: the phone's request runs into its timeout.
- An unfinished message is also dropped on disconnect, on `StartNotify` and `StopNotify`, and 10 s after its last chunk.

Body limits: 4096 bytes to the watch, 60000 bytes to the phone. A longer one is dropped from its first chunk on.
The chunks of a response are not mixed with those of another, so a preview delays other responses until it is out.

### CBOR

The body is a map with text keys. Allowed: unsigned and negative integers that fit in 64 bits signed, byte strings,
text strings (valid UTF-8, no NUL), arrays, maps with text keys, `true`, `false`, `null`.
Not allowed: indefinite lengths, tags, floats, other simple values, a key twice in one map, nesting deeper than 8
(the body map is level 1), bytes after the map. The shortest form of a head is written; any form is read.
Unknown keys are ignored.

### Types and ids

| Type | Meaning |
|---|---|
| `0x01`-`0x3F` | request, from the phone |
| request + `0x80` | reply, from the watch, with the id of the request |
| `0x40`-`0x7F` | event, from the watch, id 0 |
| `0xFF` | ERROR, from the watch, with the id of the request |

- The phone picks ids 1-65535 and does not use one again while its request is open. A message of id 0 is dropped by the watch,
  a reply with an unknown id by the phone.
- Every request gets exactly one reply or ERROR, in any order. At most 4 requests are open per service; the fifth gets `busy`.
- Timeout on the phone: 10 s from the last chunk of the request, 20 s for END. After it the phone may ask again: SET (not of an action), BEGIN, STATUS, END, ABORT and
  RESULT_ACK can be repeated, INSTALL and REMOVE are answered `busy` with the running job.
  An action is not sent again by itself.

### ERROR `0xFF`

`{"code": text, "msg": text?, "key": text?, ...}`. `msg` is English, for logs, at most 1024 bytes.

| Code | Meaning | More keys |
|---|---|---|
| `bad_request` | not CBOR, or a key is missing or of the wrong type | `key` |
| `unknown_type` | no such request | |
| `hello` | HELLO has to come first | |
| `version` | no common version | `v` |
| `busy` | too many requests; a transfer or a job is running | `job` (as in PROGRESS, when a job is what runs) |
| `unknown_key` | not in the schema | `key` |
| `bad_value` | type, range or step | `key` |
| `read_only` | the field cannot be set | `key` |
| `unavailable` | the watch does not have what is behind it, or it does not answer | `key` |
| `failed` | what is behind it refused | `key` |
| `bad_key`, `weak_key`, `private_key` | not one public key without options; a type or a length that is not taken; a private one | `key` |
| `exists`, `full` | in the list already; no room in the list | `key` |
| `not_found` | item, transfer, file, package or job | |
| `too_large` | file or preview | `max` |
| `no_space` | | `need`, `free` (bytes) |
| `bad_checksum` | the file is deleted, begin at 0 | |
| `incomplete` | END before the last byte | `offset` |
| `bad_file` | not a package, not a picture | |
| `wrong_arch` | | `arch` |
| `low_battery` | | `level`, `min` |
| `missing_dependency` | | `names` (array of text) |
| `has_dependants` | | `names` (array of text) |
| `not_removable` | | |
| `opkg` | opkg failed | `exit` (int), `log` (text, last 1024 bytes) |
| `interrupted` | the watch restarted during the job | |
| `io` | reading or writing on the watch | |
| `internal` | | |

A phone treats a code it does not know as `failed`.

## Session

### HELLO `0x01` → `0x81` (both services)

`{"v": 1}`: the highest version the phone knows. Reply, settings: `{"v": 1}`. Reply, files:

`{"v": 1, "max_package": int, "max_wallpaper": int, "free": int, "arch": [text], "screen": [width, height], "job": job?, "result": result?}`

- `screen` is `[0, 0]` when it is not known.
- `v` in the reply is the version of the session, the lower of the two.
- HELLO starts the session, replaces an earlier one and cancels its open requests; a transfer and a job go on. Before it everything else gets `hello`. Events come only in a session.
- The session ends on disconnect and when notifications are switched off.
- Over Bluetooth the watch serves one phone. Writes from another connected one are refused with `org.bluez.Error.NotPermitted`, unless the first one has written nothing
  for 30 s and has no transfer running. Beside it computers are served over streams, each in a session of its own with its own request ids.
- What there is once is shared: one transfer, one job, the settings. A transfer belongs to who began it, and only they get its ACKs. Whoever begins a file less than 10 s after another did something with theirs gets `busy`.
  PROGRESS and RESULT go to everybody in a session. The result that HELLO shows and RESULT_ACK ends is kept for the side that started the job, the phone or the computers.
- BlueZ sends a notification to every subscribed phone and tells the watch only when the last one unsubscribes. A phone drops what
  it did not ask for, and a phone that is not served switches notifications off.

## Settings

### SCHEMA `0x02` → `0x82`

`{}` → `{"pages": [{"id": text, "label": text, "fields": [field]}]}`

| Key of a field | Type | |
|---|---|---|
| `key` | text | |
| `type` | text | below |
| `label` | text | English; the phone translates the keys it knows |
| `value` | by type | now; `null`: not known |
| `def` | by type | default, where there is one |
| `ro` | bool | `true`: only shown |
| `avail` | bool | `false`: for the moment it cannot be set (it can come back without a new SCHEMA), `value` is `null` |
| `if` | text | key of a bool; the field has an effect only when it is `true` |
| `confirm` | bool | `true`: the phone asks before it sends it |

`ro`, `avail`, `if`, `confirm` are left out when they are `false`, `true`, none, `false`.

| `type` | Value | More keys |
|---|---|---|
| `bool` | bool | |
| `int` | int | `min`, `max`, `step`, `unit` (`%`, `s` or none) |
| `enum` | text, id of an option | `options`: `[{"id": text, "label": text}]` |
| `order` | array of option ids, none twice | `options`, `min`, `max` (count) |
| `text` | text, only with `ro` | |
| `item` | text, id of an item | `list` (see ITEMS) |
| `action` | map with the arguments | `args`: array of fields with `key`, `type` (also `text`, `secret`), `label`, `min`, `max`, `list`, `opt` (bool) |

In `args`, `min` and `max` of `text` and `secret` are lengths in bytes of UTF-8. `item` arguments name a `list`. A phone does not show a field of a type it does not know.

### SET `0x03` → `0x83`

`{"key": text, "value": any}` → `{"key": text, "value": any}`: the value now in effect, `null` for an action.
The reply comes when what is behind it has taken the value. An action that ends the connection (restart) is answered before it starts.
`language.locale` applies at once; whether it survives a restart is up to the watch, so a phone does not promise it.
`wifi.connect` and `wifi.hidden` are answered after 8 s at the latest, when connman may still be trying; `wifi.network` tells the rest.
SET of one key can change others: `quickpanel.fixed` and `quickpanel.slider`, `sound.volume` and `sound.mute`. They come as CHANGED.
Switching off the last toggle of the fixed row or one of the last two of the sliding row gives `failed`, as on the watch.

### CHANGED `0x40`

`{"key": text, "value": any}`: a value changed, by the watch or by SET. At most one per key in 200 ms, the last value counts.
`{"list": text}`: the items of a list changed. `{"schema": true}`: ask for SCHEMA again.
Only keys the phone has from SCHEMA. `ssh.address`, `ssh.hostkey` and `ssh.sessions` are as of the last SCHEMA. `time.now`, `date.now` and `about.uptime` are as of SCHEMA and send no CHANGED.

### ITEMS `0x04` → `0x84`

`{"list": text, "after": text?}` → `{"items": [item], "more": bool}`. `after` is the last id the phone has. At most 100 items per reply.

| List | Item |
|---|---|
| `faces` | `id`, `label`, `preview` (bool) |
| `wallpapers` | `id`, `label`, `preview` (bool), `user` (bool) |
| `zones` | `id` (`Europe/Warsaw`), `label` |
| `sshaccounts` | `id`, `label`: the accounts that have keys |
| `sshkeys` | `id`, `label`, `account`, `detail` (type, length and SHA-256 fingerprint), `fixed` (bool): `true` when it cannot be removed |
| `networks` | `id`, `label`, `state` (`connected`, `saved`, `available`), `strength` (0-100), `secure` (bool), `autoconnect` (bool) |

Ids of `wallpapers` are `system/<file>` and `user/<file>`. To the phone ids are opaque; they are at most 128 bytes. Asking for `networks` from the start also starts a scan, at most every 20 s; the end of it comes as CHANGED.

### PREVIEW `0x05` → `0x85`

`{"list": "faces" | "wallpapers", "id": text}` → `{"id": text, "mime": text, "data": bytes}`. A picture above 59000 bytes: `too_large`.
The phone asks for one preview at a time.

### Keys

| Page | Keys |
|---|---|
| `display` | `display.brightness` int, `display.auto_brightness` bool, `display.aod` bool, `display.burn_in` enum (`off`, `low`, `medium`, `high`), `display.tilt_to_wake` bool, `display.tap_to_wake` bool |
| `nightstand` | `nightstand.enabled` bool, `nightstand.aod` bool, `nightstand.brightness` int, `nightstand.delay` int, `nightstand.custom_face` bool, `nightstand.face` item `faces` |
| `quickpanel` | `quickpanel.fixed` order, `quickpanel.slider` order, `quickpanel.on.<toggle>` bool, `quickpanel.battery_bottom` bool, `quickpanel.battery_animation` bool, `quickpanel.battery_colored` bool, `quickpanel.particles` enum (`diamonds`, `bubbles`, `logos`, `flashes`) |
| `sound` | `sound.volume` int, `sound.mute` bool |
| `wallpaper` | `wallpaper.current` item `wallpapers` |
| `face` | `face.current` item `faces` |
| `launcher` | `launcher.layout` enum |
| `time` | `time.now` text, `time.set` action `hour`, `minute` |
| `date` | `date.now` text, `date.set` action `year`, `month`, `day` |
| `units` | `units.h12` bool, `units.fahrenheit` bool |
| `language` | `language.locale` enum |
| `timezone` | `timezone.name` item `zones` |
| `bluetooth` | `bluetooth.powered` bool ro, `bluetooth.connected` bool ro |
| `wifi` | `wifi.powered` bool, `wifi.network` text ro, `wifi.connect` action `id`, `pass` (opt), `wifi.disconnect` action, `wifi.forget` action `id`, `wifi.autoconnect` action `id`, `on`, `wifi.hidden` action `ssid`, `pass` (opt) |
| `usb` | `usb.mode` enum (`charging_only`, `developer_mode`, `adb_mode`) |
| `ssh` | `ssh.enabled` bool `confirm`, `ssh.password` bool `confirm`, `ssh.password_set` bool ro, `ssh.set_password` action `pass`, `again`, `ssh.remove_password` action `confirm`, `ssh.add` action `account`, `key`, `name` (opt), `ssh.remove` action `id` `confirm`, `ssh.hostkey` text ro, `ssh.address` text ro, `ssh.sessions` text ro |
| `power` | `power.reboot`, `power.off`, `power.bootloader`: actions with `confirm` |
| `about` | `about.build`, `about.codename`, `about.hostname`, `about.os`, `about.version`, `about.serial`, `about.kernel`, `about.qt`, `about.screen`, `about.uptime`: text ro |

`<toggle>`: `lockButton`, `settingsButton`, `brightnessToggle`, `bluetoothToggle`, `hapticsToggle`, `wifiToggle`, `soundToggle`, `cinemaToggle`, `aodToggle`,
`powerOffToggle`, `rebootToggle`, `musicButton`, `flashlightButton`; the same are the options of both orders.
A page or a field the watch does not have, or that has nothing behind it now, is left out. Other keys than in SCHEMA do not exist: the phone never gives a path, a `dconf` key or a command.

### SSH

- `ssh.enabled` off ends the open connections, `ssh.sessions` of them. A command without a terminal goes on by itself.
- `ssh.password` is login with the password of the user of the watch. With `ssh.password_set` `false` it is login without a password,
  for everybody who reaches the watch, and that user can become root: the phone says so before it sends it. Keys go on working, root has no password login.
- `ssh.remove_password` switches `ssh.password` off.
- `pass` is 8 to 64 printable ASCII characters without a blank at either end. Secrets come in SET only: no reply, event or list has them.
- `key` is one line of a public key, the type first. A phone does not send a private one.
- The watch shows a notification for every change that comes from a phone.

## Files

One transfer at a time.

### BEGIN `0x10` → `0x90`

`{"kind": "package" | "wallpaper", "name": text, "size": int, "sha256": bytes(32)}` →
`{"transfer": int, "offset": int, "window": int, "ack": int}`

- `name` (at most 128 bytes) is for people only; the watch builds no path from it.
- `size` is 1 to the limit of the kind. The watch checks it and the free space first.
- A transfer number ends with the daemon: STATUS gives `not_found`, after the new HELLO, and BEGIN goes on.
- The same `kind`, `size` and `sha256` as an unfinished file continue it at `offset`, also after a restart of the daemon. If the whole file is already there, `offset` is `size` and END follows.
  That also holds for a package after END and for a wallpaper that is saved already; END then answers as before and saves nothing twice.
- Another unfinished file is deleted, unless a transfer of it runs (data in the last 10 s): `busy`.
- `transfer` (u32, not 0) is new in every reply. `window`: the most bytes beyond the last ACK. `ack`: the distance of ACKs.

### Data (characteristic `00003003`)

`transfer` (u32), `offset` (u32), 1 or more bytes; at most 504 with the largest chunk.

The watch takes only the bytes at the offset it waits for. Data of another transfer, below that offset or beyond `size` are dropped.

### ACK `0x41`

`{"transfer": int, "offset": int, "gap": bool?}`: everything below `offset` is there. Sent

- every `ack` bytes and at the last byte;
- with `gap: true`, once, when data above `offset` come; again when the gap is still there after 1 s;
- when data below `offset` come, at most once per second.

The phone sends at most `window` bytes beyond the last ACK. After `gap`, or 2 s without progress with bytes open, it goes on from the last `offset` (STATUS before that is allowed);
after 5 such attempts in a row without progress it gives up the transfer.

### STATUS `0x11` → `0x91`

`{"transfer": int}` → `{"transfer": int, "offset": int}`. For a phone that lost an ACK. `not_found`: BEGIN again.

### END `0x12` → `0x92`

`{"transfer": int}` → package: `{}`, wallpaper: `{"id": text}`. Checks size and SHA-256.

- A package waits for INSTALL; it is deleted after the job, with the next BEGIN of another file, or after 10 minutes.
- A wallpaper (JPEG or PNG) is saved in the wallpaper folder of the user; `id` is its id in the list `wallpapers`, to be set with SET `wallpaper.current`.

### ABORT `0x13` → `0x93`

`{"transfer": int}` → `{}`, also for a transfer that is gone. Deletes the file.

### While a file is sent

- The phone keeps at most 4 data chunks in the queue of its BLE manager and adds the next one when one is done, so that a notification, media or settings
  message waits for 4 chunks at most. Data are not sent as one split request.
- The phone asks for `requestHighPriority(true)` before the first data and `false` after END, ABORT or giving up.
- An unfinished file is kept for 10 minutes without a phone, then deleted.

## Packages

### LIST `0x20` → `0xA0`

`{"after": text?}` → `{"packages": [{"name": text, "version": text, "title": text, "icon": text?, "size": int, "removable": bool}], "more": bool}`

Packages with a `.desktop` file, sorted by `name`; `after` is the last name the phone has. `title` and `icon` are from the `.desktop` file, `size` is the installed size in bytes, 0 when not known. At most 40 per reply.

### INSTALL `0x21` → `0xA1`

`{"sha256": bytes(32)}` of a file after END → `{"job": int}`

Before it: is it a package, architecture, free space, battery, dependencies. These come as ERROR. What shows only in the stage `check`, like the space of the unpacked
files, comes as `error` of RESULT (`no_space`, `bad_file`). INSTALL of the installed version installs it again.

### REMOVE `0x22` → `0xA2`

`{"name": text}` → `{"job": int}`. `has_dependants`, `not_removable`, `not_found` come as ERROR. Nothing is forced.

### PROGRESS `0x42`

job: `{"job": int, "op": "install" | "remove", "name": text, "stage": "check" | "unpack" | "configure" | "remove", "percent": int?}`

### RESULT `0x43`

result: `{"job": int, "op": text, "name": text, "version": text?, "ok": bool, "error": {"code": text, ...}?}`; `error` is the body of an ERROR, with `ok: false`.

One job at a time. A lost connection does not stop it. The last result is kept, also over a restart, until RESULT_ACK or the next job. HELLO shows the running job as `job` and
the kept result as `result`.

### RESULT_ACK `0x23` → `0xA3`

`{"job": int}` → `{}`. A job that is not the kept one: `{}` as well.

## Stream transport

Over a connection that carries bytes in both directions. Everything above holds, with the values of the characteristics in packets:

    packet:   service (u8), channel (u8), length (u16), value

| | |
|---|---|
| service | 0 bridge, 1 settings, 2 files |
| channel | 1 request, 2 response, 3 file data (files only) |
| length | 1 to 512 |

- The MTU is 515, so that a chunk has at most 512 bytes.
- The services of the connection are there from its start, as after `StartNotify`. Its end is the disconnect.
- A packet that is not one of these ends the connection.
- The watch does not drop responses: it stops reading requests until the responses that wait are read.
- `window` and `ack` of BEGIN are larger than over Bluetooth.

### Bridge

The command that SSH runs for a computer. Its first packet is of the bridge, channel 2: CBOR `{"bridge": 1, "services": [1, 2]}`, the services that are there.
Then it passes packets on in both directions and looks at nothing but their headers. A computer sends no packets to service 0.
It ends when a service closes, after 10 minutes without a packet, and with the connection.

The page `ssh` is not in the SCHEMA of a computer, and its keys and lists are unknown there.

## Limits

| | |
|---|---|
| chunk | 512 bytes |
| body to the watch / to the phone | 4096 / 60000 bytes |
| open requests per service | 4 |
| package / wallpaper | 64 MiB / 8 MiB |
| window / ACK distance | 16384 / 4096 bytes, over a stream 65536 / 16384 |
| battery for INSTALL and REMOVE | 15 %, or on the charger |
| reply | 10 s, END 20 s |
| unfinished message | 10 s |
| unfinished file, package not installed | 10 minutes |

## Versions

A phone and a watch of different minor versions work together: new keys, codes, lists, field types, requests and events may be added.
Anything else raises the major version, the number in HELLO. Changes are agreed with the users of this file and listed here.

- 1.0: first version.
- 1.0, clarified: END can be repeated, `job` of `busy`, ids of wallpapers, `min` of `order`, what SET of one key does to others, keys without CHANGED, ABORT of a transfer that is gone, scans, two phones, what INSTALL checks when.
- 1.1: page `ssh`, lists `sshaccounts` and `sshkeys`, codes `bad_key`, `weak_key`, `private_key`, `exists`, `full`.
- 1.2: stream transport; sessions beside that of the phone.

## Test vectors

[`test/vectors/`](../test/vectors): `vectors.json` from `make-vectors.py`. `messages` go both ways between the parts and the bytes, with the chunks for an MTU;
`bodies_bad` and `streams` are what a receiver has to refuse and to survive; `data` are values of the file data characteristic, `packets` what comes out of a stream.
