#!/usr/bin/env python3
"""
ctr-font12 BDF -> FNT12 binary baker (pure Python 3 standard library).

Supports:
  1. Baking from one or more local BDF files (--bdf a.bdf b.bdf; later files override earlier glyphs)
  2. Downloading Fusion Pixel Font 12px BDF release automatically (--download-fusion-pixel)
  3. Optional subsetting via a UTF-8 charset file (--charset build/charset.txt, e.g. from ctr-i18n --emit-charset)

Copyright (c) 2026 unfly93
SPDX-License-Identifier: MIT
"""

import argparse
import io
import json
import os
import struct
import sys
import urllib.request
import zipfile
from typing import Dict, Iterable, List, Optional, Set, Tuple

API_URL = "https://api.github.com/repos/TakWolf/fusion-pixel-font/releases/latest"


def parse_bdf_bytes(raw_bytes: bytes, glyphs: Dict[int, Tuple[int, List[int]]]) -> int:
    lines = raw_bytes.decode("utf-8", errors="ignore").splitlines()
    ascent = 10
    in_char = False
    in_bitmap = False
    codepoint = -1
    dwidth = 12
    bbw = bbh = bbxoff = bbyoff = 0
    hex_rows: List[str] = []
    parsed = 0

    for line in lines:
        s = line.strip()
        if not s:
            continue
        if s.startswith("FONT_ASCENT "):
            ascent = int(s.split()[1])
        elif s.startswith("STARTCHAR "):
            in_char = True
            in_bitmap = False
            codepoint = -1
            dwidth = 12
            bbw = bbh = bbxoff = bbyoff = 0
            hex_rows = []
        elif in_char:
            if s.startswith("ENCODING "):
                codepoint = int(s.split()[1])
            elif s.startswith("DWIDTH "):
                dwidth = int(s.split()[1])
            elif s.startswith("BBX "):
                parts = s.split()
                bbw, bbh, bbxoff, bbyoff = (
                    int(parts[1]),
                    int(parts[2]),
                    int(parts[3]),
                    int(parts[4]),
                )
            elif s == "BITMAP":
                in_bitmap = True
            elif s == "ENDCHAR":
                if 0 <= codepoint <= 0x10FFFF:
                    adv = 6 if dwidth <= 7 else 12
                    rows = [0] * 12
                    top_y = ascent - (bbyoff + bbh)
                    for r_idx, hline in enumerate(hex_rows[:bbh]):
                        dst_y = top_y + r_idx
                        if 0 <= dst_y < 12 and hline:
                            val = int(hline, 16)
                            total_bits = len(hline) * 4
                            row_mask = 0
                            for c_idx in range(bbw):
                                if (val >> (total_bits - 1 - c_idx)) & 1:
                                    dst_x = bbxoff + c_idx
                                    if 0 <= dst_x < 12:
                                        row_mask |= 1 << (15 - dst_x)
                            rows[dst_y] = row_mask
                    glyphs[codepoint] = (adv, rows)
                    parsed += 1
                in_char = False
                in_bitmap = False
            elif in_bitmap:
                hex_rows.append(s)

    return parsed


def load_charset_file(path: str) -> Set[int]:
    with open(path, "r", encoding="utf-8-sig") as fp:
        text = fp.read()
    # Always include printable ASCII 0x20..0x7E
    cps = set(range(0x20, 0x7F))
    for ch in text:
        cp = ord(ch)
        if cp >= 0x20:
            cps.add(cp)
    return cps


def find_fusion_pixel_zip_url() -> Tuple[str, str]:
    req = urllib.request.Request(API_URL, headers={"User-Agent": "ctr-font12-baker"})
    with urllib.request.urlopen(req, timeout=30) as resp:
        data = json.loads(resp.read().decode("utf-8"))
    assets = data.get("assets", [])
    for a in assets:
        name = a.get("name", "").lower()
        if "12px" in name and "monospaced" in name and "bdf" in name and name.endswith(".zip"):
            return a["browser_download_url"], a["name"]
    for a in assets:
        name = a.get("name", "").lower()
        if "12px" in name and "bdf" in name and name.endswith(".zip"):
            return a["browser_download_url"], a["name"]
    raise RuntimeError("Could not find 12px BDF zip in Fusion Pixel latest release")


