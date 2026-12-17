#!/usr/bin/env python3
import io
import json
import os
import struct
import urllib.request
import zipfile

API_URL = "https://api.github.com/repos/TakWolf/fusion-pixel-font/releases/latest"
OUT_BIN = "/home/repos/localsend3ds-lite/romfs/font12.bin"

def find_bdf_zip_url():
    req = urllib.request.Request(API_URL, headers={"User-Agent": "localsend3ds-lite-builder"})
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

def parse_bdf_bytes(raw_bytes, glyphs):
    lines = raw_bytes.decode("utf-8", errors="ignore").splitlines()
    ascent = 10
    in_char = False
    in_bitmap = False
    codepoint = -1
    dwidth = 12
    bbw = bbh = bbxoff = bbyoff = 0
    hex_rows = []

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
            hex_rows = []
        elif in_char:
            if s.startswith("ENCODING "):
                codepoint = int(s.split()[1])
            elif s.startswith("DWIDTH "):
                dwidth = int(s.split()[1])
            elif s.startswith("BBX "):
                parts = s.split()
                bbw, bbh, bbxoff, bbyoff = int(parts[1]), int(parts[2]), int(parts[3]), int(parts[4])
            elif s == "BITMAP":
                in_bitmap = True
            elif s == "ENDCHAR":
                if codepoint >= 0 and codepoint <= 0xFFFF:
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
                                        row_mask |= (1 << (15 - dst_x))
                            rows[dst_y] = row_mask
                    glyphs[codepoint] = (adv, rows)
                in_char = False
                in_bitmap = False
            elif in_bitmap:
                hex_rows.append(s)

def main():
    url, name = find_bdf_zip_url()
    print(f"[INFO] Downloading {name} ...")
    req = urllib.request.Request(url, headers={"User-Agent": "localsend3ds-lite-builder"})
    with urllib.request.urlopen(req, timeout=60) as resp:
        zip_data = resp.read()

    glyphs = {}
    with zipfile.ZipFile(io.BytesIO(zip_data)) as zf:
        bdf_files = [n for n in zf.namelist() if n.lower().endswith(".bdf")]
        # Priority: latin/en -> ja -> zh_hans (later overrides earlier for shared Hanzi)
        order = []
        for tag in ("latin", "en", "ja", "zh_hans"):
            for n in sorted(bdf_files):
                if tag in os.path.basename(n).lower() and n not in order:
                    order.append(n)
        for n in sorted(bdf_files):
            if "zh_hant" not in os.path.basename(n).lower() and n not in order:
                order.append(n)

        for n in order:
            print(f"[INFO] Parsing {os.path.basename(n)} ...")
            parse_bdf_bytes(zf.read(n), glyphs)

    # Ensure space (0x20) exists as 6px wide
    if 0x20 not in glyphs:
        glyphs[0x20] = (6, [0] * 12)

    sorted_cps = sorted(glyphs.keys())
    count = len(sorted_cps)
    print(f"[INFO] Total merged glyphs: {count}")

    os.makedirs(os.path.dirname(OUT_BIN), exist_ok=True)
    with open(OUT_BIN, "wb") as out:
        # Header: magic(8) + count(u32) + reserved(u32)
        out.write(b"FNT12\x00\x00\x00")
        out.write(struct.pack("<II", count, 0))
        # Index: codepoint(u32) + dataOffset(u32) + advance(u8) + pad(3) = 12 bytes
        for idx, cp in enumerate(sorted_cps):
            adv, _ = glyphs[cp]
            out.write(struct.pack("<IIB3s", cp, idx * 24, adv, b"\x00\x00\x00"))
        # Bitmap data: 12 * u16 = 24 bytes per glyph
        for cp in sorted_cps:
            _, rows = glyphs[cp]
            out.write(struct.pack("<12H", *rows))

    size_kb = os.path.getsize(OUT_BIN) / 1024.0
    print(f"[OK] Baked {OUT_BIN} ({size_kb:.1f} KiB)")

if __name__ == "__main__":
    main()
