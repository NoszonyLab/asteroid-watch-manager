#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""vectors.json as C tables: make-cases.py vectors.json > cases.h"""
import json
import sys

v = json.load(open(sys.argv[1], encoding="utf-8"))


def text(s):
    return '"' + "".join(chr(b) if 32 <= b < 127 and b not in b'"\\?' else f"\\{b:03o}" for b in s.encode()) + '"'


def put(value):
    """C statements that write a body"""
    if value is None:
        return ["wm_put_null(w);"]
    if isinstance(value, bool):
        return [f"wm_put_bool(w, {str(value).lower()});"]
    if isinstance(value, int):
        return [f"wm_put_int(w, {'INT64_MIN' if value == -2 ** 63 else f'INT64_C({value})'});"]
    if isinstance(value, str):
        return [f"wm_put_text(w, {text(value)});"]
    if isinstance(value, list):
        return [f"wm_put_array(w, {len(value)});"] + [s for x in value for s in put(x)]
    if set(value) == {"$hex"}:
        data = bytes.fromhex(value["$hex"])
        return [f"put_hex(w, \"{data.hex()}\");"]
    return [f"wm_put_map(w, {len(value)});"] + [s for k, x in value.items() for s in put(k) + put(x)]


print("/* generated */")
for i, m in enumerate(v["messages"]):
    print(f"static void body_{i}(struct wm_writer *w) {{\n    " + "\n    ".join(put(m["body"])) + "\n}")
print("static const struct { const char *name; unsigned type, id, mtu; const char *message; const char *chunks[256]; void (*body)(struct wm_writer *); } messages[] = {")
for i, m in enumerate(v["messages"]):
    print(f'{{ {text(m["name"])}, {m["type"]}, {m["id"]}, {m["mtu"]}, "{m["message"]}", {{ {", ".join(chr(34) + c + chr(34) for c in m["chunks"])} }}, body_{i} }},')
print("};\nstatic const struct { const char *name, *cbor; bool ok; } bodies[] = {")
for ok, key in ((1, "bodies_ok"), (0, "bodies_bad")):
    for b in v[key]:
        print(f'{{ {text(b["name"])}, "{b["cbor"]}", {"true" if ok else "false"} }},')
print("};\nstatic const struct { const char *name; size_t limit; int nchunks, nmessages; const char *chunks[256]; struct { unsigned type, id; const char *body; } messages[4]; } streams[] = {")
for s in v["streams"]:
    print(f'{{ {text(s["name"])}, {s["limit"]}, {len(s["chunks"])}, {len(s["messages"])}, {{ {", ".join(chr(34) + c + chr(34) for c in s["chunks"])} }}, '
          f'{{ {", ".join("{ %d, %d, %s }" % (m["type"], m["id"], chr(34) + m["body"] + chr(34)) for m in s["messages"]) or "{ 0, 0, 0 }"} }} }},')
print("};\nstatic const struct { uint32_t transfer, offset; const char *bytes, *value; } datas[] = {")
for d in v["data"]:
    print(f'{{ {d["transfer"]}u, {d["offset"]}u, "{d["bytes"]}", "{d["value"]}" }},')
print("};\nstatic const struct { const char *name, *bytes; bool refused; int npackets; struct { unsigned service, channel; const char *value; } packets[4]; } packets[] = {")
for p in v["packets"]:
    print(f'{{ {text(p["name"])}, "{p["bytes"]}", {"true" if p["refused"] else "false"}, {len(p["packets"])}, '
          f'{{ {", ".join("{ %d, %d, %s }" % (q["service"], q["channel"], chr(34) + q["value"] + chr(34)) for q in p["packets"]) or "{ 0, 0, 0 }"} }} }},')
print("};")
