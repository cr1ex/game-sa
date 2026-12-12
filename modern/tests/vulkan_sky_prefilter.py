# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify the Vulkan GGX sky mips in linear HDR."""

import argparse
import math
from pathlib import Path
import re
import subprocess
import tempfile

from vulkan_sky_cube import EXTENT, FACE_NAMES, TEXEL, face_ray


DIMS = tuple(EXTENT >> level for level in range(EXTENT.bit_length()))
FACE_COUNT = len(FACE_NAMES)
BASE_BYTES = FACE_COUNT * EXTENT * EXTENT * TEXEL.size


def run(pilot, folder, *args, error=None):
    result = subprocess.run([pilot, *args], cwd=folder, capture_output=True, text=True, timeout=25)
    log = result.stdout + result.stderr
    if re.search(r"validation error|VUID-|SYNC-HAZARD|ERROR / SPEC", log, re.I):
        raise RuntimeError(log)
    if error is None and result.returncode:
        raise RuntimeError(log)
    if error is not None and (not result.returncode or error not in log):
        raise RuntimeError(f"Expected rejection containing {error!r}.\n{log}")


def prefilter(pilot, source, output):
    run(pilot, source.parent, "--prefilter-sky", source, output)
    data = output.read_bytes()
    if len(data) != sum(FACE_COUNT * dim * dim * TEXEL.size for dim in DIMS):
        raise RuntimeError(f"Unexpected GGX cubemap size {len(data)}")
    if data[:BASE_BYTES] != source.read_bytes():
        raise RuntimeError("GGX output changed the mirror level")
    mips = []
    offset = 0
    for dim in DIMS:
        end = offset + FACE_COUNT * dim * dim * TEXEL.size
        mip = tuple(TEXEL.iter_unpack(data[offset:end]))
        if any(a != 1 or any(not math.isfinite(c) or c < 0 for c in (r, g, b)) for r, g, b, a in mip):
            raise RuntimeError(f"Invalid RGBA16F GGX mip with extent {dim}")
        mips.append(mip)
        offset = end
    return mips


def direction_fixture():
    cone_threshold = math.sqrt(2) * math.cos(math.radians(12))
    for face in range(FACE_COUNT):
        for y in range(EXTENT):
            for x in range(EXTENT):
                ray = face_ray(face, x, y)
                length = math.hypot(*ray)
                ray_x, ray_y, ray_z = (component / length for component in ray)
                # A narrow HDR highlight straddles the +X/+Z seam. Green and blue encode smooth gradients.
                highlight = ray_x + ray_z >= cone_threshold
                yield TEXEL.pack(16.0 if highlight else 0.0, 2 + ray_y, 3 + (ray_x - ray_z) / 2, 1)


def verify_directional(mips):
    peaks = [max(texel[0] for texel in mip) for mip in mips]
    if peaks[1] < 14.5 or not 0.15 < peaks[-1] < 1.3 or any(b > a + 0.02 for a, b in zip(peaks, peaks[1:])):
        raise RuntimeError(f"The highlight should broaden as roughness increases, got red maxima {peaks}")
    if min(mips[-1][0][0], mips[-1][4][0]) < 0.15:
        raise RuntimeError(f"The convolved highlight should reach both faces of the seam: {mips[-1]}")
    largest_error = 0
    for face, (_, green, blue, _) in enumerate(mips[-1]):
        x, y, z = face_ray(face, EXTENT // 2, EXTENT // 2)
        # At alpha=1 the reflected directions are uniform. Cosine weighting keeps 2/3 of a linear gradient.
        error = max(abs(green - (2 + 2 * y / 3)), abs(blue - (3 + (x - z) / 3)))
        largest_error = max(largest_error, error)
    if largest_error > 0.012:
        raise RuntimeError(f"Roughest mip disagrees with the cosine-convolved gradient by {largest_error}")
    print(f"Directional highlight red maxima: {peaks}. Cosine-convolution error {largest_error:.6f}.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pilot", type=Path, required=True)
    pilot = parser.parse_args().pilot.resolve()
    with tempfile.TemporaryDirectory() as temporary:
        folder = Path(temporary)
        source = folder / "sky.rgba16f"
        output = folder / "sky-mips.rgba16f"
        uniform = (8.0, 0.5, 0.0078125, 1.0)
        source.write_bytes(TEXEL.pack(*uniform) * (BASE_BYTES // TEXEL.size))
        mips = prefilter(pilot, source, output)
        if any(texel != uniform for mip in mips for texel in mip):
            raise RuntimeError("GGX prefilter changed uniform linear HDR radiance")
        print(f"Uniform radiance reproduced exactly at all {len(mips)} levels.")
        run(pilot, folder, "--prefilter-sky", source, source, error="must be different files")

        source.write_bytes(b"".join(direction_fixture()))
        verify_directional(prefilter(pilot, source, output))
        run(pilot, folder, "--hour", "12", "--time-scale", "0", "--sky-cubemap", source)
        peaks = [max(max(texel[:3]) for texel in mip) for mip in prefilter(pilot, source, output)]
        if not 0 < peaks[-1] < 0.8 * peaks[0] or any(b > a + 0.002 for a, b in zip(peaks, peaks[1:])):
            raise RuntimeError(f"The procedural noon sky should broaden with roughness, got peaks {peaks}")
        print(f"Procedural noon sky linear HDR maxima: {peaks}.")

        reference = output.read_bytes()
        base = source.read_bytes()
        source.write_bytes(base[:-1])
        run(pilot, folder, "--prefilter-sky", source, output, error="base must contain exactly")
        source.write_bytes(b"\x00\x7e" + base[2:])
        run(pilot, folder, "--prefilter-sky", source, output, error="Invalid linear HDR sky radiance")
        if output.read_bytes() != reference:
            raise RuntimeError("Rejected input replaced a valid prefiltered cube")


if __name__ == "__main__":
    main()
