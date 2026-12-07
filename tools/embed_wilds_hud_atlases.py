#!/usr/bin/env python3
"""Generate private-build C++ byte arrays from the four supplied HUD atlas PNGs."""
from __future__ import annotations
import argparse
import hashlib
import struct
from pathlib import Path

ATLAS_FILES = (
    ("atlas_0_icons_numerals.png", 1024, 512),
    ("atlas_1_frames_panels.png", 512, 512),
    ("atlas_2_blade_masks.png", 512, 1024),
    ("atlas_3_weapon_gauges.png", 512, 512),
)
PNG_MAGIC = b"\x89PNG\r\n\x1a\n"
MAX_PNG_BYTES = 2 * 1024 * 1024

def inspect_png(path: Path, width: int, height: int) -> bytes:
    data = path.read_bytes()
    if not (len(PNG_MAGIC) + 13 <= len(data) <= MAX_PNG_BYTES):
        raise ValueError(f"{path}: invalid byte length {len(data)}")
    if data[:8] != PNG_MAGIC or data[12:16] != b"IHDR":
        raise ValueError(f"{path}: invalid PNG header")
    got_w, got_h = struct.unpack(">II", data[16:24])
    if (got_w, got_h) != (width, height):
        raise ValueError(f"{path}: {got_w}x{got_h}, expected {width}x{height}")
    return data

def emit_array(name: str, data: bytes) -> str:
    lines = []
    for off in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{x:02x}" for x in data[off:off+16]) + ",")
    return (f"static const uint8_t {name}_BYTES[] = {{\n" + "\n".join(lines) +
            f"\n}};\nstatic constexpr size_t {name}_SIZE = sizeof({name}_BYTES);\n")

def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--source-dir", type=Path, default=Path("android/app/src/main/assets/wilds_hud"))
    ap.add_argument("--output", type=Path, default=Path("runtime/wilds_hud_atlas_embedded.inc"))
    a = ap.parse_args()
    chunks = ["// GENERATED FILE. Do not edit. Keep source PNGs in the private repository only.\n"]
    for i, (filename, width, height) in enumerate(ATLAS_FILES):
        data = inspect_png(a.source_dir / filename, width, height)
        chunks.append(f"// Atlas {i}: {filename} {width}x{height} {len(data)} bytes SHA256 {hashlib.sha256(data).hexdigest()}\n")
        chunks.append(emit_array(f"WILDS_HUD_ATLAS_{i}", data))
    a.output.parent.mkdir(parents=True, exist_ok=True)
    a.output.write_text("\n".join(chunks), encoding="utf-8", newline="\n")
    total = sum((a.source_dir / f).stat().st_size for f, _, _ in ATLAS_FILES)
    print(f"Embedded 4 atlases ({total} PNG bytes) -> {a.output}")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
