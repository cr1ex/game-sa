# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify the HDR sky and direct-light photometry on independent scenes."""

import argparse
import math
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import zlib


WIDTH, HEIGHT, FOV = 480, 270, 44
PRE_EXPOSURE = 1 / (1.2 * 2 ** 15)
GRAY_CARD_POSITIONS = [(-3, 0, -2), (3, 0, -2), (3, 0, 4), (-3, 0, 4)]
POINT_LIGHT_CD = 120_000


def write_fixture(path, height, vertices, indices, target_height=None, camera_target=None):
    if camera_target is None:
        camera_target = (0, height if target_height is None else target_height, 1)
    camera = struct.pack("<7f", 0, height, 0, *camera_target, FOV)
    geometry = b"".join(struct.pack("<14f", *vertex) for vertex in vertices)
    payload = camera + geometry + struct.pack(f"<{len(indices)}I", *indices)
    header = struct.pack("<8sIIIIQII", b"GSASCENE", 1, len(vertices), len(indices), 56, len(payload),
                         zlib.crc32(payload), 0)
    path.write_bytes(header + payload)


def render(pilot, scene, hour, *flags, width=WIDTH, height=HEIGHT):
    output = scene.with_name(f"{scene.stem}-{hour}.ppm")
    result = subprocess.run([pilot, "--scene-pack", scene, "--width", str(width),
                             "--height", str(height), "--hour", hour, "--time-scale", "0", "--output", output, *flags],
                            cwd=scene.parent, capture_output=True, text=True, timeout=15)
    log = result.stdout + result.stderr
    if result.returncode or re.search(r"validation error|VUID-|SYNC-HAZARD|ERROR / SPEC", log, re.I):
        raise RuntimeError(log)
    header = f"P6\n{width} {height}\n255\n".encode()
    image = output.read_bytes()
    if not image.startswith(header) or len(image) != len(header) + 3 * width * height:
        raise RuntimeError(f"Malformed Vulkan capture at {hour}")
    return image[len(header):], result.stdout


def pixel(image, x, y, width=WIDTH):
    offset = 3 * (y * width + x)
    return tuple(image[offset:offset + 3])


