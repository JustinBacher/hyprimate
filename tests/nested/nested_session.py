#!/usr/bin/env python3
"""Shared disposable KWin -> Hyprland nested session harness and helpers."""

import bisect
import contextlib
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shutil
import signal
import subprocess as sp
import sys
import threading
import time

import numpy as np
from PIL import Image, ImageChops, ImageStat

from hyprland_session import (
    find_owned_instance,
    run_hyprctl,
    wait_for_private_process,
    wayland_output_ready,
)

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
CLOCK = time.monotonic_ns
READY = re.compile(r"zwlr_screencopy_frame_v1[@#]\d+\.ready\((\d+),\s*(\d+),\s*(\d+)\)")
ORIGIN = (96, 96)
SIZE = (440, 300)
BLUR_OPACITY = 0.82


def save(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def until(fn, process):
    return wait_for_private_process(fn, process, "readiness; see private process logs", 30)


def recorder_path(override):
    paths = (
        [override]
        if override
        else [
            "wf-recorder",
            ROOT / ".project-manager/tools/usr/bin/wf-recorder",
        ]
    )
    for path in paths:
        if found := shutil.which(str(path)):
            return Path(found).resolve()
    raise RuntimeError(
        f"No executable recorder: {paths}; pass --recorder PATH (no install)."
    )


def stop(p, sig=signal.SIGTERM):
    # All launches use their own session. Kill descendants even if a supervisor exited.
    with contextlib.suppress(ProcessLookupError):
        os.killpg(p.pid, sig)
    try:
        p.wait(timeout=6)
    except sp.TimeoutExpired:
        with contextlib.suppress(ProcessLookupError):
            os.killpg(p.pid, signal.SIGKILL)
        p.wait()


def difference(left, right):
    return sum(ImageStat.Stat(ImageChops.difference(left, right)).mean) / 3


def configure(session, settings_lua):
    session.hc("eval", "hl.config({plugin={hyprimate={" + settings_lua + "}}})")
    errors = session.hc("configerrors")
    if errors.strip():
        raise RuntimeError(("private configuration errors", errors))
    session.hc("dismissnotify", "-1")


def configure_blur(session):
    session.hc(
        "eval",
        "hl.config({decoration={active_opacity=0.82,inactive_opacity=0.82,"
        "rounding=22,blur={enabled=true,size=3,passes=2}}})",
    )
    for option, expected in (
        ("decoration:blur:enabled", True),
        ("decoration:active_opacity", BLUR_OPACITY),
        ("decoration:inactive_opacity", BLUR_OPACITY),
    ):
        value = json.loads(session.hc("-j", "getoption", option))
        actual = (
            value.get("bool", value.get("int"))
            if isinstance(expected, bool)
            else value.get("float")
        )
        require(
            actual is not None and abs(actual - expected) < 1e-4
            if isinstance(expected, float)
            else actual == expected,
            ("blur setting did not stick", option, value),
        )


def settings(open_effect, close_effect):
    return (
        'hl.config({plugin={hyprimate={window={style="liquid",movement={enabled=false},'
        "open=" + open_effect + ",close=" + close_effect + "}}}})"
    )


def client_box(fixture):
    x, y = fixture["at"]
    w, h = fixture["size"]
    return x + 20, y + 20, x + w - 20, y + h - 20


def start_follow(session, path):
    """Use a private PTY so hyprctl flushes live lines even when logs are verbose."""
    master, slave = os.openpty()
    try:
        process = sp.Popen(
            ["hyprctl", "-i", session.signature, "rollinglog", "-f"],
            stdout=slave,
            stderr=slave,
            env=session.env,
            start_new_session=True,
        )
    except BaseException:
        os.close(master)
        raise
    finally:
        os.close(slave)
    session.processes.append(process)

    def drain():
        try:
            with path.open("wb") as stream:
                while True:
                    try:
                        data = os.read(master, 65536)
                    except OSError:
                        break  # A closed PTY reports EIO after its writer exits.
                    if not data:
                        break
                    stream.write(data)
                    stream.flush()
        finally:
            os.close(master)

    threading.Thread(target=drain, daemon=True).start()
    return process


def count_frames(report, operation, route):
    return sum(
        row["drawn_frames"]
        for row in report.get("styles", [])
        if row["domain"] == "window"
        and row["style"] == route
        and row["operation"] == operation
    )


def profile(session, command):
    result = session.hc("hyprimate:profile", command)
    return result if command == "start" else json.loads(result)


def printed_pixels(image, geometry):
    x, y, width, height = geometry
    # This fixed specimen is cream on a teal wallpaper: an empty or
    # darkened shader target must not count as a visible deformation.
    red = image.crop((x, y, x + width, y + height)).getchannel("R")
    return sum(red.histogram()[170:])


def print_fiducial(image, geometry):
    # The saturated green L is asymmetric and lies inside the client; a
    # reversed or mirrored print can otherwise pass the coverage check.
    x, y, width, height = geometry
    mask = image.crop((x, y, x + width, y + height)).convert("HSV")
    hue, saturation, value = mask.split()
    mask = ImageChops.multiply(
        hue.point(lambda h: 255 if 100 <= h <= 125 else 0),
        saturation.point(lambda s: 255 if s >= 180 else 0),
    )
    box = ImageChops.multiply(
        mask, value.point(lambda v: 255 if v >= 190 else 0)
    ).getbbox()
    if box is None:
        raise RuntimeError(("printed L fiducial is missing", geometry))
    return ((box[0] + box[2]) / 2, (box[1] + box[3]) / 2)


def open_fixture(session, ident, size):
    session.send(
        "open", ident, width=size[0], height=size[1], construction="light", image=True
    )
    return until(lambda: session.lookup(ident), session.scene)


def changed_pixels_outside(image, background, source_box, threshold=18):
    """Count changed physical pixels outside the original client bounds."""
    delta = ImageChops.difference(image, background).convert("RGB")
    red, green, blue = delta.split()
    maximum = ImageChops.lighter(ImageChops.lighter(red, green), blue)
    maximum.paste(0, source_box)
    return sum(maximum.histogram()[threshold:])


def stable_wallpaper(session):
    previous = None

    def settled():
        nonlocal previous
        current = session.snap("background-probe")
        width, height = current.size
        colorful_corners = all(
            max(pixel) != min(pixel)
            for pixel in (
                current.getpixel((0, 0)),
                current.getpixel((width - 1, 0)),
                current.getpixel((0, height - 1)),
                current.getpixel((width - 1, height - 1)),
            )
        )
        stable = previous is not None and difference(current, previous) == 0
        previous = current
        return current if colorful_corners and stable else None

    return until(settled, session.hypr)


class Session:
    OUTPUT_PREFIX = "WAYLAND-"

    def __init__(self, runtime, out, plugin, recorder, *, capture_boot=True, render_node=None):
        self.runtime, self.out, self.plugin, self.recorder = (
            runtime,
            out,
            plugin,
            recorder,
        )
        self.render_node = str(render_node) if render_node else None
        self.capture_boot = capture_boot
        self.processes, self.cases = [], []
        home = runtime / "home"
        home.mkdir()
        self.env = dict(
            os.environ,
            XDG_RUNTIME_DIR=str(runtime),
            HOME=str(home),
            GDK_BACKEND="wayland",
            QT_QPA_PLATFORM="wayland",
            NO_AT_BRIDGE="1",
            GTK_A11Y="none",
            XDG_SESSION_TYPE="wayland",
            HYPRLAND_NO_SD_VARS="1",
            HYPRLAND_NO_SD_NOTIFY="1",
            XDG_CONFIG_HOME=str(home / "config"),
            XDG_CACHE_HOME=str(home / "cache"),
            XDG_DATA_HOME=str(home / "data"),
            XDG_STATE_HOME=str(home / "state"),
        )
        for key in (
            "DISPLAY",
            "WAYLAND_DISPLAY",
            "WAYLAND_SOCKET",
            "DBUS_SESSION_BUS_ADDRESS",
            "HYPRLAND_INSTANCE_SIGNATURE",
            "SESSION_MANAGER",
            "DBUS_STARTER_ADDRESS",
            "DBUS_STARTER_BUS_TYPE",
            "DBUS_SESSION_BUS_PID",
            "AQ_BACKENDS",
            "WAYLAND_DEBUG",
        ):
            self.env.pop(key, None)
        if self.render_node:
            self.env["KWIN_RENDER_NODES"] = self.render_node

    def wrap_argv(self, argv):
        return argv

    def start(self, log, argv, *, stdin=None, extra=None):
        argv = self.wrap_argv(argv)
        with log.open("w") as stream:
            process = sp.Popen(
                argv,
                stdin=stdin,
                stdout=stream,
                stderr=sp.STDOUT,
                env=self.env | (extra or {}),
                start_new_session=True,
            )
        self.processes.append(process)
        return process

    def run_capture(self, argv, *, extra=None, **kwargs):
        return sp.run(argv, env=self.env | extra if extra else self.env, **kwargs)

    def start_private_bus(self, *, extra=None):
        bus_log = self.out / "kwin-bus.log"
        bus = self.start(
            bus_log,
            ["dbus-daemon", "--session", "--nofork", "--print-address=1"],
            extra=extra,
        )
        return until(lambda: bus_log.read_text().partition("\n")[0] or None, bus)

    def start_parent(self):
        # Supervise KWin directly so waiting for it also waits for its final
        # output-config writes before the temporary home is removed.
        address = self.start_private_bus()
        parent = self.start(
            self.out / "kwin.log",
            [
                "kwin_wayland",
                "--virtual",
                "--width",
                "1280",
                "--height",
                "960",
                "--no-lockscreen",
                "--no-global-shortcuts",
                "--socket",
                "construction-parent",
            ],
            extra={"DBUS_SESSION_BUS_ADDRESS": address},
        )
        until(lambda: (self.runtime / "construction-parent").is_socket(), parent)
        self.env.update(WAYLAND_DISPLAY="construction-parent", AQ_BACKENDS="wayland")
        until(lambda: wayland_output_ready(self.env, timeout=5), parent)

    def start_hyprland(self, config):
        # This child has a Wayland parent; it must not acquire a physical logind seat.
        # In particular, inheriting an inactive launcher VT stops all frame scheduling.
        return self.start(
            self.out / "hyprland.log",
            ["Hyprland", "-c", config],
            extra={
                "LIBSEAT_BACKEND": "seatd",
                "SEATD_SOCK": str(self.runtime / "no-seat"),
            },
        )

    def owns_instance(self, pid):
        return pid == self.hypr.pid

    def hc(self, *args):
        return run_hyprctl(
            self.env,
            self.signature,
            *args,
            timeout=8,
            process=self.hypr,
            check=True,
            ok_commands=("eval", "plugin"),
        )

    def boot(self):
        self.start_parent()
        # Plugin load/unload triggers a native config reload. Keep the specimen geometry,
        # capture protection and compositing settings in this session's private config.
        config = self.runtime / "construction.lua"
        config.write_text(
            (HERE / "hyprland.lua").read_text()
            + """
hl.config({cursor={invisible=true},general={border_size=0},decoration={rounding=0,shadow={enabled=false},blur={enabled=false}}})
hl.window_rule({name="construction-test",match={title="^PaperEvidence-.*$"},float=true,move="96 96"})
hl.window_rule({name="construction-private",match={title="^PaperEvidence-9[0-9][0-9]$"},no_screen_share=true})
hl.animation({leaf="windowsMove",enabled=false})
-- Isolate the stage from independently timed focus/opacity fades. windowsIn is still active.
hl.animation({leaf="fade",enabled=false})
"""
        )
        self.hypr = self.start_hyprland(config)

        def identify():
            return find_owned_instance(
                self.runtime,
                self.env,
                self.owns_instance,
                parent_socket="construction-parent",
            )

        instance = until(identify, self.hypr)
        self.signature = instance["instance"]
        self.hypr_pid = instance["pid"]
        self.env.update(
            HYPRLAND_INSTANCE_SIGNATURE=self.signature,
            WAYLAND_DISPLAY=instance["wl_socket"],
        )
        self.instance_log = self.runtime / "hypr" / self.signature / "hyprland.log"
        save(self.out / "private-instance.json", instance)
        monitor = until(
            lambda: next(
                (
                    m
                    for m in json.loads(self.hc("-j", "monitors"))
                    if m["name"].startswith(self.OUTPUT_PREFIX) and m["width"] > 0
                ),
                None,
            ),
            self.hypr,
        )
        self.output = monitor["name"]
        if self.capture_boot:
            self.run_capture(
                ["grim", "-o", self.output, self.out / "first-native-frame.png"],
                check=True,
                timeout=10,
            )
        self.hc("plugin", "load", str(self.plugin))
        self.hc("dismissnotify", "-1")
        bg = self.start(
            self.out / "wallpaper.log",
            [sys.executable, HERE / "nested_session.py", "--wallpaper"],
        )
        until(lambda: "burn-evidence" in self.hc("-j", "layers"), bg)
        self.scene = self.start(
            self.out / "gtk.log",
            [sys.executable, HERE / "paper_scene.py"],
            stdin=sp.PIPE,
        )
        until(lambda: '"ready": true' in (self.out / "gtk.log").read_text(), self.scene)
        return instance

    def send(self, op, ident, **options):
        self.scene.stdin.write(
            (json.dumps(dict(op=op, id=ident, **options)) + "\n").encode()
        )
        self.scene.stdin.flush()

    def monitor(self):
        return next(
            m for m in json.loads(self.hc("-j", "monitors")) if m["name"] == self.output
        )

    def scale(self, scale):
        monitor = self.monitor()
        mode = f'{monitor["width"]}x{monitor["height"]}@{monitor["refreshRate"]:.3f}'
        self.hc(
            "eval",
            f'hl.monitor({{output="{self.output}",mode="{mode}",position="0x0",scale={scale}}})',
        )
        until(lambda: abs(self.monitor()["scale"] - scale) < 0.001, self.hypr)
        time.sleep(0.35)

    def owns_scene_client(self, pid):
        return pid == self.scene.pid

    def lookup(self, ident):
        return next(
            (
                c
                for c in json.loads(self.hc("-j", "clients"))
                if c["mapped"]
                and c["title"] == f"PaperEvidence-{ident}"
                and self.owns_scene_client(c["pid"])
            ),
            None,
        )

    def snap(self, name):
        path = self.out / (name + ".png")
        self.run_capture(["grim", "-l", "1", "-o", self.output, path], check=True, timeout=10)
        with Image.open(path) as image:
            return image.convert("RGB")

    def move_item(self, item, x, y):
        self.hc(
            "eval",
            f'assert(hl.dispatch(hl.dsp.window.move({{x={x},y={y},relative=false,window="address:{item["address"]}"}})).ok)',
        )

    def resize_item(self, item, width, height):
        self.hc(
            "eval",
            f'assert(hl.dispatch(hl.dsp.window.resize({{x={width},y={height},relative=false,window="address:{item["address"]}"}})).ok)',
        )

    def configure_package(
        self,
        *,
        duration_ms=620,
        variant="crew_carry",
        open_enabled=True,
        close_enabled=True,
        movement_enabled=True,
    ):
        # Package-only: style="construction" selects bundled:construction/
        # effect-unified for every event. No backend key exists to set.
        self.hc(
            "eval",
            'hl.config({plugin={hyprimate={workspace={enabled=false},window={enabled=true,'
            + 'style="construction",movement={enabled='
            + str(movement_enabled).lower()
            + ",options={construction={variant="
            + json.dumps(variant)
            + "}}},"
            + "open={enabled="
            + str(open_enabled).lower()
            + ",options={construction={duration="
            + str(duration_ms)
            + "}}},"
            + "close={enabled="
            + str(close_enabled).lower()
            + ",options={construction={duration="
            + str(duration_ms)
            + "}}}}}}})",
        )
        errors = self.hc("configerrors")
        if errors.strip():
            raise RuntimeError(("package configuration errors", errors))
        prefix = "plugin:hyprimate:window:"
        observed = {}
        for key, wanted in [
            ("style", "construction"),
            ("movement:enabled", movement_enabled),
            ("movement:options:construction:variant", variant),
            ("open:enabled", open_enabled),
            ("close:enabled", close_enabled),
            ("open:options:construction:duration", float(duration_ms)),
            ("close:options:construction:duration", float(duration_ms)),
        ]:
            raw = json.loads(self.hc("-j", "getoption", prefix + key))
            actual = (
                raw.get("str")
                if isinstance(wanted, str)
                else (
                    raw.get("float")
                    if isinstance(wanted, float)
                    else raw.get("int", raw.get("bool"))
                )
            )
            if actual != wanted and not (
                isinstance(wanted, float)
                and actual is not None
                and abs(actual - wanted) < 1e-5
            ):
                raise RuntimeError(("package setting not applied", key, wanted, raw))
            observed[key] = raw
        self.hc("dismissnotify", "-1")
        return observed

    def cleanup(self):
        if hasattr(self, "instance_log") and self.instance_log.exists():
            shutil.copyfile(self.instance_log, self.out / "private-hyprland.log")
        for process in reversed(self.processes):
            if process.poll() is None or process is getattr(self, "hypr", None):
                stop(process)
        for path in self.runtime.glob("home/cache/hyprland/*CrashReport*"):
            shutil.copyfile(path, self.out / path.name)


def timing(folder):
    """Anchor container PTS to real private screencopy ready timestamps, not recorder spawn."""
    probe = json.loads(
        sp.check_output(
            [
                "ffprobe",
                "-v",
                "error",
                "-select_streams",
                "v:0",
                "-show_frames",
                "-show_streams",
                "-show_entries",
                "frame=best_effort_timestamp_time:stream=width,height,codec_name,pix_fmt",
                "-of",
                "json",
                folder / "output.mkv",
            ]
        )
    )
    pts = [float(f["best_effort_timestamp_time"]) for f in probe["frames"]]
    if len(pts) < 3 or any(b <= a for a, b in zip(pts, pts[1:])):
        raise RuntimeError(f"Invalid frame PTS: {folder}")
    ready = [
        ((int(hi) << 32) + int(lo)) * 10**9 + int(ns)
        for hi, lo, ns in READY.findall(
            (folder / "recorder.log").read_text(errors="replace")
        )
    ]
    # The encoder can drop frames; accept an alignment only when it maps every PTS
    # to a distinct protocol event within container precision. Never guess an offset.
    matches = []
    for origin in ready[: max(0, len(ready) - len(pts) + 1)]:
        indices, errors = [], []
        for t in pts:
            target = origin + round((t - pts[0]) * 1e9)
            i = bisect.bisect_left(ready, target)
            j = min(
                (n for n in (i - 1, i) if 0 <= n < len(ready)),
                key=lambda n: abs(ready[n] - target),
            )
            # Matroska's millisecond ticks round to nearest; the encoder's intermediate
            # microsecond rounding can contribute one more microsecond.
            if abs(ready[j] - target) > 501_000 or (indices and j <= indices[-1]):
                break
            indices.append(j)
            errors.append(abs(ready[j] - target))
        if len(indices) == len(pts):
            matches.append((indices, max(errors)))
    times = [ready[i] for i in matches[0][0]] if len(matches) == 1 else []
    save(
        folder / "timestamps.json",
        dict(
            stream=probe["streams"][0],
            pts_s=pts,
            protocol_ready_ns=ready,
            matched_capture_ns=times,
            alignment_candidates=len(matches),
            max_alignment_residual_ns=matches[0][1] if times else None,
            capture_gap_ms=np.percentile(
                np.diff(pts) * 1000, [50, 95, 99, 100]
            ).tolist(),
            gap_percentiles=[50, 95, 99, 100],
            clock="screencopy ready CLOCK_MONOTONIC; not GPU/physical presentation",
        ),
    )
    return pts, times, probe["streams"][0]


def wallpaper():
    import gi

    gi.require_version("Gtk", "3.0")
    gi.require_version("GtkLayerShell", "0.1")
    from gi.repository import Gtk, GtkLayerShell as Layer

    window = Gtk.Window()
    Layer.init_for_window(window)
    Layer.set_layer(window, Layer.Layer.BACKGROUND)
    Layer.set_namespace(window, "burn-evidence")
    for edge in (Layer.Edge.TOP, Layer.Edge.RIGHT, Layer.Edge.BOTTOM, Layer.Edge.LEFT):
        Layer.set_anchor(window, edge, True)

    def paint(widget, ctx):
        # A coloured, printed contour map. Both image contrast and position are
        # legible through effects; a uniform dark overlay is easy to spot.
        w, h = widget.get_allocated_width(), widget.get_allocated_height()
        ctx.set_source_rgb(0.18, 0.43, 0.48)
        ctx.paint()
        for y in range(-64, h + 64, 10):
            (
                ctx.set_source_rgb(0.39, 0.64, 0.59)
                if y % 50
                else ctx.set_source_rgb(0.66, 0.76, 0.60)
            )
            for x in range(0, w + 4, 4):
                offset = 17 * math.sin(x / 145 + y / 77) + 9 * math.cos(x / 64 - y / 113)
                (ctx.line_to if x else ctx.move_to)(x, y + offset)
            ctx.stroke()
        ctx.set_source_rgb(0.84, 0.91, 0.79)
        ctx.set_font_size(14)
        for y in range(50, h, 97):
            for x in range(16, w, 180):
                ctx.move_to(x, y)
                ctx.show_text(f"{x:04d} E / {y:03d} N")
        return True

    window.connect("draw", paint)
    window.show_all()
    Gtk.main()


def lock_fixture():
    import gi

    gi.require_version("Gtk", "4.0")
    gi.require_version("Gtk4SessionLock", "1.0")
    from gi.repository import GLib, Gtk, Gtk4SessionLock

    lock = Gtk4SessionLock.Instance.new()
    loop = GLib.MainLoop()
    windows = []

    def monitor(owner, output):
        window = Gtk.Window()
        drawing = Gtk.DrawingArea()

        def paint(widget, cr, width, height):
            cr.set_source_rgb(0.13, 0.18, 0.26)
            cr.paint()

        drawing.set_draw_func(paint)
        window.set_child(drawing)
        owner.assign_window_to_monitor(window, output)
        windows.append(window)
        window.present()

    def unlock(*args):
        lock.unlock()
        return GLib.SOURCE_REMOVE

    lock.connect("monitor", monitor)
    lock.connect("locked", lambda *_: print("LOCKED", flush=True))
    lock.connect("failed", lambda *_: loop.quit())
    lock.connect("unlocked", lambda *_: loop.quit())
    GLib.io_add_watch(sys.stdin, GLib.PRIORITY_DEFAULT, GLib.IO_IN | GLib.IO_HUP, unlock)
    if not lock.lock():
        return 1
    loop.run()
    return 0


if __name__ == "__main__":
    if sys.argv[1:] == ["--wallpaper"]:
        wallpaper()
    elif sys.argv[1:] == ["--lock-fixture"]:
        raise SystemExit(lock_fixture())
    else:
        raise SystemExit("usage: nested_session.py --wallpaper | --lock-fixture")
