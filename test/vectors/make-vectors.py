#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes vectors.json. Needs only the standard library, and nothing of the code under test."""
import hashlib
import json
import pathlib
import struct

FIRST = 0x80


def head(major, value):
    if value < 24:
        return bytes([major << 5 | value])
    for info, size in ((24, 1), (25, 2), (26, 4), (27, 8)):
        if value < 1 << 8 * size:
            return bytes([major << 5 | info]) + value.to_bytes(size, "big")
    raise ValueError(value)


def cbor(value):
    if value is None:
        return b"\xf6"
    if value is True:
        return b"\xf5"
    if value is False:
        return b"\xf4"
    if isinstance(value, int):
        return head(0, value) if value >= 0 else head(1, -1 - value)
    if isinstance(value, bytes):
        return head(2, len(value)) + value
    if isinstance(value, str):
        data = value.encode()
        return head(3, len(data)) + data
    if isinstance(value, list):
        return head(4, len(value)) + b"".join(map(cbor, value))
    return head(5, len(value)) + b"".join(cbor(k) + cbor(v) for k, v in value.items())


def plain(value):
    """Byte strings as {"$hex": ...}, so that a body fits in JSON"""
    if isinstance(value, bytes):
        return {"$hex": value.hex()}
    if isinstance(value, list):
        return [plain(v) for v in value]
    if isinstance(value, dict):
        return {k: plain(v) for k, v in value.items()}
    return value


def message(kind, ident, body):
    return struct.pack("<HBH", len(body), kind, ident) + body


def chunks(data, mtu):
    room = min(mtu - 3, 512) - 1
    parts = [data[i:i + room] for i in range(0, len(data), room)]
    return [bytes([(FIRST if i == 0 else 0) | i % 128]) + part for i, part in enumerate(parts)]