def verify(day, dusk, night):
    # The 57.6° N pilot has a solar elevation of 18.4° at local noon.
    sun_y = round(0.5 * HEIGHT * (1 - math.tan(math.radians(18.4)) / math.tan(math.radians(FOV / 2))))
    disk = {(x, y) for y in range(HEIGHT // 2) for x in range(WIDTH)
            if min(pixel(day, x, y)) >= 247}
    if not 3 <= len(disk) <= 35 or any(abs(x - WIDTH / 2) > 5 or abs(y - sun_y) > 5 for x, y in disk):
        raise RuntimeError(f"Sun disc has unexpected coverage or position at noon (area {len(disk)})")

    day_sky = pixel(day, WIDTH // 3, HEIGHT // 7)
    dusk_sky = pixel(dusk, WIDTH // 3, HEIGHT // 7)
    night_sky = pixel(night, WIDTH // 3, HEIGHT // 7)
    if not (day_sky[2] > day_sky[0] and sum(day_sky) > sum(dusk_sky) > 4 * sum(night_sky) > 0):
        raise RuntimeError(f"Sky did not scatter or darken as expected: {day_sky}, {dusk_sky}, {night_sky}")

    day_panel, dusk_panel, night_panel = (pixel(image, WIDTH // 2, HEIGHT * 4 // 5)
                                          for image in (day, dusk, night))
    # At 16.65 h the direct sun is occluded. The panel still receives the diffuse sky.
    if not sum(day_panel) > sum(dusk_panel) >= sum(night_panel) + 6:
        raise RuntimeError(f"Diffuse sky did not light the twilight panel: {day_panel}, {dusk_panel}, {night_panel}")
    print(f"Solar disc covers {len(disk)} pixels. Diffuse twilight panel {dusk_panel}, night {night_panel}.")


def verify_aerial_perspective(pilot, workspace):
    # Identical red emissive panels at 20 m and 8 km. Both centers are on the horizontal camera plane.
    vertices = []
    for sign, distance in ((-1, 20), (1, 8_000)):
        middle = 0.3 * sign * distance
        half_width = 0.03 * distance
        half_height = 0.004 * distance
        for x, y in ((-half_width, -half_height), (half_width, -half_height),
                     (half_width, half_height), (-half_width, half_height)):
            vertices.append((middle + x, 40 + y, distance, 0, 0, -1, 0, 0, 0, 1, 0, 0.6, 0, 0))
    scene = workspace / "aerial.gsa"
    write_fixture(scene, 40, vertices, (0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6))
    horizontal_offset = round(0.3 * HEIGHT / (2 * math.tan(math.radians(FOV / 2))))
    day, night = (render(pilot, scene, hour)[0] for hour in ("12", "0"))
    near_x, far_x = WIDTH // 2 + horizontal_offset, WIDTH // 2 - horizontal_offset
    near_day, far_day = pixel(day, near_x, HEIGHT // 2), pixel(day, far_x, HEIGHT // 2)
    near_night, far_night = pixel(night, near_x, HEIGHT // 2), pixel(night, far_x, HEIGHT // 2)
    if not (near_night[0] >= 100 and far_night[0] <= near_night[0] - 3 and far_day[2] >= near_day[2] + 8):
        raise RuntimeError(f"Aerial perspective: near/far day {near_day}/{far_day}, night {near_night}/{far_night}")
    print(f"Aerial perspective: blue rises {near_day[2]} to {far_day[2]} by day, "
          f"emissive red falls {near_night[0]} to {far_night[0]} at night.")


def pre_exposed_rgb(rgb):
    linear = []
    for channel in rgb:
        value = channel / 255.0
        mapped = value / 12.92 if value <= 0.04045 else ((value + 0.055) / 1.055) ** 2.4
        if mapped >= 1.0:
            raise RuntimeError(f"Clipped gray reference patch {rgb}")
        linear.append(mapped / (1 - mapped))
    return linear


def linear_luminance(rgb):
    return sum(value * weight for value, weight in zip(rgb, (0.2126, 0.7152, 0.0722)))


def exposure_report(log, width=WIDTH, height=HEIGHT):
    target = re.search(r"^HDR luminance (\S+) cd/m\^2, target EV100 (\S+)$", log, re.M)
    histogram = re.search(r"^HDR histogram((?: \d+)+)$", log, re.M)
    if not (target and histogram):
        raise RuntimeError(f"Missing HDR exposure report\n{log}")
    bins = tuple(map(int, histogram[1].split()))
    samples = (width - 2 * (width // 4)) * (height - 2 * (height // 4))
    if len(bins) != 64 or sum(bins) != samples:
        raise RuntimeError(f"Unexpected HDR histogram coverage: {bins}")
    luminance, ev100 = map(float, target.groups())
    return luminance, ev100, bins


def gray_vertices(positions, reflectance=0.18, emissive_luminance=0.0):
    emissive = emissive_luminance * PRE_EXPOSURE
    return [(*position, 0, 1, 0, reflectance, reflectance, reflectance, 1, 0, emissive, emissive, emissive)
            for position in positions]


def write_gray_card(path):
    write_fixture(path, 4, gray_vertices(GRAY_CARD_POSITIONS), (0, 2, 1, 0, 3, 2), target_height=0)


def point_light_above_card(height, kelvin=None):
    args = ("--point-light", "0", str(height), "1", str(POINT_LIGHT_CD))
    return (*args, "--point-light-kelvin", str(kelvin)) if kelvin is not None else args


def verify_point_light_temperature(pilot, scene, baseline, neutral_luminance):
    # CIE Illuminant A at 2856 K and a near-neutral blackbody at 6500 K.
    for kelvin, expected_xy in ((2856, (0.44757, 0.40745)), (6500, (0.31349, 0.32366))):
        image, _ = render(pilot, scene, "0", *point_light_above_card(1, kelvin))
        rgb = pixel(image, WIDTH // 2, HEIGHT // 2)
        red, green, blue = pre_exposed_rgb(rgb)
        y = linear_luminance((red, green, blue))
        luminance = (y - baseline) / PRE_EXPOSURE
        if not math.isclose(luminance, neutral_luminance, rel_tol=0.025):
            raise RuntimeError(f"{kelvin} K changed luminance from {neutral_luminance:g} to {luminance:g} cd/m²")

        x = 0.4124 * red + 0.3576 * green + 0.1805 * blue
        z = 0.0193 * red + 0.1192 * green + 0.9505 * blue
        total = x + y + z
        chromaticity = (x / total, y / total)
        if any(abs(actual - expected) > 0.004 for actual, expected in zip(chromaticity, expected_xy)):
            raise RuntimeError(f"{kelvin} K gray card gives xy {chromaticity}, expected {expected_xy}")
        print(f"Point light {kelvin} K: {rgb} sRGB, xy ({chromaticity[0]:.5f}, {chromaticity[1]:.5f}), "
              f"{luminance:.1f} cd/m² vs neutral {neutral_luminance:.1f}.")


def verify_point_light(pilot, scene):
    night, _ = render(pilot, scene, "0")
    center = WIDTH // 2, HEIGHT // 2
    baseline = linear_luminance(pre_exposed_rgb(pixel(night, *center)))
    luminances = []
    for distance in (1, 2):
        image, log = render(pilot, scene, "0", *point_light_above_card(distance))
        if "EV100 15" not in log:
            raise RuntimeError(f"Expected fixed exposure for point-light calibration\n{log}")
        rgb = pixel(image, *center)
        luminance = (linear_luminance(pre_exposed_rgb(rgb)) - baseline) / PRE_EXPOSURE
        # Normal incidence on rough dielectric: Fresnel-weighted Lambert plus GGX with Smith visibility 1/4.
        expected = (0.96 * 0.18 + 0.04 / 4) * POINT_LIGHT_CD / (math.pi * distance ** 2)
        if not math.isclose(luminance, expected, rel_tol=0.05):
            raise RuntimeError(f"Point light at {distance} m gives {luminance:g} cd/m² from {rgb}, expected {expected:g}")
        luminances.append(luminance)
        print(f"{POINT_LIGHT_CD} cd at {distance} m: gray card {luminance:.1f} cd/m² (expected {expected:.1f}).")

    ratio = luminances[0] / luminances[1]
    if not math.isclose(ratio, 4, rel_tol=0.06):
        raise RuntimeError(f"Point light failed the inverse-square test: {ratio:.3f}:1")
    below, _ = render(pilot, scene, "0", *point_light_above_card(-1))
    if below != night:
        raise RuntimeError("A point light below the gray card lit its upper face")
    print(f"Point-light inverse-square ratio {ratio:.3f}:1. Back-facing card agrees with the unlit capture.")
    verify_point_light_temperature(pilot, scene, baseline, luminances[0])


def verify_spot_cone(pilot, scene):
    # The center pixel of an odd-sized capture lies on the ray aimed at (0, 0, 1).
    width, height = WIDTH + 1, HEIGHT + 1

    def center_luminance(*flags):
        image, log = render(pilot, scene, "0", *flags, width=width, height=height)
        if "EV100 15" not in log:
            raise RuntimeError(f"Expected fixed exposure for spotlight calibration\n{log}")
        return linear_luminance(pre_exposed_rgb(pixel(image, width // 2, height // 2, width)))

    dark = center_luminance()
    point_light = point_light_above_card(1)
    isotropic = center_luminance(*point_light) - dark
    if isotropic <= 0:
        raise RuntimeError("The isotropic light did not illuminate the reference receiver")

    inner, outer = 15, 40
    inner_cosine, outer_cosine = (math.cos(math.radians(angle)) for angle in (inner, outer))
    angles_and_responses = [(0.0, 1.0), (10.0, 1.0)]
    for fraction, expected in ((0.75, 0.84375), (0.5, 0.5), (0.25, 0.15625)):
        cosine = outer_cosine + fraction * (inner_cosine - outer_cosine)
        angles_and_responses.append((math.degrees(math.acos(cosine)), expected))
    angles_and_responses.append((50.0, 0.0))

    for angle, expected in angles_and_responses:
        radians = math.radians(angle)
        cone = ("--spot-cone", str(2 * math.sin(radians)), str(-2 * math.cos(radians)), "0", str(inner), str(outer))
        ratio = (center_luminance(*point_light, *cone) - dark) / isotropic
        if not math.isclose(ratio, expected, abs_tol=0.015) or (expected == 0 and ratio != 0):
            raise RuntimeError(f"Spotlight at {angle:.2f} degrees gives ratio {ratio:.3f}, expected {expected:.3f}")
        print(f"Spotlight at {angle:.2f} degrees: gray-card contribution {ratio:.3f} (expected {expected:.3f}).")


def write_night_meter(path):
    # At midnight a 3.2 cd/m² card remains representable in FP16 and quantizes to black in the 8-bit preview.
    # A bright patch occupies less than the upper 10% trimmed from the histogram.
    highlight = [(0.25, 0.001, 0.85), (0.55, 0.001, 0.85),
                 (0.55, 0.001, 1.15), (0.25, 0.001, 1.15)]
    vertices = gray_vertices(GRAY_CARD_POSITIONS, 0.0, 3.2) + gray_vertices(highlight, 0.0, 1_000.0)
    write_fixture(path, 4, vertices, (0, 2, 1, 0, 3, 2, 4, 6, 5, 4, 7, 6), target_height=0)


def verify_night_meter(pilot, workspace):
    scene = workspace / "night-meter.gsa"
    write_night_meter(scene)
    image, log = render(pilot, scene, "0", "--measure-exposure")
    luminance, ev100, bins = exposure_report(log)
    # 3.2 lies in bin 27 centered at log2(L) = 1.75. Its calibrated exposure is 1.75 + 3.
    bright = sum(bins[28:])
    if not (0 < bright < sum(bins) / 10 and bins[27] == sum(bins) - bright and
            math.isclose(luminance, 2 ** 1.75, abs_tol=0.001) and math.isclose(ev100, 4.75, abs_tol=0.01) and
            pixel(image, WIDTH // 2, HEIGHT // 2) == (0, 0, 0)):
        raise RuntimeError(f"Night HDR metering or highlight trimming failed: {luminance}, EV100 {ev100}, {bins}")
    print(f"Night card in HDR: {luminance:g} cd/m², target EV100 {ev100:g}, trimmed {bright} highlight samples.")


def verify_photometry(pilot, workspace):
    # A close horizontal card and a near-normal view keep distance haze and grazing glints small.
    scene = workspace / "gray-card.gsa"
    write_gray_card(scene)
    measurements = []
    targets = []
    for hour in ("12", "8", "0"):
        image, log = render(pilot, scene, hour, "--measure-exposure")
        if hour == "12" and image != render(pilot, scene, hour)[0]:
            raise RuntimeError("Exposure metering changed the fixed-exposure capture")
        match = re.search(
            r"Direct solar illuminance at camera height (\S+) lx normal, (\S+) lx horizontal, EV100 15\b", log)
        if not match:
            raise RuntimeError(f"Missing fixed-exposure photometry at {hour}\n{log}")
        normal_lux, horizontal_lux = map(float, match.groups())
        gray = pixel(image, WIDTH // 2, HEIGHT // 2)
        luminance, ev100, _ = exposure_report(log)
        targets.append(ev100)
        measurements.append((normal_lux, horizontal_lux, linear_luminance(pre_exposed_rgb(gray))))
        print(f"Gray card at {hour} h: {gray} sRGB, {normal_lux:g} lx normal, {horizontal_lux:g} lx horizontal.")
        print(f"HDR meter at {hour} h: {luminance:g} cd/m², target EV100 {ev100:g}.")
    (noon_normal, noon_lux, noon_gray), (low_normal, low_lux, low_gray), (night_normal, night_lux, night_gray) = measurements
    if not (noon_normal > low_normal > night_normal == 0 and noon_lux > low_lux > night_lux == 0):
        raise RuntimeError(f"Unexpected direct solar illuminance: {measurements}")
    # Lambertian direct luminance with the dielectric Fresnel factor and the fixed exposure.
    # The rendered card adds the GGX specular term and the diffuse sky.
    direct_gray = 0.18 * 0.96 * noon_lux * PRE_EXPOSURE / math.pi
    if not (0.9 * direct_gray < noon_gray < 2.5 * direct_gray and noon_gray > low_gray > night_gray):
        raise RuntimeError(f"Unexpected pre-exposed gray card luminance: {measurements}, direct term {direct_gray}")
    # Check the noon estimate independently against the inverse tone curve at the center of the card.
    expected_noon_ev = math.log2(8 * noon_gray / PRE_EXPOSURE)
    if not (abs(targets[0] - expected_noon_ev) <= 0.4 and targets[0] > targets[1] > targets[2] and
            -8 < targets[2] < 6 and night_gray == 0):
        raise RuntimeError(f"Unexpected exposure targets: {targets}, expected noon EV100 {expected_noon_ev}")
    verify_point_light(pilot, scene)
    verify_spot_cone(pilot, scene)
    verify_night_meter(pilot, workspace)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pilot", type=Path, required=True)
    args = parser.parse_args()
    pilot = args.pilot.resolve()
    with tempfile.TemporaryDirectory() as work:
        workspace = Path(work)
        scene = workspace / "sky.gsa"
        positions = [(-2, 7, 2), (2, 7, 2), (2, 7, 6), (-2, 7, 6)]
        vertices = [(*position, 0, 1, 0, 0.75, 0.75, 0.75, 0.9, 0, 0, 0, 0) for position in positions]
        write_fixture(scene, 8, vertices, (0, 2, 1, 0, 3, 2))
        verify(*(render(pilot, scene, hour)[0] for hour in ("12", "16.65", "0")))
        verify_aerial_perspective(pilot, workspace)
        verify_photometry(pilot, workspace)


if __name__ == "__main__":
    main()
