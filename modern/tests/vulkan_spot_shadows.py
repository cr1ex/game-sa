# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify perspective spotlight occlusion and its composition with solar shadows."""

import argparse
from pathlib import Path
import tempfile

from vulkan_atmosphere import HEIGHT, WIDTH, gray_vertices, pixel, render, write_fixture


def write_spot_shadow_scene(path):
    ground = [(-4, 0, -2), (4, 0, -2), (4, 0, 6), (-4, 0, 6)]
    # The beam travels from (0, 2, 3) through the blocker at (0, 1, 2) to the card at (0, 0, 1).
    blocker = [(x, 1, z) for x, z in ((-0.24, 1.8), (0.24, 1.8), (0.24, 2.2), (-0.24, 2.2))]
    write_fixture(path, 4, gray_vertices(ground + blocker),
                  (0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6), target_height=0)


def verify(pilot, scene, hour, *solar_flags):
    spotlight = ("--point-light", "0", "2", "3", "600000", "--point-light-kelvin", "2856",
                 "--spot-cone", "0", "-1", "-1", "22", "40")
    environment, _ = render(pilot, scene, hour, *solar_flags)
    lit, _ = render(pilot, scene, hour, *solar_flags, *spotlight)
    shadowed, log = render(pilot, scene, hour, *solar_flags, *spotlight, "--spot-shadows")
    if "EV100 15" not in log:
        raise RuntimeError(f"Expected fixed exposure for the spotlight shadow test\n{log}")

    center = WIDTH // 2
    y = HEIGHT // 2
    background, before, after = (pixel(image, center, y) for image in (environment, lit, shadowed))
    if sum(before) - sum(background) < 45 or max(abs(a - b) for a, b in zip(after, background)) > 1:
        raise RuntimeError(f"At {hour} h the blocker failed to remove only the spotlight: "
                           f"reference {background}, lit {before}, shadowed {after}")

    for x in (center - 65, center + 65):
        open_background, open_lit, open_shadowed = (pixel(image, x, y) for image in (environment, lit, shadowed))
        if (sum(open_lit) - sum(open_background) < 30 or
                max(abs(a - b) for a, b in zip(open_lit, open_shadowed)) > 1):
            raise RuntimeError(f"The spotlight shadow changed open ground at {hour} h and x={x}: "
                               f"{open_lit} to {open_shadowed}, reference {open_background}")

    print(f"Spotlight shadow at {hour} h: centered sRGB {before} to {after}, "
          f"environment {background}, open ground {open_lit} to {open_shadowed}.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pilot", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temporary:
        scene = Path(temporary) / "spot-blocker.gsa"
        write_spot_shadow_scene(scene)
        verify(args.pilot.resolve(), scene, "0")
        verify(args.pilot.resolve(), scene, "12", "--sun-shadows")


if __name__ == "__main__":
    main()