SHA = hashlib.sha256(b"example").digest()
JOB = {"job": 7, "op": "install", "name": "asteroid-ride"}
MESSAGES = [
    ("settings", "to_watch", "hello", 0x01, 1, {"v": 1}),
    ("settings", "to_phone", "hello reply", 0x81, 1, {"v": 1}),
    ("settings", "to_watch", "schema", 0x02, 2, {}),
    ("settings", "to_phone", "schema reply", 0x82, 2, {"pages": [
        {"id": "display", "label": "Display", "fields": [
            {"key": "display.brightness", "type": "int", "label": "Brightness", "value": 60,
             "min": 0, "max": 100, "step": 10, "unit": "%"},
            {"key": "display.burn_in", "type": "enum", "label": "Burn-in protection", "value": "medium", "def": "high",
             "options": [{"id": "off", "label": "Off"}, {"id": "low", "label": "Low"},
                         {"id": "medium", "label": "Medium"}, {"id": "high", "label": "High"}]}]},
        {"id": "quickpanel", "label": "Quick panel", "fields": [
            {"key": "quickpanel.fixed", "type": "order", "label": "Fixed row", "value": ["lockButton", "settingsButton"],
             "max": 2, "options": [{"id": "lockButton", "label": "Lock"}, {"id": "settingsButton", "label": "Settings"}]}]},
        {"id": "wifi", "label": "Wi-Fi", "fields": [
            {"key": "wifi.hidden", "type": "action", "label": "Add a hidden network", "value": None, "args": [
                {"key": "ssid", "type": "text", "label": "Name", "min": 1, "max": 32},
                {"key": "pass", "type": "secret", "label": "Password", "min": 8, "max": 63, "opt": True}]}]},
        {"id": "about", "label": "About", "fields": [
            {"key": "about.kernel", "type": "text", "label": "Kernel", "value": "4.19", "ro": True},
            {"key": "about.serial", "type": "text", "label": "Serial number", "value": None, "ro": True, "avail": False}]}]}),
    ("settings", "to_watch", "set bool", 0x03, 3, {"key": "display.aod", "value": False}),
    ("settings", "to_phone", "set bool reply", 0x83, 3, {"key": "display.aod", "value": False}),
    ("settings", "to_watch", "set int", 0x03, 65535, {"key": "display.brightness", "value": 100}),
    ("settings", "to_watch", "set order", 0x03, 4, {"key": "quickpanel.fixed", "value": ["lockButton", "musicButton"]}),
    ("settings", "to_watch", "set action", 0x03, 5, {"key": "time.set", "value": {"hour": 23, "minute": 59}}),
    ("settings", "to_phone", "set action reply", 0x83, 5, {"key": "time.set", "value": None}),
    ("settings", "to_phone", "error", 0xFF, 6, {"code": "unknown_key", "key": "display.nothing"}),
    ("settings", "to_phone", "changed", 0x40, 0, {"key": "timezone.name", "value": "Europe/Warsaw"}),
    ("settings", "to_phone", "changed list", 0x40, 0, {"list": "faces"}),
    ("settings", "to_watch", "items", 0x04, 7, {"list": "faces"}),
    ("settings", "to_watch", "items after", 0x04, 8, {"list": "zones", "after": "Europe/Vilnius"}),
    ("settings", "to_phone", "items reply", 0x84, 7, {"items": [
        {"id": "000-default-digital", "label": "Default Digital", "preview": True},
        {"id": "zażółć", "label": "Zażółć gęślą jaźń", "preview": False}], "more": False}),
    ("settings", "to_watch", "preview", 0x05, 9, {"list": "faces", "id": "000-default-digital"}),
    ("settings", "to_phone", "preview reply", 0x85, 9, {"id": "000-default-digital", "mime": "image/webp",
                                                         "data": bytes(i * 7 & 255 for i in range(4770))}),
    ("settings", "to_phone", "items reply, sshkeys", 0x84, 10, {"items": [
        {"id": "root/SHA256:47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU", "label": "me@here", "account": "root",
         "detail": "ssh-ed25519 256 SHA256:47DEQpj8HBSa+/TImW+5JCeuQeRkm5NMpJWZG3hSuFU", "fixed": True}], "more": False}),
    ("settings", "to_watch", "set password", 0x03, 11, {"key": "ssh.set_password", "value": {"pass": "correct horse", "again": "correct horse"}}),
    ("settings", "to_phone", "set password reply", 0x83, 11, {"key": "ssh.set_password", "value": None}),
    ("settings", "to_phone", "weak key", 0xFF, 12, {"code": "weak_key", "key": "ssh.add"}),
    ("files", "to_watch", "hello", 0x01, 1, {"v": 1}),
    ("files", "to_phone", "hello reply with a result", 0x81, 1, {
        "v": 1, "max_package": 64 << 20, "max_wallpaper": 8 << 20, "free": 171 * 10 ** 6,
        "arch": ["all", "armv7vehf-neon", "fresh"], "screen": [450, 450],
        "result": {**JOB, "version": "0.1.0", "ok": True}}),
    ("files", "to_watch", "begin", 0x10, 2, {"kind": "package", "name": "asteroid-ride_0.1.0_armv7vehf-neon.ipk",
                                             "size": 325000, "sha256": SHA}),
    ("files", "to_phone", "begin reply", 0x90, 2, {"transfer": 1, "offset": 0, "window": 16384, "ack": 4096}),
    ("files", "to_phone", "begin reply, resumed", 0x90, 2, {"transfer": 0xFFFFFFFF, "offset": 81920, "window": 16384, "ack": 4096}),
    ("files", "to_phone", "ack", 0x41, 0, {"transfer": 1, "offset": 4096}),
    ("files", "to_phone", "ack, gap", 0x41, 0, {"transfer": 1, "offset": 8000, "gap": True}),
    ("files", "to_watch", "status", 0x11, 3, {"transfer": 1}),
    ("files", "to_phone", "status reply", 0x91, 3, {"transfer": 1, "offset": 65536}),
    ("files", "to_watch", "end", 0x12, 4, {"transfer": 1}),
    ("files", "to_phone", "end reply, package", 0x92, 4, {}),
    ("files", "to_phone", "end reply, wallpaper", 0x92, 4, {"id": "user/holiday.jpg"}),
    ("files", "to_phone", "bad checksum", 0xFF, 4, {"code": "bad_checksum"}),
    ("files", "to_watch", "abort", 0x13, 5, {"transfer": 1}),
    ("files", "to_phone", "abort reply", 0x93, 5, {}),
    ("files", "to_watch", "list", 0x20, 6, {}),
    ("files", "to_phone", "list reply", 0xA0, 6, {"packages": [
        {"name": "asteroid-ride", "version": "0.1.0", "title": "Ride", "icon": "ios-bicycle", "size": 912345,
         "removable": True}], "more": False}),
    ("files", "to_watch", "install", 0x21, 7, {"sha256": SHA}),
    ("files", "to_phone", "install reply", 0xA1, 7, {"job": 7}),
    ("files", "to_phone", "progress", 0x42, 0, {**JOB, "stage": "unpack", "percent": 40}),
    ("files", "to_phone", "result", 0x43, 0, {**JOB, "version": "0.1.0", "ok": True}),
    ("files", "to_phone", "result, failed", 0x43, 0, {**JOB, "ok": False, "error": {"code": "opkg", "exit": 255, "log": "x\n"}}),
    ("files", "to_watch", "result ack", 0x23, 8, {"job": 7}),
    ("files", "to_phone", "result ack reply", 0xA3, 8, {}),
    ("files", "to_watch", "remove", 0x22, 9, {"name": "asteroid-ride"}),
    ("files", "to_phone", "has dependants", 0xFF, 9, {"code": "has_dependants", "names": ["asteroid-ride-maps"]}),
    ("any", "both", "integers", 0x3F, 1, {"a": [0, 23, 24, 255, 256, 65535, 65536, 2 ** 32 - 1, 2 ** 32, 2 ** 63 - 1],
                                          "b": [-1, -24, -25, -256, -257, -65536, -65537, -2 ** 32, -2 ** 32 - 1, -2 ** 63]}),
    ("any", "both", "deepest", 0x3F, 1, {"a": [[[[[[[]]]]]]]}),
]

