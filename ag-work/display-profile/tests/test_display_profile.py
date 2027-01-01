#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Offline unit tests for OPD2513 DisplayProductID chromaticity override & newsyslog config."""
import plistlib
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(HERE))
import generate_display_override as gdo  # noqa: E402


def main() -> int:
    # 1. Default OPD2513 Display P3 override matches NativeLegacyDisplay.cpp (0x55d8 / 0x1)
    #    and v1.2.0 commit 968b609d chromaticity keys.
    ov = gdo.build_override()
    assert ov["DisplayVendorID"] == 0x55D8
    assert ov["DisplayProductID"] == 0x0001
    assert ov["IOGFlags"] == 4
    assert (ov["DisplayRedPointX"], ov["DisplayRedPointY"]) == (0.680, 0.320)
    assert (ov["DisplayGreenPointX"], ov["DisplayGreenPointY"]) == (0.265, 0.690)
    assert (ov["DisplayBluePointX"], ov["DisplayBluePointY"]) == (0.150, 0.060)
    assert (ov["DisplayWhitePointX"], ov["DisplayWhitePointY"]) == (0.3127, 0.3290)
    modes = [struct.unpack(">II", m) for m in ov["scale-resolutions"]]
    assert modes == [(3816, 2700), (3392, 2400), (2968, 2100), (2544, 1800), (2120, 1500)]
    assert gdo.install_relpath() == "Library/Displays/Contents/Resources/Overrides/DisplayVendorID-55d8/DisplayProductID-1"

    # 2. sRGB fallback option and CLI --tree output round-trip through plistlib.
    with tempfile.TemporaryDirectory() as td:
        root = Path(td)
        subprocess.check_call(
            [sys.executable, str(HERE / "generate_display_override.py"), "--gamut", "p3", "--tree", "--out", str(root)],
            stdout=subprocess.DEVNULL,
        )
        p = root / gdo.install_relpath()
        assert p.is_file()
        loaded = plistlib.loads(p.read_bytes())
        assert loaded["DisplayRedPointX"] == 0.680
        assert len(loaded["scale-resolutions"]) == 5

        srgb_out = root / "srgb.plist"
        subprocess.check_call(
            [sys.executable, str(HERE / "generate_display_override.py"), "--gamut", "srgb", "--out", str(srgb_out)],
            stdout=subprocess.DEVNULL,
        )
        loaded_srgb = plistlib.loads(srgb_out.read_bytes())
        assert (loaded_srgb["DisplayRedPointX"], loaded_srgb["DisplayGreenPointX"]) == (0.640, 0.300)

    # 3. newsyslog drop-in syntax sanity check (commit 1fda77d0).
    conf_lines = [
        ln.strip()
        for ln in (HERE / "iceland-newsyslog.conf").read_text(encoding="utf-8").splitlines()
        if ln.strip() and not ln.strip().startswith("#")
    ]
    assert len(conf_lines) == 1
    fields = conf_lines[0].split()
    assert fields == ["/var/log/iceland-*.log", "root:wheel", "644", "1", "100", "*", "GNZ"]

    print("PASS OPD2513 DisplayProductID chromaticity override (968b609d) + newsyslog 100KB cap (1fda77d0)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
