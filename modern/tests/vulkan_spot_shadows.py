# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify perspective spotlight occlusion and its composition with solar shadows."""

import argparse
from pathlib import Path
import tempfile

from vulkan_atmosphere import HEIGHT, WIDTH, gray_vertices, pixel, render, write_fixture


SPOTLIGHT = ("--point-light", "0", "2", "3", "600000", "--point-light-kelvin", "2856",
             "--spot-cone", "0", "-1", "-1", "22", "40")
SOLAR_SHADOW_Y = 0.875  # Normalized image row under the blocker at noon.


def write_spot_shadow_scene(path):
    ground = [(-4, 0, -2), (4, 0, -2), (4, 0, 6), (-4, 0, 6)]
    # The beam passes through (0, 0.6, 1.6) to the card at (0, 0, 1).
    # At noon the same blocker casts a separate solar shadow toward the bottom of the frame.
    blocker = [(x, 0.6, z) for x, z in ((-0.24, 1.4), (0.24, 1.4), (0.24, 1.8), (-0.24, 1.8))]
    write_fixture(path, 4, gray_vertices(ground + blocker),
                  (0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6), target_height=0)


def verify(pilot, scene, hour, *solar_flags):
    environment, _ = render(pilot, scene, hour, *solar_flags)
    lit, _ = render(pilot, scene, hour, *solar_flags, *SPOTLIGHT)
    shadowed, log = render(pilot, scene, hour, *solar_flags, *SPOTLIGHT, "--spot-shadows")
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
    if solar_flags:
        spot_only, _ = render(pilot, scene, hour, *SPOTLIGHT, "--spot-shadows")
        y = int(HEIGHT * SOLAR_SHADOW_Y)
        unshadowed_sun, solar_shadow = (pixel(image, center, y) for image in (spot_only, shadowed))
        if sum(unshadowed_sun) - sum(solar_shadow) < 20:
            raise RuntimeError(f"The solar cascade failed to cast a distinct shadow: {unshadowed_sun} to {solar_shadow}")
        print(f"Separate solar shadow at {hour} h: sRGB {unshadowed_sun} to {solar_shadow}.")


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