BODIES_BAD = [
    ("empty", ""), ("not a map", "01"), ("array", "80"), ("trailing byte", "a000"), ("torn head", "b9"),
    ("torn key", "a16261"), ("missing value", "a16161"), ("integer key", "a10102"), ("same key twice", "a2616101616102"),
    ("indefinite map", "bfff"), ("indefinite text", "a161617f6162ff"), ("indefinite bytes", "a161615f4101ff"),
    ("indefinite array", "a161619fff"), ("tag", "a16161c001"), ("half", "a16161f93c00"), ("float", "a16161fa3f800000"),
    ("double", "a16161fb3ff0000000000000"), ("undefined", "a16161f7"), ("simple", "a16161f0"), ("simple, one byte", "a16161f820"),
    ("false in two bytes", "a16161f814"), ("break", "a16161ff"), ("reserved length", "a161611c"),
    ("bad UTF-8", "a1616161ff"), ("overlong UTF-8", "a1616162c080"), ("surrogate", "a1616163eda080"), ("above U+10FFFF", "a1616164f4908080"),
    ("NUL in text", "a161616100"), ("2^63", "a161611b8000000000000000"), ("-2^63-1", "a161613b8000000000000000"),
    ("text longer than the body", "a161617affffffff"), ("bytes longer than 2^63", "a161615bffffffffffffffff"),
    ("array longer than the body", "a161619affffffff"), ("map longer than the body", "bbffffffffffffffff"),
    ("too deep", cbor({"a": [[[[[[[[]]]]]]]]}).hex()),
]
BODIES_OK = [("long head", "a161611b0000000000000001", {"a": 1}), ("long text head", "b900017800f6", {"": None}),
             ("long map head", "bb00000000000000016161f5", {"a": True})]


