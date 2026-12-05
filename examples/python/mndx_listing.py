#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-3-Clause
# Copyright (c) 2026 Fernando Sahmkow
"""Write a StarCraft II MNDX file listing from a decoded root and its ENCODING table.

Offline: no CASC install and no CDN access. One JSON object per line, one line per distinct
full name (nested packages share a name), in the format stormex / CascLib listings use:

    {"CKey":"<HEX32>","EKey":"<HEX32>","Fullname":"<original case, '\\\\' separators>","ContentSize":<int>}

Usage:
    python mndx_listing.py ROOT_FILE ENCODING_BLTE_FILE OUT.jsonl

ROOT_FILE is the BLTE-decoded MNDX root; ENCODING_BLTE_FILE is the BLTE-encoded ENCODING table
(pass an empty file to skip EKeys, which are then all zero).
"""
import json
import sys

import whiteout as w


def hex_upper(v) -> str:
    # get_c_key()/get_e_key() return a VectorU8; bytes() copies it out.
    return bytes(v).hex().upper()


def main(argv) -> int:
    if len(argv) != 4:
        print(__doc__)
        return 2
    root_path, encoding_path, out_path = argv[1:]
    with open(root_path, "rb") as f:
        root = f.read()
    with open(encoding_path, "rb") as f:
        encoding = f.read()

    catalog = w.casc.MndxCatalog.open(root, encoding)
    if catalog is None:
        print("could not parse the root / encoding table", file=sys.stderr)
        return 1

    records = catalog.records()
    names = catalog.original_names()
    seen = set()
    written = 0
    with open(out_path, "w", encoding="utf-8", newline="\n") as out:
        for rec, name in zip(records, names):
            # Records of nested packages share one name (same CKey, EKey and size).
            key = name.lower()
            if key in seen:
                continue
            seen.add(key)
            line = {
                "CKey": hex_upper(rec.get_c_key()),
                "EKey": hex_upper(rec.get_e_key()),
                "Fullname": name.replace("/", "\\"),
                "ContentSize": rec.size,
            }
            out.write(json.dumps(line, separators=(",", ":"), ensure_ascii=False))
            out.write("\n")
            written += 1
    print(f"{written} names from {len(records)} records", file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
