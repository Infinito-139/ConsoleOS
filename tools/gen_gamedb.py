#!/usr/bin/env python3
"""
Generates a compact, sorted C metadata table (gamedb_data.h) from
mame2003-plus.xml (and optional catver.ini) for bare-metal binary search.

Usage:
    python3 tools/gen_gamedb.py \
        --xml /path/to/mame2003-plus.xml \
        --catver /path/to/catver.ini \
        --out arcadeos/metadata/gamedb_data.c
"""

import argparse
import os
import re
import sys
import xml.etree.ElementTree as ET


def parse_catver(path):
    cats = {}
    if not path or not os.path.isfile(path):
        return cats

    in_category = False
    with open(path, "r", encoding="utf-8", errors="ignore") as f:
        for raw in f:
            line = raw.strip()
            if not line or line.startswith(";"):
                continue
            if line.startswith("[") and line.endswith("]"):
                in_category = (line.lower() == "[category]")
                continue
            if in_category and "=" in line:
                key, val = line.split("=", 1)
                key = key.strip().lower()
                val = val.strip()
                # Strip "* Mature *" tag suffix if present
                val = re.sub(r"\s*\*\s*Mature\s*\*\s*", "", val, flags=re.I).strip()
                if key and val:
                    cats[key] = val
    return cats


def load_xml_tolerant(path):
    """Loads mame2003-plus.xml, tolerating a truncated closing tag at EOF."""
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        data = f.read()

    if not data.rstrip().endswith("</mame>"):
        # Append closing tags for the last unclosed <game> if needed.
        last_open = data.rfind("<game ")
        last_close = data.rfind("</game>")
        if last_open > last_close:
            data += "\n</game>\n</mame>\n"
        else:
            data += "\n</mame>\n"

    return ET.fromstring(data)


def parse_year(text):
    if not text:
        return 0
    m = re.match(r"(\d{4})", text.strip())
    return int(m.group(1)) if m else 0


def sanitize_ascii(text):
    if not text:
        return ""
    # Circle's built-in bitmap font is 8-bit ASCII; normalize common chars.
    repl = {
        "\u2019": "'",
        "\u2018": "'",
        "\u201c": '"',
        "\u201d": '"',
        "\u2013": "-",
        "\u2014": "-",
        "\u00a0": " ",
    }
    for k, v in repl.items():
        text = text.replace(k, v)
    return text.encode("ascii", errors="ignore").decode("ascii").strip()


def c_escape_bytes(raw: bytes) -> str:
    return ",".join(str(b) for b in raw)


