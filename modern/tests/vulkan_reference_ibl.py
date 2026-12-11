# SPDX-License-Identifier: GPL-3.0-or-later
"""Compare Vulkan's reflected radiance with CPU interpolation of the baked BRDF table."""

import argparse
import math
from pathlib import Path
import subprocess
import tempfile

from ggx_brdf_lut import EXTENT, TEXEL
from vulkan_atmosphere import GRAY_CARD_POSITIONS, PRE_EXPOSURE, pixel, pre_exposed_rgb, render, write_fixture


METAL = (0.72, 0.46, 0.26)
LUMINANCE_CD_M2 = 24_000
WIDTH, HEIGHT = 257, 145  # The middle pixel lies on the camera's target ray.


def sample_brdf(data, n_dot_v, roughness):
    x, y = (max(0, min(EXTENT - 1, coordinate * EXTENT - 0.5)) for coordinate in (n_dot_v, roughness))
    first_x, first_y = int(x), int(y)
    scale = bias = 0.0
    for row, wy in ((first_y, 1 - (y - first_y)), (min(first_y + 1, EXTENT - 1), y - first_y)):
        for column, wx in ((first_x, 1 - (x - first_x)), (min(first_x + 1, EXTENT - 1), x - first_x)):
            a, b = TEXEL.unpack_from(data, (row * EXTENT + column) * TEXEL.size)
            scale += wx * wy * a
            bias += wx * wy * b
    return scale, bias


def check_metal(pilot, scene, table, data, height, roughness):
    vertices = [(*position, 0, 1, 0, *METAL, roughness, 1, 0, 0, 0) for position in GRAY_CARD_POSITIONS]
    write_fixture(scene, height, vertices, (0, 2, 1, 0, 3, 2), target_height=0)
    n_dot_v = height / math.hypot(height, 1)
    scale, bias = sample_brdf(data, n_dot_v, roughness)
    expected = tuple((f0 * scale + bias) * LUMINANCE_CD_M2 * PRE_EXPOSURE for f0 in METAL)

    capture, log = render(pilot, scene, "0", "--ibl-reference", table, str(LUMINANCE_CD_M2), width=WIDTH, height=HEIGHT)
    if "EV100 15" not in log:
        raise RuntimeError(f"Expected fixed exposure for the IBL capture\n{log}")
    center = pixel(capture, WIDTH // 2, HEIGHT // 2, WIDTH)
    observed = pre_exposed_rgb(center)
    if not all(math.isclose(a, b, rel_tol=0.025, abs_tol=0.001) for a, b in zip(observed, expected)):
        raise RuntimeError(f"IBL at N·V={n_dot_v:.4f}, roughness {roughness}: {observed}, expected {expected}")
    error = max(abs(a - b) for a, b in zip(observed, expected))
    print(f"Reference IBL roughness {roughness:g}, N·V {n_dot_v:.4f}: sRGB {center}, "
          f"maximum pre-exposed RGB error {error:.5f}.")


def check_invalid_tables(pilot, workspace, data):
    invalid = workspace / "invalid.rg16f"
    output = workspace / "invalid.ppm"
    for content, diagnostic in ((data[:-1], "must contain exactly"),
                                (TEXEL.pack(math.nan, 0) + data[TEXEL.size:], "Invalid GGX BRDF coefficients")):
        invalid.write_bytes(content)
        result = subprocess.run([pilot, "--width", "64", "--height", "64", "--output", output,
                                 "--ibl-reference", invalid, str(LUMINANCE_CD_M2)],
                                cwd=workspace, capture_output=True, text=True, timeout=10)
        if result.returncode != 1 or diagnostic not in result.stderr or output.exists():
            raise RuntimeError(f"Expected invalid table to fail before capture\n{result.stdout}{result.stderr}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pilot", type=Path, required=True)
    parser.add_argument("--baker", type=Path, required=True)
    args = parser.parse_args()
    pilot = args.pilot.resolve()
    with tempfile.TemporaryDirectory() as temporary:
        workspace = Path(temporary)
        table = workspace / "ggx-brdf.rg16f"
        subprocess.run([args.baker.resolve(), table], cwd=workspace, check=True, timeout=15)
        data = table.read_bytes()
        scene = workspace / "metal.gsa"
        for height in (0.5, 4.0):
            for roughness in (0.0, 0.87):
                check_metal(pilot, scene, table, data, height, roughness)

        baseline, _ = render(pilot, scene, "0", width=WIDTH, height=HEIGHT)
        dark_reference, _ = render(pilot, scene, "0", "--ibl-reference", table, "0", width=WIDTH, height=HEIGHT)
        if baseline != dark_reference:
            raise RuntimeError("Zero environment radiance changed the reference frame")
        check_invalid_tables(pilot, workspace, data)


if __name__ == "__main__":
    main()