def streams():
    body = cbor({"key": "wallpaper.current", "value": "user/a-name-that-takes-some-more-chunks.jpg"})
    whole = message(0x03, 9, body)
    cut = chunks(whole, 23)
    ok = [{"type": 3, "id": 9, "body": body.hex()}]
    big = message(0x03, 9, b"")[2:]
    many = message(0x3F, 1, b"\0" * 4096)
    return [
        ("in order", cut, ok),
        ("second message interrupts the first", cut[:2] + cut, ok),
        ("lost chunk", cut[:1] + cut[2:], []),
        ("lost chunk, then whole", cut[:1] + cut[2:] + cut, ok),
        ("chunk twice", cut[:2] + cut[1:], []),
        ("no first chunk", cut[1:] + cut, ok),
        ("too many bytes", [bytes([FIRST]) + whole + b"x"], []),
        ("too many bytes in the last chunk", cut[:-1] + [cut[-1] + b"x"], []),
        ("empty value", [b""] + cut, ok),
        ("control only", [bytes([FIRST])] + cut, ok),
        ("empty chunk inside", cut[:1] + [b"\x01"] + cut[1:], []),
        ("torn header", [bytes([FIRST]) + whole[:4], b"\x01" + whole[4:]], []),
        ("first chunk with a number", [bytes([FIRST | 1]) + whole], []),
        ("body above 4096", [bytes([FIRST]) + struct.pack("<H", 4097) + big], []),
        ("id 0", chunks(message(0x01, 0, cbor({"v": 1})), 517), []),
        ("no body", chunks(message(0x3F, 1, b""), 517), [{"type": 0x3F, "id": 1, "body": ""}]),
        ("chunk numbers wrap", chunks(many, 23), [{"type": 0x3F, "id": 1, "body": "00" * 4096}]),
    ]


def packet(service, channel, value):
    return struct.pack("<BBH", service, channel, len(value)) + value


# Service, channel and value of the packets that come out before the stream ends or is refused
def packets():
    hello = chunks(message(0x01, 1, cbor({"v": 1})), 515)[0]
    data = struct.pack("<II", 1, 0) + b"x" * 504
    greeting = cbor({"bridge": 1, "services": [1, 2]})
    both = [(1, 1, hello), (2, 3, data)]
    raw = b"".join(packet(*p) for p in both)
    return [
        ("greeting", packet(0, 2, greeting), [(0, 2, greeting)], True),
        ("two", raw, both, True),
        ("longest", packet(2, 3, data), both[1:], True),
        ("shortest", packet(1, 2, b"a"), [(1, 2, b"a")], True),
        ("torn header", raw + b"\x01\x01\x05", both, True),
        ("torn value", raw[:-1], both[:1], True),
        ("no value", raw + packet(1, 1, b"") + raw, both, False),
        ("value above 512", packet(1, 1, b"x" * 513), [], False),
        ("service 3", raw + packet(3, 1, b"a"), both, False),
        ("channel 0", packet(1, 0, b"a"), [], False),
        ("channel 4", packet(1, 4, b"a"), [], False),
        ("data of the settings", packet(1, 3, b"a"), [], False),
        ("data of the bridge", packet(0, 3, b"a"), [], False),
        ("text", b"Last login: today\r\n", [], False),
    ]


def main():
    out = {"version": "1.2", "messages": [], "bodies_ok": [], "bodies_bad": [], "streams": [], "data": [], "packets": []}
    for service, direction, name, kind, ident, body in MESSAGES:
        data = message(kind, ident, cbor(body))
        for mtu in (23, 517) if len(data) < 600 else (517,):
            out["messages"].append({"service": service, "direction": direction, "name": name, "type": kind, "id": ident, "mtu": mtu,
                                    "body": plain(body), "message": data.hex(), "chunks": [c.hex() for c in chunks(data, mtu)]})
    out["bodies_ok"] = [{"name": n, "cbor": h, "body": b} for n, h, b in BODIES_OK]
    out["bodies_bad"] = [{"name": n, "cbor": h} for n, h in BODIES_BAD]
    out["streams"] = [{"name": n, "limit": 4096, "to": "watch", "chunks": [c.hex() for c in cs], "messages": ms} for n, cs, ms in streams()]
    for transfer, offset, data in ((1, 0, bytes(range(16))), (0xFFFFFFFF, 324000, b"\xff" * 504)):
        out["data"].append({"transfer": transfer, "offset": offset, "bytes": data.hex(),
                            "value": (struct.pack("<II", transfer, offset) + data).hex()})
    for name, stream, read, whole in packets():
        out["packets"].append({"name": name, "bytes": stream.hex(), "refused": not whole,
                               "packets": [{"service": s, "channel": c, "value": v.hex()} for s, c, v in read]})
    text = json.dumps(out, indent=1, ensure_ascii=False) + "\n"
    pathlib.Path(__file__).with_name("vectors.json").write_text(text, encoding="utf-8")


main()