def parse_drivers_supplement(drivers_dir, existing_names, cats):
    """Extracts GAME*/DRIVER entries from mame2003-plus src/drivers/*.c to fill
    any games missing from the truncated upstream mame2003-plus.xml (e.g. Neo Geo)."""
    if not drivers_dir or not os.path.isdir(drivers_dir):
        return []

    # Matches GAME(year, name, parent, machine, input, init, monitor, company, fullname[, ...])
    # and GAMEB/GAMEC/GAMEX variants.
    pat = re.compile(
        r'\bGAME(?:B|C|X)?\s*\(\s*'
        r'(\d{4})?\s*,\s*'                      # year (optional)
        r'([A-Za-z0-9_]+)\s*,\s*'               # rom name
        r'([A-Za-z0-9_]+)\s*,\s*'               # parent ("0" if root)
        r'(?:[^,]+,\s*){3,5}'                   # machine, [bios/neogeo], input, init
        r'(ROT\d+|ORIENTATION_[A-Za-z0-9_]+)\s*,\s*'  # orientation
        r'"((?:[^"\\]|\\.)*)"\s*,\s*'           # manufacturer
        r'"((?:[^"\\]|\\.)*)"',                 # fullname / description
        re.MULTILINE,
    )

    added = []
    for root_dir, _, files in os.walk(drivers_dir):
        for fn in sorted(files):
            if not fn.endswith(".c"):
                continue
            src = fn.lower()
            full = os.path.join(root_dir, fn)
            try:
                with open(full, "r", encoding="utf-8", errors="ignore") as f:
                    text = f.read()
            except OSError:
                continue

            for m in pat.finditer(text):
                year_s, name_raw, parent, rot, mfg_raw, desc_raw = m.groups()
                name = sanitize_ascii(name_raw).lower()
                if not name or name in existing_names:
                    continue
                existing_names.add(name)

                year = int(year_s) if year_s else 0
                mfg = sanitize_ascii(mfg_raw.replace('\\"', '"'))
                desc = sanitize_ascii(desc_raw.replace('\\"', '"')) or name
                cat = sanitize_ascii(cats.get(name, ""))

                flags = 4  # assume good unless flagged otherwise
                if parent and parent != "0" and parent != "neogeo":
                    flags |= 1  # GAMEDB_FLAG_CLONE
                if rot in ("ROT90", "ROT270", "ORIENTATION_SWAP_XY"):
                    flags |= 2  # GAMEDB_FLAG_VERTICAL
                if src in ("cps1.c", "cps2.c", "cps3.c") and "versus" in cat.lower():
                    flags |= 8  # GAMEDB_FLAG_FIGHT6

                players = 2 if ("versus" in cat.lower() or src == "neogeo.c") else 0
                added.append((name, desc, mfg, cat, year, players, flags))

    return added


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--xml", required=True, help="Path to mame2003-plus.xml")
    ap.add_argument("--catver", default="", help="Optional path to catver.ini")
    ap.add_argument("--drivers", default="", help="Optional path to mame2003-plus src/drivers")
    ap.add_argument("--out", required=True, help="Output C file path")
    args = ap.parse_args()

    cats = parse_catver(args.catver)
    root = load_xml_tolerant(args.xml)

    entries = []
    seen = set()

    for game in root.findall("game"):
        name = sanitize_ascii(game.get("name", "")).lower()
        if not name or name in seen:
            continue
        seen.add(name)

        desc = sanitize_ascii(game.findtext("description", "")) or name
        year = parse_year(game.findtext("year", ""))
        mfg = sanitize_ascii(game.findtext("manufacturer", ""))
        cat = sanitize_ascii(cats.get(name, ""))

        flags = 0
        if game.get("cloneof"):
            flags |= 1  # GAMEDB_FLAG_CLONE

        vid = game.find("video")
        if vid is not None:
            orient = vid.get("orientation", "")
            if orient == "vertical":
                flags |= 2  # GAMEDB_FLAG_VERTICAL
            rot = vid.get("rotate", "")
            if rot in ("90", "270"):
                flags |= 2

        drv = game.find("driver")
        if drv is not None and drv.get("status", "") == "good":
            flags |= 4  # GAMEDB_FLAG_GOOD

        src = (game.get("sourcefile", "") or "").lower()
        cat_l = cat.lower()
        # Capcom 6-button fighters (LP/MP/HP = BTN1..3, LK/MK/HK = BTN4..6)
        # use the X/Y/L1 (punch) + A/B/R1 (kick) layout automatically.
        if src in ("cps1.c", "cps2.c", "cps3.c") and "versus" in cat_l:
            flags |= 8  # GAMEDB_FLAG_FIGHT6

        players = 0
        inp = game.find("input")
        if inp is not None:
            try:
                players = int(inp.get("players", "0"))
            except ValueError:
                players = 0
        if players > 255:
            players = 255

        entries.append((name, desc, mfg, cat, year, players, flags))

    if args.drivers:
        extra = parse_drivers_supplement(args.drivers, seen, cats)
        entries.extend(extra)
        print(f"Supplemented from drivers/*.c: +{len(extra)} games")

    # Sort strictly by ASCII romname for binary search.
    entries.sort(key=lambda e: e[0])

    # Deduplicated string pool.
    pool = bytearray()
    offsets = {}

    def add_str(s: str) -> int:
        if not s:
            return 0
        if s in offsets:
            return offsets[s]
        off = len(pool)
        pool.extend(s.encode("ascii"))
        pool.append(0)
        offsets[s] = off
        return off

    # Reserve offset 0 as empty string "".
    pool.append(0)
    offsets[""] = 0

    records = []
    for name, desc, mfg, cat, year, players, flags in entries:
        records.append((
            add_str(name),
            add_str(desc),
            add_str(mfg),
            add_str(cat),
            year,
            players,
            flags,
        ))

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, "w", encoding="utf-8") as f:
        f.write("// Auto-generated by tools/gen_gamedb.py from mame2003-plus.xml\n")
        f.write("// Do not edit manually.\n")
        f.write('#include "gamedb.h"\n\n')
        f.write(f"const unsigned g_GameDBCount = {len(records)}u;\n\n")
        f.write("const char g_GameDBStrings[] = {\n")
        # Write 24 bytes per line for readability and reasonable compiler speed.
        for i in range(0, len(pool), 24):
            chunk = pool[i:i + 24]
            f.write("    " + ",".join(str(b) for b in chunk) + ",\n")
        f.write("};\n\n")
        f.write("const TGameDBRecord g_GameDBRecords[] = {\n")
        for rec in records:
            f.write(
                f"    {{ {rec[0]}u, {rec[1]}u, {rec[2]}u, {rec[3]}u, "
                f"{rec[4]}u, {rec[5]}u, {rec[6]}u }},\n"
            )
        f.write("};\n")

    est_bytes = len(pool) + len(records) * 20
    print(f"Generated {args.out}: {len(records)} games, string pool {len(pool)} B, est total {est_bytes} B ({est_bytes/1024:.1f} KiB)")


if __name__ == "__main__":
    main()