def load_fusion_pixel_glyphs(
    glyphs: Dict[int, Tuple[int, List[int]]],
    variant: str = "zh_hans",
) -> None:
    url, name = find_fusion_pixel_zip_url()
    print(f"[INFO] Downloading {name} ...")
    req = urllib.request.Request(url, headers={"User-Agent": "ctr-font12-baker"})
    with urllib.request.urlopen(req, timeout=60) as resp:
        zip_data = resp.read()

    with zipfile.ZipFile(io.BytesIO(zip_data)) as zf:
        bdf_files = [n for n in zf.namelist() if n.lower().endswith(".bdf")]
        order: List[str] = []
        priority_tags = ("latin", "en", "ko", "ja", "zh_hant", "zh_hans")
        if variant == "zh_hant":
            priority_tags = ("latin", "en", "ko", "ja", "zh_hans", "zh_hant")
        elif variant == "ja":
            priority_tags = ("latin", "en", "ko", "zh_hans", "zh_hant", "ja")

        for tag in priority_tags:
            for n in sorted(bdf_files):
                if tag in os.path.basename(n).lower() and n not in order:
                    order.append(n)
        for n in sorted(bdf_files):
            if n not in order:
                order.append(n)

        for n in order:
            print(f"[INFO] Parsing {os.path.basename(n)} ...")
            parse_bdf_bytes(zf.read(n), glyphs)


def write_fnt12(
    out_path: str,
    glyphs: Dict[int, Tuple[int, List[int]]],
    charset: Optional[Set[int]] = None,
) -> int:
    merged = dict(glyphs)
    if 0x20 not in merged:
        merged[0x20] = (6, [0] * 12)

    if charset is not None:
        sorted_cps = sorted(cp for cp in merged.keys() if cp in charset)
    else:
        sorted_cps = sorted(merged.keys())

    count = len(sorted_cps)
    parent = os.path.dirname(os.path.abspath(out_path))
    if parent:
        os.makedirs(parent, exist_ok=True)

    with open(out_path, "wb") as out:
        out.write(b"FNT12\x00\x00\x00")
        out.write(struct.pack("<II", count, 0))
        for idx, cp in enumerate(sorted_cps):
            adv, _ = merged[cp]
            out.write(struct.pack("<IIB3s", cp, idx * 24, adv, b"\x00\x00\x00"))
        for cp in sorted_cps:
            _, rows = merged[cp]
            out.write(struct.pack("<12H", *rows))

    return count


def main(argv: Optional[Iterable[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Bake BDF bitmap fonts into ctr-font12 FNT12 binary")
    parser.add_argument("--bdf", nargs="+", default=[], help="Local BDF input file(s) in override order")
    parser.add_argument(
        "--download-fusion-pixel",
        action="store_true",
        help="Download latest 12px BDF release from TakWolf/fusion-pixel-font",
    )
    parser.add_argument(
        "--variant",
        choices=("zh_hans", "zh_hant", "ja"),
        default="zh_hans",
        help="Hanzi glyph preference when merging Fusion Pixel BDFs (default: zh_hans)",
    )
    parser.add_argument(
        "--charset",
        default="",
        help="Optional UTF-8 charset file (e.g. from ctr-i18n gen_i18n.py --emit-charset) to subset glyphs",
    )
    parser.add_argument("--out", required=True, help="Output FNT12 binary path (e.g. romfs/font12.bin)")
    args = parser.parse_args(list(argv) if argv is not None else None)

    if not args.bdf and not args.download_fusion_pixel:
        parser.error("Specify at least one --bdf file or --download-fusion-pixel")

    glyphs: Dict[int, Tuple[int, List[int]]] = {}
    if args.download_fusion_pixel:
        load_fusion_pixel_glyphs(glyphs, variant=args.variant)

    for bdf_path in args.bdf:
        with open(bdf_path, "rb") as fp:
            n = parse_bdf_bytes(fp.read(), glyphs)
        print(f"[INFO] Parsed {n} glyphs from {bdf_path}")

    charset = load_charset_file(args.charset) if args.charset else None
    count = write_fnt12(args.out, glyphs, charset=charset)
    size_kb = os.path.getsize(args.out) / 1024.0
    print(f"[OK] Baked {args.out}: {count} glyphs ({size_kb:.1f} KiB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
