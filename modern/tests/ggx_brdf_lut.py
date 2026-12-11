# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify the baked GGX split-sum coefficients against direct hemispherical quadrature."""

import argparse
import math
from pathlib import Path
import struct
import subprocess
import tempfile


EXTENT = 128
TEXEL = struct.Struct("<ee")


def smith_lambda(cosine, alpha_squared):
    return (math.sqrt(1 + alpha_squared * (1 - cosine * cosine) / (cosine * cosine)) - 1) / 2


def reference_hemisphere(n_dot_v, roughness, steps):
    # Sample light directions uniformly in N·L and azimuth instead of sampling visible normals.
    alpha_squared = max(roughness ** 2, 0.0025) ** 2
    v_x = math.sqrt(1 - n_dot_v * n_dot_v)
    view_lambda = smith_lambda(n_dot_v, alpha_squared)
    phi_steps = 2 * steps
    phi_stride = math.tau / phi_steps
    cosines = [math.cos((index + 0.5) * phi_stride) for index in range(phi_steps)]
    scale = bias = 0.0
    for index in range(steps):
        n_dot_l = (index + 0.5) / steps
        l_radius = math.sqrt(1 - n_dot_l * n_dot_l)
        masking = 1 / (1 + view_lambda + smith_lambda(n_dot_l, alpha_squared))
        for cos_phi in cosines:
            v_dot_l = v_x * l_radius * cos_phi + n_dot_v * n_dot_l
            v_dot_h = math.sqrt(0.5 * (1 + v_dot_l))
            n_dot_h = (n_dot_v + n_dot_l) / (2 * v_dot_h)
            denominator = 1 + n_dot_h * n_dot_h * (alpha_squared - 1)
            distribution = alpha_squared / (math.pi * denominator * denominator)
            weighted_brdf = distribution * masking / (4 * n_dot_v)
            fresnel = (1 - v_dot_h) ** 5
            scale += (1 - fresnel) * weighted_brdf
            bias += fresnel * weighted_brdf
    solid_angle = phi_stride / steps
    return scale * solid_angle, bias * solid_angle


def max_difference(a, b):
    return max(abs(left - right) for left, right in zip(a, b))


def verify_table(data):
    if len(data) != EXTENT * EXTENT * TEXEL.size:
        raise RuntimeError(f"Unexpected byte count for a 128 x 128 RG16F table: {len(data)}")
    texels = tuple(TEXEL.iter_unpack(data))
    for index, (scale, bias) in enumerate(texels):
        if not (math.isfinite(scale) and math.isfinite(bias) and min(scale, bias) >= 0 and scale + bias <= 1.0005):
            raise RuntimeError(f"Invalid energy at texel {index}: scale {scale}, bias {bias}")

    for x in (31, 63, 127):
        n_dot_v = (x + 0.5) / EXTENT
        fresnel = (1 - n_dot_v) ** 5
        if max_difference(texels[x], (1 - fresnel, fresnel)) > 0.002:
            raise RuntimeError(f"The smooth row disagrees with the mirror Fresnel limit at x={x}: {texels[x]}")

    maximum_error = 0.0
    points = ((0, 70), (15, 52), (39, 47), (63, 63), (94, 85), (127, 63), (0, 127), (127, 127))
    for x, y in points:
        n_dot_v = (x + 0.5) / EXTENT
        roughness = (y + 0.5) / EXTENT
        reference = reference_hemisphere(n_dot_v, roughness, 384)
        coarse = reference_hemisphere(n_dot_v, roughness, 192)
        if max_difference(reference, coarse) > 0.00075:
            raise RuntimeError(f"The reference integral did not converge at ({x}, {y})")
        actual = texels[y * EXTENT + x]
        error = max_difference(actual, reference)
        if error > 0.003:
            raise RuntimeError(f"BRDF table texel ({x}, {y}) gives {actual}, expected {reference}")
        maximum_error = max(error, maximum_error)
    print(f"GGX BRDF maximum absolute channel error across {len(points)} reference texels: {maximum_error:.6f}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baker", type=Path, required=True)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as temporary:
        table = Path(temporary) / "ggx-brdf.rg16f"
        baker = args.baker.resolve()
        subprocess.run([baker, table], check=True, timeout=15)
        first = table.read_bytes()
        subprocess.run([baker, table], check=True, timeout=15)
        if table.read_bytes() != first:
            raise RuntimeError("Two builds of the GGX BRDF table differ")
        verify_table(first)


if __name__ == "__main__":
    main()
