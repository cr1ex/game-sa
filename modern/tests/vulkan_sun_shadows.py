#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare direct sunlight with a raised caster outside the camera view."""

import argparse
import math
from pathlib import Path
import tempfile

from vulkan_atmosphere import HEIGHT, WIDTH, gray_vertices, pixel, render, write_fixture


def write_shadow_scene(path):
    ground = [(-8, 0, -8), (8, 0, -8), (8, 0, 12), (-8, 0, 12)]
    height = 1.2
    # The noon sun is 18.4 degrees above the horizon in the pilot. The shadow is centered at (0, 0, 1).
    cast_distance = height / math.tan(math.radians(18.4))
    center = 1 + cast_distance
    caster = [(-0.85, height, center - 0.55), (0.85, height, center - 0.55),
              (0.85, height, center + 0.55), (-0.85, height, center + 0.55)]
    write_fixture(path, 6, gray_vertices(ground + caster), (0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6), target_height=0)


def check_shadows(pilot, scene):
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

    night, _ = render(pilot, scene, "0")
    night_shaded, _ = render(pilot, scene, "0", "--sun-shadows")
    if night != night_shaded:
        raise RuntimeError("Solar shadows changed the frame with the sun below the horizon")
    print(f"EV100 15 shadow center {before} to {after} sRGB. Lit ground and night reference agree.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pilot", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as workspace:
        scene = Path(workspace) / "sun-shadow.gsa"
        write_shadow_scene(scene)
        check_shadows(args.pilot.resolve(), scene)


if __name__ == "__main__":
    main()
