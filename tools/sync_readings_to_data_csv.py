#!/usr/bin/env python3
"""Download all readings from GET smart_prawn_parameters.php into data/readings_tracking.csv.

Run from project root (or anywhere):
  python tools/sync_readings_to_data_csv.py

Set SMARTPRAWN_API_URL to override default.
"""
from __future__ import annotations

import csv
import json
import os
import sys
import urllib.error
import urllib.request
from pathlib import Path

DEFAULT_URL = "http://136.112.99.103/smart_prawn_parameters.php"


def main() -> int:
    api = os.environ.get("SMARTPRAWN_API_URL", DEFAULT_URL).strip()
    root = Path(__file__).resolve().parent.parent
    out_dir = root / "data"
    out_dir.mkdir(parents=True, exist_ok=True)
    out_csv = out_dir / "readings_tracking.csv"

    try:
        req = urllib.request.Request(api, headers={"Accept": "application/json"})
        with urllib.request.urlopen(req, timeout=60) as resp:
            body = resp.read().decode("utf-8", errors="replace")
    except urllib.error.URLError as e:
        print(f"[ERR] GET {api} — {e}", file=sys.stderr)
        return 1

    try:
        payload = json.loads(body)
    except json.JSONDecodeError as e:
        print(f"[ERR] Not JSON: {e}", file=sys.stderr)
        return 1

    if not payload.get("success"):
        print(f"[ERR] API error: {payload!r}", file=sys.stderr)
        return 1

    rows = payload.get("data") or []
    rows = sorted(rows, key=lambda r: int(r.get("id", 0)))

    fieldnames = [
        "id",
        "pond_id",
        "pond_code",
        "temperature",
        "pH",
        "salinity",
        "ammonia",
        "water_level",
        "updated_at",
    ]
    with out_csv.open("w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=fieldnames, extrasaction="ignore")
        w.writeheader()
        for r in rows:
            out = {k: r.get(k, "") for k in fieldnames}
            w.writerow(out)

    print(f"[OK] Wrote {len(rows)} row(s) → {out_csv}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
