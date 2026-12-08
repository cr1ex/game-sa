#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare direct sunlight with a raised caster outside the camera view."""

import argparse
import math
from pathlib import Path
import tempfile

from vulkan_atmosphere import HEIGHT, WIDTH, gray_vertices, pixel, render, write_fixture


def write_shadow_scene(path, camera_height):
    scale = camera_height / 6
    ground = [(x * scale, 0, z * scale) for x, z in ((-8, -8), (8, -8), (8, 12), (-8, 12))]
    height = 1.2 * scale
    # The noon sun is 18.4 degrees above the horizon in the pilot. The shadow is centered at (0, 0, 1).
    cast_distance = height / math.tan(math.radians(18.4))
    center = 1 + cast_distance
    caster = [(x * scale, height, center + z * scale)
              for x, z in ((-0.85, -0.55), (0.85, -0.55), (0.85, 0.55), (-0.85, 0.55))]
    write_fixture(path, camera_height, gray_vertices(ground + caster),
                  (0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6), target_height=0)


def check_shadows(pilot, scene, camera_height):
    reference, _ = render(pilot, scene, "12")
    shaded, log = render(pilot, scene, "12", "--sun-shadows")
    if "EV100 15" not in log:
        raise RuntimeError(f"Expected the fixed-exposure capture\n{log}")
    center = WIDTH // 2, HEIGHT // 2
    before, after = pixel(reference, *center), pixel(shaded, *center)
    if not (0 < sum(after) <= 0.7 * sum(before)):
        raise RuntimeError(f"Expected a solar shadow with retained ambient light at the center, got {before} to {after}")

    for x in (WIDTH // 4, WIDTH * 3 // 4):
        lit_reference, lit = (pixel(image, x, center[1]) for image in (reference, shaded))
        if max(abs(a - b) for a, b in zip(lit_reference, lit)) > 1:
            raise RuntimeError(f"Unoccluded ground changed at x={x}: {lit_reference} to {lit}")

    print(f"EV100 15 shadow at camera height {camera_height:g} m: {before} to {after} sRGB. Lit ground agrees.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pilot", type=Path, required=True)
    args = parser.parse_args()
    pilot = args.pilot.resolve()
    with tempfile.TemporaryDirectory() as workspace:
        for label, camera_height in (("near", 6), ("overlap", 16.5), ("far", 48)):
            scene = Path(workspace) / f"{label}.gsa"
            write_shadow_scene(scene, camera_height)
            check_shadows(pilot, scene, camera_height)
        beyond = Path(workspace) / "beyond-range.gsa"
        write_shadow_scene(beyond, 110)
        reference, _ = render(pilot, beyond, "12")
        shaded, _ = render(pilot, beyond, "12", "--sun-shadows")
        if pixel(reference, WIDTH // 2, HEIGHT // 2) != pixel(shaded, WIDTH // 2, HEIGHT // 2):
            raise RuntimeError("The solar shadow extended beyond the 100 m range")
        night_scene = Path(workspace) / "near.gsa"
        night, _ = render(pilot, night_scene, "0")
        night_shaded, _ = render(pilot, night_scene, "0", "--sun-shadows")
        if night != night_shaded:
            raise RuntimeError("Solar shadows changed the frame with the sun below the horizon")


if __name__ == "__main__":
    main()
