#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the actual cooker and runtime without a checkout or game data at launch."""

import argparse
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import zlib


def run(argv, cwd):
    return subprocess.run(argv, cwd=cwd, text=True, capture_output=True, check=False)


def succeeded(result):
    if result.returncode or any(marker in result.stdout + result.stderr
                               for marker in ("Validation Error", "SYNC-HAZARD", "VUID-")):
        raise AssertionError(result.stdout + result.stderr)
    return result.stdout


def rejects(pilot, path, data, diagnostic):
    path.write_bytes(data)
    failed = run([pilot, "--scene-pack", path.name], path.parent)
    if failed.returncode == 0 or diagnostic not in failed.stderr:
        raise AssertionError(f"Expected {diagnostic!r}\n{failed.stdout}\n{failed.stderr}")


def verify_mesh(data):
    vertices, indices = struct.unpack_from("<2I", data, 12)
    if indices // 3 != 1992:
        raise AssertionError("The cooked mesh lost triangles from the authored station")
    values = list(struct.iter_unpack("<14f", data[68:68 + 56*vertices]))
    top = max(v[1] for v in values)
    if not 2.9 < top < 3.2 or max(v[11] for v in values) < 0.9:
        raise AssertionError("The output lost node transforms or the authored emissive lamp")
    return vertices


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pilot", type=Path, required=True)
    parser.add_argument("--cooker", type=Path, required=True)
    parser.add_argument("--model", type=Path, required=True)
    parser.add_argument("--vulkan", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as work:
        root = Path(work)
        build = root / "cook"
        build.mkdir()
        start = root / "runtime"
        start.mkdir()
        pack = start / "test.gsa"
        rebuilt = build / "rebuilt.gsa"
        for output in (pack, rebuilt):
            succeeded(run([sys.executable, args.cooker, args.model, output], build))
        data = pack.read_bytes()
        if data != rebuilt.read_bytes():
            raise AssertionError("The same GLB did not produce identical scene packs")

        vertices = verify_mesh(data)
        boot = succeeded(run([args.pilot, "--scene-pack", pack.name, "--fps", "120"], start))
        if "60 fixed simulation ticks" not in boot or "1992 triangles" not in boot:
            raise AssertionError(boot)

        bad = start / "invalid.gsa"
        rejects(args.pilot, bad, data[:-1], "inconsistent payload size")
        bad_payload = bytearray(data)
        bad_payload[-1] ^= 0x80
        rejects(args.pilot, bad, bad_payload, "checksum mismatch")
        unsupported = bytearray(data)
        struct.pack_into("<I", unsupported, 8, 999)
        rejects(args.pilot, bad, unsupported, "unsupported version")
        bad_index = bytearray(data)
        struct.pack_into("<I", bad_index, 68 + vertices*56, vertices)
        struct.pack_into("<I", bad_index, 32, zlib.crc32(bad_index[40:]))
        rejects(args.pilot, bad, bad_index, "index out of range")

        if args.vulkan:
            succeeded(run([args.pilot, "--scene-pack", pack.name, "--output", "frame.ppm",
                           "--width", "256", "--height", "144"], start))
            header = b"P6\n256 144\n255\n"
            frame = (start / "frame.ppm").read_bytes()
            if not frame.startswith(header) or len(frame) != len(header) + 256*144*3:
                raise AssertionError("The Vulkan preview is missing or malformed")
            pixels = set(struct.iter_unpack("3B", frame[len(header):]))
            if len(pixels) < 24:
                raise AssertionError("The Vulkan preview did not visibly draw the loaded scene")


if __name__ == "__main__":
    main()
