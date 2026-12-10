# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify Vulkan presentation and swapchain retirement on an isolated X11 server."""

import argparse
import ctypes as c
import math
import os
from pathlib import Path
import re
import select
import subprocess
import sys
import tempfile
import time

from vulkan_atmosphere import (
    HEIGHT, WIDTH, exposure_report, pixel, point_light_above_card, render, write_gray_card, write_night_meter,
)
from vulkan_spot_shadows import SOLAR_SHADOW_Y, SPOTLIGHT, write_spot_shadow_scene
from vulkan_sun_shadows import write_shadow_scene


class ClientMessage(c.Structure):
    _fields_ = [
        ("type", c.c_int), ("serial", c.c_ulong), ("send_event", c.c_int),
        ("display", c.c_void_p), ("window", c.c_ulong), ("message_type", c.c_ulong),
        ("format", c.c_int), ("data", c.c_long * 5),
    ]


class Event(c.Union):
    _fields_ = [("client", ClientMessage), ("pad", c.c_long * 24)]


class X11:
    def __init__(self):
        x11 = c.CDLL("libX11.so.6")

        def bind(name, result, *arguments):
            function = getattr(x11, name)
            function.restype = result
            function.argtypes = arguments
            return function

        display, window, integer = c.c_void_p, c.c_ulong, c.c_int
        window_out = c.POINTER(window)
        self.open = bind("XOpenDisplay", display, c.c_char_p)
        self.close = bind("XCloseDisplay", integer, display)
        self.root = bind("XDefaultRootWindow", window, display)
        self.query_tree = bind("XQueryTree", integer, display, window, window_out, window_out,
                               c.POINTER(window_out), c.POINTER(c.c_uint))
        self.fetch_name = bind("XFetchName", integer, display, window, c.POINTER(c.c_char_p))
        self.free = bind("XFree", integer, c.c_void_p)
        self.resize = bind("XResizeWindow", integer, display, window, c.c_uint, c.c_uint)
        self.hide = bind("XUnmapWindow", integer, display, window)
        self.show = bind("XMapWindow", integer, display, window)
        self.sync = bind("XSync", integer, display, integer)
        self.atom = bind("XInternAtom", c.c_ulong, display, c.c_char_p, integer)
        self.send = bind("XSendEvent", integer, display, window, integer, c.c_long, c.POINTER(Event))
        self.get_image = bind("XGetImage", c.c_void_p, display, window, integer, integer,
                              c.c_uint, c.c_uint, c.c_ulong, integer)
        self.pixel = bind("XGetPixel", c.c_ulong, c.c_void_p, integer, integer)
        self.destroy_image = bind("XDestroyImage", integer, c.c_void_p)

    def find_pilot(self, display):
        root, parent, count = c.c_ulong(), c.c_ulong(), c.c_uint()
        children = c.POINTER(c.c_ulong)()
        if not self.query_tree(display, self.root(display), c.byref(root), c.byref(parent),
                               c.byref(children), c.byref(count)):
            return None
        try:
            for window in children[:count.value]:
                name = c.c_char_p()
                if self.fetch_name(display, window, c.byref(name)):
                    try:
                        if name.value == b"game-sa world pilot":
                            return window
                    finally:
                        self.free(name)
        finally:
            self.free(children)

    def close_pilot(self, display, window):
        wm_protocols = self.atom(display, b"WM_PROTOCOLS", 0)
        delete = self.atom(display, b"WM_DELETE_WINDOW", 0)
        message = Event()
        message.client = ClientMessage(33, 0, 1, display, window, wm_protocols, 32, (c.c_long * 5)(delete))
        if not self.send(display, window, 0, 0, c.byref(message)):
            raise RuntimeError("Could not send WM_DELETE_WINDOW")
        self.sync(display, 0)


PRESENTED = re.compile(r"Presented swapchain (\d+) for drawable (\d+) x (\d+)")
METER_REPORT = re.compile(r"^HDR luminance [^\n]+\nHDR histogram(?: \d+){64}\nHDR applied EV100 \S+\n", re.M)


