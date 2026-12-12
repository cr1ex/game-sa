# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare raw Vulkan cubemap texels with independently aimed atmosphere captures."""

import argparse
import math
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from vulkan_atmosphere import gray_vertices, pixel, render, write_fixture


EXTENT = 65
CENTER = EXTENT // 2
TEXEL = struct.Struct("<eeee")
HEIGHT_M = 8
FACE_NAMES = ("+X", "-X", "+Y", "-Y", "+Z", "-Z")


def face_ray(face, x, y):
    s, t = (2 * (value + 0.5) / EXTENT - 1 for value in (x, y))
    return ((1, -t, -s), (-1, -t, s), (s, 1, t), (s, -1, -t), (s, -t, 1), (-s, -t, -1))[face]


def aim_at(scene, ray):
    x, y, z = ray
    if x == 0 and z == 0:
        z = 0.0002  # Keep the normal scene-camera basis defined close to the pole.
    behind = (-2 * x, HEIGHT_M - 2 * y, -2 * z)
    bx, by, bz = behind
    vertices = gray_vertices([behind, (bx + 0.1, by, bz), (bx, by + 0.1, bz + 0.1)])
    write_fixture(scene, HEIGHT_M, vertices, (0, 1, 2), camera_target=(x, HEIGHT_M + y, z))


def output_channel(radiance):
    mapped = radiance / (1 + radiance)
    srgb = 12.92 * mapped if mapped <= 0.0031308 else 1.055 * mapped ** (1 / 2.4) - 0.055
    return int(255 * srgb + 0.5)


def bake(pilot, scene, output, hour):
    aim_at(scene, (0, 0, 1))
    result = subprocess.run([pilot, "--scene-pack", scene, "--hour", hour, "--time-scale", "0",
                             "--sky-cubemap", output], cwd=scene.parent, capture_output=True, text=True, timeout=15)
    log = result.stdout + result.stderr
    if result.returncode or re.search(r"validation error|VUID-|SYNC-HAZARD|ERROR / SPEC", log, re.I):
        raise RuntimeError(log)
    data = output.read_bytes()
    if len(data) != 6 * EXTENT * EXTENT * TEXEL.size:
        raise RuntimeError(f"Unexpected RGBA16F sky cubemap size {len(data)}")
    texels = tuple(TEXEL.iter_unpack(data))
    if any(a != 1 or any(not math.isfinite(value) or value < 0 for value in (r, g, b)) for r, g, b, a in texels):
        raise RuntimeError("Invalid linear radiance in sky cubemap")
    return texels


def compare_probes(pilot, scene, texels, hour, probes):
    largest_error = 0
    for face, x, y in probes:
        aim_at(scene, face_ray(face, x, y))
        capture, _ = render(pilot, scene, hour, width=EXTENT, height=EXTENT)
        expected = pixel(capture, CENTER, CENTER, EXTENT)
        hdr = texels[(face * EXTENT + y) * EXTENT + x][:3]
        actual = tuple(output_channel(value) for value in hdr)
        error = max(abs(a - b) for a, b in zip(actual, expected))
        if error > 2:
            raise RuntimeError(f"Cube {FACE_NAMES[face]} texel ({x}, {y}) gives {actual}, atmosphere gives {expected}")
        largest_error = max(error, largest_error)
        if x == CENTER and y == CENTER:
            print(f"Sky cube {hour} h face {FACE_NAMES[face]}: linear {hdr}, sRGB {actual} vs {expected}.")
    print(f"Sky cube {hour} h maximum probe error: {largest_error}/255.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pilot", type=Path, required=True)
    pilot = parser.parse_args().pilot.resolve()
    with tempfile.TemporaryDirectory() as temporary:
        folder = Path(temporary)
        scene = folder / "sky-probe.gsa"
        output = folder / "sky.rgba16f"
        axes = [(face, CENTER, CENTER) for face in range(6)]
        day = bake(pilot, scene, output, "12")
        compare_probes(pilot, scene, day, "12", [*axes, (0, 43, 20), (2, 13, 21), (4, 42, 20), (5, 14, 40)])
        night = bake(pilot, scene, output, "0")
        compare_probes(pilot, scene, night, "0", axes)
        day_peak = max(max(texel[:3]) for texel in day)
        night_peak = max(max(texel[:3]) for texel in night)
        if not (0 < night_peak < day_peak / 5 and day_peak < 4):
            raise RuntimeError(f"Unexpected diffuse sky cube peaks at noon and midnight: {day_peak}, {night_peak}")
        sun_elevation = math.radians(18.4)
        aim_at(scene, (0, math.sin(sun_elevation), math.cos(sun_elevation)))
        with_disc, _ = render(pilot, scene, "12", width=EXTENT, height=EXTENT)
        if min(pixel(with_disc, CENTER, CENTER, EXTENT)) < 248:
            raise RuntimeError("The reference atmosphere capture should still show the solar disc")


if __name__ == "__main__":
    main()
