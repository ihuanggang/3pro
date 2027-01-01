#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""
OPD2513 (OnePlus Pad 3 Pro / iceland) macOS DisplayProductID Override Generator.
Ported from onepluspad-2pro-macos v1.2.0 commit 968b609d ("display: include panel chromaticity
in display override").

Why this matters on macOS 27.3:
  When a DisplayProductID override plist omits Display{Red,Green,Blue,White}Point{X,Y},
  ColorSync falls back to sRGB primaries for the factory Color LCD profile regardless of
  the driver's DisplayAttributes chromaticity, causing oversaturated SDR video in Safari.

OPD2513 NativeLegacyDisplay.cpp defaults:
  - DisplayVendorID  = 0x55d8 ("UNX" in EDID bytes[8..9])
  - DisplayProductID = 0x0001 (EDID bytes[10..11])
  - Native panel     = 3392 x 2400 (13.2", 315 DPI, 7:5 aspect ratio)
  - Target path      = /Library/Displays/Contents/Resources/Overrides/DisplayVendorID-55d8/DisplayProductID-1
"""
from __future__ import annotations

import argparse
import plistlib
import struct
from pathlib import Path

OPD2513_VENDOR_ID = 0x55D8
OPD2513_PRODUCT_ID = 0x0001

# 2x HiDPI backing resolutions preserving OPD2513's exact 3392:2400 (7:5) aspect ratio.
OPD2513_LOGICAL_SIZES: tuple[tuple[int, int], ...] = (
    (1908, 1350),  # 3816 x 2700 (more space)
    (1696, 1200),  # 3392 x 2400 (native 2x Retina)
    (1484, 1050),  # 2968 x 2100
    (1272, 900),   # 2544 x 1800
    (1060, 750),   # 2120 x 1500 (larger text)
)

# CIE 1931 xy primaries.
GAMUT_PRIMARIES: dict[str, dict[str, tuple[float, float]]] = {
    "p3": {
        "Red":   (0.680, 0.320),
        "Green": (0.265, 0.690),
        "Blue":  (0.150, 0.060),
        "White": (0.3127, 0.3290),
    },
    "srgb": {
        "Red":   (0.640, 0.330),
        "Green": (0.300, 0.600),
        "Blue":  (0.150, 0.060),
        "White": (0.3127, 0.3290),
    },
}


def build_override(
    vendor_id: int = OPD2513_VENDOR_ID,
    product_id: int = OPD2513_PRODUCT_ID,
    gamut: str = "p3",
    logical_sizes: tuple[tuple[int, int], ...] = OPD2513_LOGICAL_SIZES,
    product_name: str = "OnePlus Pad 3 Pro Built-in Display",
) -> dict:
    if gamut not in GAMUT_PRIMARIES:
        raise ValueError(f"unsupported gamut {gamut!r}; expected one of {sorted(GAMUT_PRIMARIES)}")
    if not (0 < vendor_id <= 0xFFFF and 0 <= product_id <= 0xFFFF):
        raise ValueError("vendor_id/product_id out of 16-bit EDID range")
    modes = [struct.pack(">II", 2 * w, 2 * h) for w, h in logical_sizes]
    override: dict = {
        "DisplayVendorID": vendor_id,
        "DisplayProductID": product_id,
        "DisplayProductName": product_name,
        "IOGFlags": 4,
        "scale-resolutions": modes,
    }
    for color, (x, y) in GAMUT_PRIMARIES[gamut].items():
        override[f"Display{color}PointX"] = x
        override[f"Display{color}PointY"] = y
    return override


def install_relpath(vendor_id: int = OPD2513_VENDOR_ID, product_id: int = OPD2513_PRODUCT_ID) -> str:
    return (
        f"Library/Displays/Contents/Resources/Overrides/"
        f"DisplayVendorID-{vendor_id:x}/DisplayProductID-{product_id:x}"
    )


def main() -> int:
    ap = argparse.ArgumentParser(description="Generate OPD2513 macOS DisplayProductID override plist.")
    ap.add_argument("--vendor", type=lambda s: int(s, 0), default=OPD2513_VENDOR_ID)
    ap.add_argument("--product", type=lambda s: int(s, 0), default=OPD2513_PRODUCT_ID)
    ap.add_argument("--gamut", choices=sorted(GAMUT_PRIMARIES), default="p3")
    ap.add_argument("--out", type=Path, help="Output plist file path (or root dir when --tree is set)")
    ap.add_argument("--tree", action="store_true", help="Write under Library/Displays/... relative to --out")
    args = ap.parse_args()

    override = build_override(args.vendor, args.product, args.gamut)
    data = plistlib.dumps(override)
    rel = install_relpath(args.vendor, args.product)
    if args.out:
        dest = (args.out / rel) if args.tree else args.out
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
        print(f"Wrote {dest} ({len(data)} B, gamut={args.gamut}, target=/{rel})")
    else:
        print(data.decode("utf-8"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