def await_result(get, detail, app, log):
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline and app.poll() is None:
        found = get()
        if found is not None:
            return found
        time.sleep(0.03)
    raise RuntimeError(f"{detail}. Pilot exit status {app.poll()}\n{log.read_text()}")


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=3)


def read_preview(preview, width, height):
    header = f"P6\n{width} {height}\n255\n".encode()
    data = preview.read_bytes()
    if not data.startswith(header) or len(data) != len(header) + 3 * width * height:
        raise RuntimeError("Unexpected capture dimensions")
    data = data[len(header):]
    peak_offset = max(range(0, len(data), 3), key=data.__getitem__)
    return data, peak_offset


def compare_window(x11, display, window, reference, width, height, probes):
    data, peak_offset = reference
    image = x11.get_image(display, window, 0, 0, width, height, c.c_ulong(-1), 2)
    if not image:
        return None

    def rgb_at(x, y):
        texel = x11.pixel(image, x, y)
        return tuple((texel >> shift) & 255 for shift in (16, 8, 0))

    colors, total_difference, channels = set(), 0, 0
    try:
        for u, v in probes:
            x, y = int(u * width), int(v * height)
            if max(abs(a - b) for a, b in zip(rgb_at(x, y), pixel(data, x, y, width))) > 2:
                return None
        for y in range(3, height, 7):
            for x in range(3, width, 7):
                rgb = rgb_at(x, y)
                colors.add(rgb)
                offset = 3 * (y * width + x)
                total_difference += sum(abs(a - b) for a, b in zip(rgb, data[offset:offset + 3]))
                channels += 3
        peak_y, peak_x = divmod(peak_offset // 3, width)
        red_at_peak = (x11.pixel(image, peak_x, peak_y) >> 16) & 255
    finally:
        x11.destroy_image(image)
    difference = total_difference / channels
    peak_error = abs(red_at_peak - data[peak_offset])
    return difference if len(colors) >= 2 and difference <= 1.5 and peak_error <= 5 else None


def start_window(command, workspace, env, log):
    with log.open("wb") as stream:
        return subprocess.Popen([*command, "--window"], cwd=workspace, env=env, stdout=stream, stderr=subprocess.STDOUT)


def check_close(x11, display, window, app, log):
    x11.close_pilot(display, window)
    status = app.wait(timeout=10)
    output = log.read_text()
    if status != 0 or re.search(r"validation error|VUID-|SYNC-HAZARD|ERROR / SPEC", output, re.I):
        raise RuntimeError(f"Vulkan presentation failed (exit {status})\n{output}")


def check_frozen_presentation(command, workspace, env, display, x11, hour, resizes=0, probes=()):
    command = [*command, "--hour", hour, "--time-scale", "0"]
    preview = workspace / "reference.ppm"

    def capture(width, height):
        subprocess.run([*command, "--width", str(width), "--height", str(height), "--output", preview],
                       cwd=workspace, env=env, check=True, timeout=15)
        return read_preview(preview, width, height)

    reference = capture(480, 270)
    log = workspace / "presentation.log"
    app = start_window(command, workspace, env, log)
    features = ("--sun-shadows", "--point-light", "--point-light-kelvin", "--spot-cone", "--spot-shadows")
    label = "".join(f" {flag}" for flag in features if flag in command)

    def latest_drawable():
        draws = PRESENTED.findall(log.read_text())
        return tuple(map(int, draws[-1])) if draws else None

    def expect_drawable(width, height, previous=0):
        def checked():
            draw = latest_drawable()
            return draw[0] if draw and draw[0] > previous and draw[1:] == (width, height) else None
        return await_result(checked, f"No swapchain output for {width} x {height}", app, log)

    def expect_pixels(reference, width, height):
        return await_result(lambda: compare_window(x11, display, window, reference, width, height, probes),
                            f"Presented pixels disagree with the offscreen capture at {width} x {height}", app, log)

    try:
        generation = expect_drawable(480, 270)
        window = await_result(lambda: x11.find_pilot(display), "SDL window did not appear", app, log)
        x11.sync(display, 0)
        difference = expect_pixels(reference, 480, 270)
        print(f"GPU presentation{label} at {hour} h agrees with offscreen capture, mean error {difference:.4f}/255")
        if not resizes:
            check_close(x11, display, window, app, log)
            return
        for i in range(resizes):
            width, height = (440, 265) if i % 2 == 0 else (510, 280)
            x11.resize(display, window, width, height)
            x11.sync(display, 0)
            generation = expect_drawable(width, height, generation)

        x11.hide(display, window)
        x11.sync(display, 0)
        x11.resize(display, window, 490, 300)
        x11.sync(display, 0)
        time.sleep(0.2)
        if latest_drawable()[0] != generation:
            raise RuntimeError("Swapchain presented while the window was hidden")
        x11.show(display, window)
        x11.sync(display, 0)
        expect_drawable(490, 300, generation)
        restored_reference = capture(490, 300)
        difference = expect_pixels(restored_reference, 490, 300)

        check_close(x11, display, window, app, log)
        print(f"{resizes} resizes, hide and restore{label} passed, mean error {difference:.4f}/255")
    finally:
        stop(app)


def check_sky_update(command, workspace, env, display, x11):
    log = workspace / "accelerated-sky.log"
    app = start_window([*command, "--hour", "16", "--time-scale", "3600"], workspace, env, log)
    try:
        await_result(lambda: PRESENTED.search(log.read_text()), "No initial accelerated-sky frame", app, log)
        window = await_result(lambda: x11.find_pilot(display), "SDL window did not appear", app, log)

        def red_sky():
            image = x11.get_image(display, window, 20, 2, 240, 14, c.c_ulong(-1), 2)
            if not image:
                return None
            try:
                return sum((x11.pixel(image, x, 8) >> 16) & 255 for x in range(0, 240, 12)) / 20
            finally:
                x11.destroy_image(image)

        def bright():
            level = red_sky()
            return level if level is not None and level >= 20 else None

        initial = await_result(bright, "Sky never brightened before sunset", app, log)

        def darkened():
            level = red_sky()
            return level if level is not None and level < initial * 0.5 else None

        later = await_result(darkened, "Sky lookup did not update across sunset", app, log)
        check_close(x11, display, window, app, log)
        print(f"Presented sky updated across the accelerated sunset ({initial:.1f} to {later:.1f}).")
    finally:
        stop(app)


def check_shadow_motion(command, workspace, env, display, x11):
    log = workspace / "moving-shadow.log"
    app = start_window([*command, "--hour", "12", "--time-scale", "1800"], workspace, env, log)
    try:
        await_result(lambda: PRESENTED.search(log.read_text()), "No initial shadow frame", app, log)
        window = await_result(lambda: x11.find_pilot(display), "SDL window did not appear", app, log)

        def sample_shadow(left_is_lit):
            # Sample two receivers from the same presented frame. The caster crosses them as the sun moves.
            left, center = 170, 240
            image = x11.get_image(display, window, left, 135, center - left + 1, 1, c.c_ulong(-1), 2)
            if not image:
                return None
            try:
                texels = (x11.pixel(image, offset, 0) for offset in (0, center - left))
                left_level, center_level = (sum((texel >> shift) & 255 for shift in (16, 8, 0)) for texel in texels)
            finally:
                x11.destroy_image(image)
            contrast = left_level - center_level
            if (contrast if left_is_lit else -contrast) >= 40:
                return left_level, center_level

        initial = await_result(lambda: sample_shadow(True), "No initial solar shadow on the center receiver", app, log)
        later = await_result(lambda: sample_shadow(False), "Solar shadow did not move to the left receiver", app, log)
        check_close(x11, display, window, app, log)
        print(f"Solar shadow moved from center to left, RGB sums (left, center) {initial} to {later}")
    finally:
        stop(app)


def check_exposure_meter(pilot, scene, env, display, x11, hour, resize):
    workspace = scene.parent
    command = [pilot, "--scene-pack", scene, "--width", str(WIDTH), "--height", str(HEIGHT),
               "--hour", hour, "--time-scale", "0", "--measure-exposure"]
    log = workspace / "window-meter.log"
    app = start_window(command, workspace, env, log)

    def compare_meter(sequence, width, height):
        def report():
            matches = METER_REPORT.findall(log.read_text())
            return matches[sequence] if len(matches) > sequence else None

        measured = await_result(report, "Missing GPU exposure report", app, log)
        _, reference = render(pilot, scene, hour, "--measure-exposure", width=width, height=height)
        gpu_luminance, gpu_ev, gpu_bins = exposure_report(measured, width, height)
        cpu_luminance, cpu_ev, cpu_bins = exposure_report(reference, width, height)
        if gpu_bins != cpu_bins or abs(gpu_ev - cpu_ev) > 0.001 or not math.isclose(
                gpu_luminance, cpu_luminance, rel_tol=0.001):
            raise RuntimeError(f"Exposure meter mismatch at {hour} h, {width}x{height}: "
                               f"GPU {gpu_ev} EV {gpu_bins}, CPU {cpu_ev} EV {cpu_bins}")
        if not measured.endswith("HDR applied EV100 15\n"):
            raise RuntimeError(f"Meter-only mode changed the fixed exposure\n{measured}")
        print(f"GPU and CPU HDR meters agree at {hour} h, {width}x{height}: "
              f"{sum(gpu_bins)} samples, EV100 {gpu_ev:g}.")

    try:
        window = await_result(lambda: x11.find_pilot(display), "SDL window did not appear", app, log)
        compare_meter(0, WIDTH, HEIGHT)
        if resize:
            width, height = WIDTH + 3, HEIGHT + 5
            x11.resize(display, window, width, height)
            x11.sync(display, 0)
            compare_meter(1, width, height)
        check_close(x11, display, window, app, log)
    finally:
        stop(app)


def check_adaptive_sunset(pilot, scene, env, display, x11):
    workspace = scene.parent
    command = [pilot, "--scene-pack", scene, "--width", str(WIDTH), "--height", str(HEIGHT),
               "--hour", "15", "--time-scale", "3600", "--auto-exposure", "--measure-exposure"]
    log = workspace / "adaptive-exposure.log"
    app = start_window(command, workspace, env, log)

    def meter(sequence, width, height):
        def report():
            matches = METER_REPORT.findall(log.read_text())
            return matches[sequence] if len(matches) > sequence else None
        measured = await_result(report, "Missing adaptive exposure report", app, log)
        _, target, _ = exposure_report(measured, width, height)
        applied = float(measured.splitlines()[-1].rsplit(" ", 1)[1])
        return target, applied

    try:
        window = await_result(lambda: x11.find_pilot(display), "SDL window did not appear", app, log)
        day_target, day_applied = meter(0, WIDTH, HEIGHT)
        # Let solar time pass the sunset. Resizing requests the next diagnostic sample.
        time.sleep(7)
        width, height = WIDTH + 3, HEIGHT + 5
        x11.resize(display, window, width, height)
        x11.sync(display, 0)
        night_target, night_applied = meter(1, width, height)
        if not (day_applied > day_target + 0.5 and night_target < day_target - 3 and
                night_target + 0.1 < night_applied < day_applied - 2):
            raise RuntimeError(f"Adaptive EV100 did not track the sunset smoothly\n{log.read_text()}")

        image = x11.get_image(display, window, width // 2, height // 2, 1, 1, c.c_ulong(-1), 2)
        if not image:
            raise RuntimeError("Could not sample the adaptive night frame")
        try:
            texel = x11.pixel(image, 0, 0)
        finally:
            x11.destroy_image(image)
        peak = max((texel >> shift) & 255 for shift in (16, 8, 0))
        if peak < 12:
            raise RuntimeError(f"Tone mapping did not apply the adaptive exposure: center channel {peak}/255")
        check_close(x11, display, window, app, log)
        print(f"Adaptive EV100 {day_applied:g} to {night_applied:g} across sunset "
              f"(target {day_target:g} to {night_target:g}, night center channel {peak}/255).")
    finally:
        stop(app)


def exercise(args, workspace, display_name, x11, display):
    env = dict(os.environ, DISPLAY=display_name, SDL_VIDEODRIVER="x11")
    pack = workspace / "tide-gauge.gsa"
    subprocess.run([sys.executable, args.cooker, args.model, pack], cwd=workspace, check=True, timeout=10)
    command = [args.pilot, "--scene-pack", pack, "--width", "480", "--height", "270"]
    for hour in ("12", "16.65", "0"):
        check_frozen_presentation(command, workspace, env, display, x11, hour, resizes=100 if hour == "12" else 0)
    check_sky_update(command, workspace, env, display, x11)
    check_frozen_presentation([*command, "--sun-shadows"], workspace, env, display, x11, "0")
    shadow = workspace / "window-shadow.gsa"
    write_shadow_scene(shadow, 6)
    shadow_command = [args.pilot, "--scene-pack", shadow, "--width", "480", "--height", "270", "--sun-shadows"]
    check_frozen_presentation(shadow_command, workspace, env, display, x11, "12", resizes=4)
    check_shadow_motion(shadow_command, workspace, env, display, x11)
    gray = workspace / "gray-card.gsa"
    write_gray_card(gray)
    lit_card = [args.pilot, "--scene-pack", gray, "--width", str(WIDTH), "--height", str(HEIGHT), "--sun-shadows"]
    for kelvin in (None, 2856):
        check_frozen_presentation([*lit_card, *point_light_above_card(1, kelvin)], workspace, env, display, x11, "0")
    spotlight = [*lit_card, *point_light_above_card(1, 2856), "--spot-cone", "0", "-2", "0", "15", "40"]
    check_frozen_presentation(spotlight, workspace, env, display, x11, "0")
    blocker = workspace / "spot-blocker.gsa"
    write_spot_shadow_scene(blocker)
    spot_shadows = [args.pilot, "--scene-pack", blocker, "--width", str(WIDTH), "--height", str(HEIGHT),
                    *SPOTLIGHT, "--spot-shadows"]
    spot_probes = ((0.5, 0.5), (0.64, 0.5))
    check_frozen_presentation(spot_shadows, workspace, env, display, x11, "0", probes=spot_probes)
    check_frozen_presentation([*spot_shadows, "--sun-shadows"], workspace, env, display, x11, "12",
                              resizes=4, probes=(*spot_probes, (0.5, SOLAR_SHADOW_Y)))
    check_adaptive_sunset(args.pilot, gray, env, display, x11)
    check_exposure_meter(args.pilot, gray, env, display, x11, "12", resize=True)
    check_exposure_meter(args.pilot, gray, env, display, x11, "0", resize=False)
    night = workspace / "night-meter.gsa"
    write_night_meter(night)
    check_exposure_meter(args.pilot, night, env, display, x11, "0", resize=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for argument in ("xvfb", "pilot", "cooker", "model"):
        parser.add_argument(f"--{argument}", required=True, type=lambda s: Path(s).resolve())
    args = parser.parse_args()
    x11 = X11()
    with tempfile.TemporaryDirectory() as temporary:
        workspace = Path(temporary)
        with subprocess.Popen([args.xvfb, "-displayfd", "1", "-nolisten", "tcp", "-screen", "0", "800x600x24"],
                              cwd=workspace, stdout=subprocess.PIPE) as server:
            try:
                ready, _, _ = select.select([server.stdout], [], [], 5)
                number = server.stdout.readline().strip() if ready else b""
                if not number.isdigit():
                    raise RuntimeError("Xvfb did not provide a display number")
                display_name = b":" + number
                display = x11.open(display_name)
                if not display:
                    raise RuntimeError("Cannot connect to Xvfb")
                try:
                    exercise(args, workspace, display_name.decode(), x11, display)
                finally:
                    x11.close(display)
            finally:
                stop(server)


if __name__ == "__main__":
    main()
