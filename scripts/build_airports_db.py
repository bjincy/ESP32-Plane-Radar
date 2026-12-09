#!/usr/bin/env python3
"""Build the airport overlay dataset for the XIAO ESP32S3 enhanced radar.

Source: OurAirports (public domain) airports.csv + runways.csv.
Includes every large_airport and medium_airport worldwide, plus small_airport
entries that have a paved runway of at least --small-min-ft (default 3000 ft)
or scheduled service. Runways without coordinates, closed runways and
helipads are skipped.

Usage:
  python3 scripts/build_airports_db.py                       # download CSVs
  python3 scripts/build_airports_db.py airports.csv runways.csv   # local files

Writes include/data/airports_db.h and src/data/airports_db_data.cpp.
"""

from __future__ import annotations

import argparse
import csv
import io
import sys
import urllib.request
from collections import defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT_H = ROOT / "include" / "data" / "airports_db.h"
OUT_CPP = ROOT / "src" / "data" / "airports_db_data.cpp"
BASE = "https://raw.githubusercontent.com/davidmegginson/ourairports-data/main/"
PAVED = ("ASP", "CON", "PEM", "BIT", "PAV", "TAR", "MAC")
TYPE_CODE = {"large_airport": 0, "medium_airport": 1, "small_airport": 2}


def read_csv(arg: str | None, name: str) -> list[dict[str, str]]:
    if arg:
        text = Path(arg).read_text(encoding="utf-8")
    else:
        with urllib.request.urlopen(BASE + name, timeout=120) as resp:
            text = resp.read().decode("utf-8")
    return list(csv.DictReader(io.StringIO(text)))


def e7(s: str | None) -> int | None:
    if not s or not s.strip():
        return None
    return int(round(float(s) * 1e7))


def is_h(s: str) -> bool:
    if not s or s[0] != "H":
        return False
    rest = s[1:]
    return not rest or rest[0] in "-_" or rest.isdigit()


def is_helipad(r: dict[str, str]) -> bool:
    le = (r.get("le_ident") or "").strip().upper()
    he = (r.get("he_ident") or "").strip().upper()
    if not is_h(le) and not is_h(he):
        return False
    try:
        ft = int(r.get("length_ft") or 0)
    except ValueError:
        ft = 0
    return (is_h(le) and is_h(he)) or ft < 2500


def code_for(a: dict[str, str]) -> str | None:
    for key in ("ident", "icao_code", "gps_code"):
        v = (a.get(key) or "").strip().upper()
        if 2 <= len(v) <= 4 and v.isalnum():
            return v
    return None


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("airports", nargs="?")
    ap.add_argument("runways", nargs="?")
    ap.add_argument("--small-min-ft", type=int, default=3000)
    args = ap.parse_args()

    airports = read_csv(args.airports, "airports.csv")
    runways = read_csv(args.runways, "runways.csv")

    by_ident: dict[str, list[dict[str, str]]] = defaultdict(list)
    for r in runways:
        if r.get("closed") == "1" or is_helipad(r):
            continue
        if None in (e7(r.get("le_latitude_deg")), e7(r.get("le_longitude_deg")),
                    e7(r.get("he_latitude_deg")), e7(r.get("he_longitude_deg"))):
            continue
        by_ident[(r.get("airport_ident") or "").strip()].append(r)

    def long_paved(rs: list[dict[str, str]]) -> bool:
        for r in rs:
            surf = (r.get("surface") or "").upper()
            try:
                ft = int(r.get("length_ft") or 0)
            except ValueError:
                ft = 0
            if surf.startswith(PAVED) and ft >= args.small_min_ft:
                return True
        return False

    rows = []
    for a in airports:
        t = a.get("type")
        if t not in TYPE_CODE:
            continue
        code = code_for(a)
        lat, lon = e7(a.get("latitude_deg")), e7(a.get("longitude_deg"))
        if code is None or lat is None or lon is None:
            continue
        rs = by_ident.get((a.get("ident") or "").strip(), [])
        if t == "small_airport" and not (
            long_paved(rs) or a.get("scheduled_service") == "yes"
        ):
            continue
        iata = (a.get("iata_code") or "").strip().upper()
        if len(iata) != 3 or not iata.isalpha():
            iata = ""
        rs = sorted(rs, key=lambda r: -int(r.get("length_ft") or 0))[:8]
        rows.append((TYPE_CODE[t], code, iata, lat, lon, rs))

    rows.sort(key=lambda x: (x[0], x[1]))
    seen = set()
    uniq = []
    for row in rows:
        if row[1] in seen:
            continue
        seen.add(row[1])
        uniq.append(row)
    rows = uniq

    segs: list[tuple[int, int, int, int]] = []
    ap_lines = []
    for typ, code, iata, lat, lon, rs in rows:
        start = len(segs)
        for r in rs:
            segs.append((e7(r["le_latitude_deg"]), e7(r["le_longitude_deg"]),
                         e7(r["he_latitude_deg"]), e7(r["he_longitude_deg"])))
        ap_lines.append(
            f'{{"{code}","{iata}",{typ},{len(rs)},{start},{lat},{lon}}},')
    if len(segs) > 65535:
        sys.exit("too many runways for uint16 index")

    OUT_H.parent.mkdir(parents=True, exist_ok=True)
    OUT_CPP.parent.mkdir(parents=True, exist_ok=True)
    OUT_H.write_text(f"""// Generated by scripts/build_airports_db.py — do not edit.
// Data: OurAirports (public domain), https://ourairports.com/data/
#pragma once

#include <cstddef>
#include <cstdint>

namespace data::airports_db {{

enum AirportType : uint8_t {{ kLarge = 0, kMedium = 1, kSmall = 2 }};

struct Airport {{
  char ident[5];        // ICAO / local identifier
  char iata[4];         // empty if none
  uint8_t type;         // AirportType
  uint8_t runway_count;
  uint16_t runway_start;  // index into kRunways
  int32_t lat_e7;
  int32_t lon_e7;
}};

struct Runway {{
  int32_t le_lat_e7;
  int32_t le_lon_e7;
  int32_t he_lat_e7;
  int32_t he_lon_e7;
}};

constexpr size_t kAirportCount = {len(rows)};
constexpr size_t kRunwayCount = {len(segs)};

extern const Airport kAirports[];
extern const Runway kRunways[];

}}  // namespace data::airports_db
""", encoding="utf-8")

    out = [
        "// Generated by scripts/build_airports_db.py — do not edit.",
        "// Data: OurAirports (public domain), https://ourairports.com/data/",
        "// Only compiled into the enhanced (S3) build.",
        "#if PLANE_RADAR_ENHANCED_UI",
        '#include "data/airports_db.h"',
        "",
        "namespace data::airports_db {",
        "",
        "const Airport kAirports[] = {",
    ]
    out += ap_lines
    out += ["};", "", "const Runway kRunways[] = {"]
    out += [f"{{{a},{b},{c},{d}}}," for a, b, c, d in segs]
    out += ["};", "", "}  // namespace data::airports_db", "#endif  // PLANE_RADAR_ENHANCED_UI", ""]
    OUT_CPP.write_text("\n".join(out), encoding="utf-8")
    n = {0: 0, 1: 0, 2: 0}
    for r in rows:
        n[r[0]] += 1
    print(f"{len(rows)} airports (large {n[0]}, medium {n[1]}, small {n[2]}), "
          f"{len(segs)} runways")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
