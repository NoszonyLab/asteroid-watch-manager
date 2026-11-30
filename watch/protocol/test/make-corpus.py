#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Seeds for the fuzzer: make-corpus.py vectors.json directory"""
import json
import pathlib
import sys

v = json.load(open(sys.argv[1], encoding="utf-8"))
out = pathlib.Path(sys.argv[2])
out.mkdir(parents=True, exist_ok=True)
seeds = [b"".join(len(c := bytes.fromhex(h)).to_bytes(2, "little") + b"\0" + c for h in m["chunks"]) for m in v["messages"] + v["streams"]]
seeds += [bytes.fromhex(b["cbor"]) for b in v["bodies_ok"] + v["bodies_bad"]] + [bytes.fromhex(m["message"])[5:] for m in v["messages"]]
seeds += [bytes.fromhex(p["bytes"]) for p in v["packets"]]
for i, seed in enumerate(seeds):
    (out / f"{i:03}").write_bytes(seed)
