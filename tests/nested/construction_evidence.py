#!/usr/bin/env python3
"""Witness bundled-package Construction in a disposable KWin -> Hyprland session.

Construction is package-only since 737bdea: every event uses
``bundled:wasm-construction/effect-unified`` and there is no native renderer
or backend toggle to select. This runner exercises that default package with
profiler receipts (``hyprimate:profile`` shader draws, no fallback/fault log
lines) and ordinary-presentation endpoints (settled package frames compared
pixel-exactly with effects disabled at the same geometry, and exact
background erase after Close). It never selects a host output/socket and is
not a visual or timing gate.

Example (private build, bundled packages staged by its install prefix):
  python3 tests/nested/construction_evidence.py /tmp/construction-package-witness \
      --plugin /var/tmp/hyprimate-pkg-ship-tjpb1k3g/hyprimate.so \
      --render-node /dev/dri/renderD130
"""

import argparse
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
import tempfile
import time

import numpy as np
from PIL import Image, ImageChops, ImageDraw

from burn_evidence import ROOT, until

HERE = Path(__file__).resolve().parent
CLOCK = time.monotonic_ns
READY = re.compile(r"zwlr_screencopy_frame_v1[@#]\d+\.ready\((\d+),\s*(\d+),\s*(\d+)\)")
# Legacy native-study log parsers. Retained only for archived runners that
# import them (construction_motion_evidence.py, gated by --historical-native);
# the package witness below does not use them.
RESOURCE = re.compile(r"\[hyprimate\] construction resources seed=\d+(?: \w+=\d+)+")
EVENT = re.compile(
    r"\[hyprimate\] construction event=(open|native-seated|end) seed=(\d+) mono_ns=(\d+)"
)


def save(path, data):
    path.write_text(json.dumps(data, indent=2) + "\n")


def digest(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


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
        bus = self.start(bus_log, ["dbus-daemon", "--session", "--nofork", "--print-address=1"], extra=extra)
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
        until(
            lambda: "wl_output"
            in sp.run(
                ["wayland-info"],
                env=self.env,
                capture_output=True,
                text=True,
                timeout=5,
            ).stdout,
            parent,
        )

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
        if self.hypr.poll() is not None:
            raise RuntimeError("private compositor exited")
        reply = sp.check_output(
            ["hyprctl", "-i", self.signature, *args], env=self.env, timeout=8, text=True
        ).strip()
        if args[0] in ("eval", "plugin") and reply != "ok":
            raise RuntimeError((args, reply))
        return reply

    def boot(self):
        self.start_parent()
        # Plugin load/unload triggers a native config reload. Keep the specimen geometry,
        # capture protection and compositing settings in this session's private config.
        config = self.runtime / "construction.lua"
        config.write_text((HERE / "hyprland.lua").read_text() + """
hl.config({cursor={invisible=true},general={border_size=0},decoration={rounding=0,shadow={enabled=false},blur={enabled=false}}})
hl.window_rule({name="construction-test",match={title="^PaperEvidence-.*$"},float=true,move="96 96"})
hl.window_rule({name="construction-private",match={title="^PaperEvidence-9[0-9][0-9]$"},no_screen_share=true})
hl.animation({leaf="windowsMove",enabled=false})
-- Isolate the stage from independently timed focus/opacity fades. windowsIn is still active.
hl.animation({leaf="fade",enabled=false})
""")
        self.hypr = self.start_hyprland(config)

        def identify():
            text = sp.run(
                ["hyprctl", "instances", "-j"],
                env=self.env,
                text=True,
                capture_output=True,
                timeout=5,
            ).stdout.strip()
            for entry in json.loads(text) if text.startswith("[") else []:
                sig, sock = entry["instance"], entry["wl_socket"]
                if (
                    self.owns_instance(entry["pid"])
                    and Path(sig).name == sig
                    and Path(sock).name == sock
                    and sock != "construction-parent"
                    and (self.runtime / sock).is_socket()
                    and (self.runtime / "hypr" / sig / ".socket.sock").is_socket()
                ):
                    return entry
            return None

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
            [sys.executable, HERE / "burn_evidence.py", "--wallpaper"],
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
        path = self.out / (name + '.png')
        self.run_capture(['grim', '-l', '1', '-o', self.output, path], check=True, timeout=10)
        with Image.open(path) as image:
            return image.convert('RGB')

    def move_item(self, item, x, y):
        self.hc('eval', f'assert(hl.dispatch(hl.dsp.window.move({{x={x},y={y},relative=false,window="address:{item["address"]}"}})).ok)')

    def resize_item(self, item, width, height):
        self.hc('eval', f'assert(hl.dispatch(hl.dsp.window.resize({{x={width},y={height},relative=false,window="address:{item["address"]}"}})).ok)')

    def configure_package(self, *, duration_ms=620, variant='crew_carry',
                          open_enabled=True, close_enabled=True, movement_enabled=True):
        # Package-only: style="construction" selects bundled:wasm-construction/
        # effect-unified for every event. No backend key exists to set.
        self.hc('eval',
            'hl.config({plugin={hyprimate={workspace={enabled=false},window={enabled=true,'
            + 'style="construction",movement={enabled=' + str(movement_enabled).lower()
            + ',options={construction={variant=' + json.dumps(variant) + '}}},'
            + 'open={enabled=' + str(open_enabled).lower()
            + ',options={construction={duration=' + str(duration_ms) + '}}},'
            + 'close={enabled=' + str(close_enabled).lower()
            + ',options={construction={duration=' + str(duration_ms) + '}}}}}}})',
        )
        errors = self.hc('configerrors')
        if errors.strip():
            raise RuntimeError(('package configuration errors', errors))
        prefix = 'plugin:hyprimate:window:'
        observed = {}
        for key, wanted in [
            ('style', 'construction'),
            ('movement:enabled', movement_enabled),
            ('movement:options:construction:variant', variant),
            ('open:enabled', open_enabled),
            ('close:enabled', close_enabled),
            ('open:options:construction:duration', float(duration_ms)),
            ('close:options:construction:duration', float(duration_ms)),
        ]:
            raw = json.loads(self.hc('-j', 'getoption', prefix + key))
            actual = raw.get('str') if isinstance(wanted, str) else (
                raw.get('float') if isinstance(wanted, float) else raw.get('int', raw.get('bool')))
            if actual != wanted and not (isinstance(wanted, float) and actual is not None
                                         and abs(actual - wanted) < 1e-5):
                raise RuntimeError(('package setting not applied', key, wanted, raw))
            observed[key] = raw
        self.hc('dismissnotify', '-1')
        return observed

    def options(self, enabled, duration):
        duration_ms = duration * 1000
        self.hc(
            "eval",
            'hl.config({plugin={hyprimate={window={enabled=true,style="construction",'
            "movement={enabled=false},close={enabled=false},open={enabled="
            + str(enabled).lower()
            + ",options={construction={duration="
            + str(duration_ms)
            + "}}}}}}})",
        )
        prefix = "plugin:hyprimate:window:"
        for key, wanted in [
            ("style", "construction"),
            ("open:enabled", enabled),
            ("movement:enabled", False),
            ("close:enabled", False),
            ("open:options:construction:duration", duration_ms),
        ]:
            raw = json.loads(self.hc("-j", "getoption", prefix + key))
            actual = (
                raw.get("str")
                if isinstance(wanted, str)
                else (
                    raw.get("int", raw.get("bool"))
                    if isinstance(wanted, bool)
                    else raw.get("float")
                )
            )
            if actual != wanted and not (
                isinstance(wanted, float)
                and actual is not None
                and math.isclose(actual, wanted, rel_tol=1e-6, abs_tol=1e-6)
            ):
                raise RuntimeError(("setting not applied", key, wanted, raw))

    def clip(self, name, ident, size, pattern, duration, *, enabled=True, action=None):
        folder = self.out / name
        folder.mkdir()
        self.options(enabled, duration)
        case = dict(
            name=name,
            id=ident,
            size=size,
            pattern=pattern,
            duration=duration,
            enabled=enabled,
            action=action,
            monitor=self.monitor(),
        )
        self.cases.append(case)
        recording = self.start(
            folder / "recorder.log",
            [
                self.recorder,
                "-y",
                "-D",
                "-o",
                self.output,
                "-c",
                "libx264rgb",
                "-p",
                "crf=0",
                "-p",
                "preset=ultrafast",
                "-p",
                "threads=2",
                "-f",
                folder / "output.mkv",
            ],
            extra={"WAYLAND_DEBUG": "client"},
        )
        until(
            lambda: READY.search((folder / "recorder.log").read_text(errors="replace")),
            recording,
        )
        time.sleep(0.16)
        case["request_ns"] = CLOCK()
        self.send("open", ident, width=size[0], height=size[1], construction=pattern)
        client = until(lambda: self.lookup(ident), self.scene)
        case.update(
            mapped_ns=CLOCK(),
            geometry=client["at"] + client["size"],
            address=client["address"],
        )
        expected_private = 900 <= ident < 1000
        rule = self.hc("getprop", "address:" + client["address"], "no_screen_share")
        if rule != str(expected_private).lower():
            raise RuntimeError(("unexpected effective capture protection", name, rule))
        case["protected"] = expected_private
        if list(size) != client["size"]:
            raise RuntimeError(("mapped geometry differs", size, client))
        time.sleep(max(0, (case["request_ns"] - CLOCK()) * 1e-9 + duration * 0.43))
        case["generation_request_ns"] = CLOCK()
        self.send("generation", ident, generation=1)
        if action:
            time.sleep(0.08)
            case["intervention_ns"] = CLOCK()
            if action == "close":
                self.send("close", ident)
            elif action == "resize":
                self.hc(
                    "eval",
                    f'assert(hl.dispatch(hl.dsp.window.resize({{x={size[0]-96},y={size[1]-64},relative=false,window="address:{client["address"]}"}})).ok)',
                )
            elif action == "unload":
                self.hc("plugin", "unload", str(self.plugin))
        time.sleep(max(0.5, (case["request_ns"] - CLOCK()) * 1e-9 + duration + 0.55))
        final = self.lookup(ident)
        case["final_geometry"] = final["at"] + final["size"] if final else None
        if final and (
            final["address"] != client["address"]
            or self.hc("getprop", "address:" + final["address"], "no_screen_share")
            != rule
        ):
            raise RuntimeError(
                ("window identity or protection changed during take", name)
            )
        if (action == "close") != (final is None):
            raise RuntimeError(("unexpected map lifetime", name, final))
        if action == "resize" and final["size"] != [size[0] - 96, size[1] - 64]:
            raise RuntimeError(("addressed resize did not apply", name, final))
        stop(recording, signal.SIGINT)
        if recording.returncode != 0:
            raise RuntimeError(f"recorder failed: {folder}/recorder.log")
        if final:
            self.send("close", ident)
            until(lambda: not self.lookup(ident), self.scene)
        time.sleep(0.42)
        case["closed_ns"] = CLOCK()
        save(folder / "case.json", case)
        return case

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


def delta(current, control, geometry, monitor):
    if current.shape != control.shape:
        raise ValueError("control has a different output extent")
    scale = monitor["scale"]
    x, y, w, h = geometry
    x, y = x - monitor["x"], y - monitor["y"]
    x0, y0, x1, y1 = (round(t * scale) for t in (x, y, x + w, y + h))
    diff = np.abs(current.astype(np.int16) - control).max(axis=2)
    inner = diff[y0 + 2 : y1 - 2, x0 + 2 : x1 - 2]
    exact = dict(
        interior_max=int(inner.max()),
        interior_mismatched=int(np.count_nonzero(inner)),
        compared_interior_pixels=inner.size,
    )
    diff[y0 + 2 : y1 - 2, x0 + 2 : x1 - 2] = 0
    exact["edge_max"] = int(
        diff[max(0, y0 - 1) : y1 + 1, max(0, x0 - 1) : x1 + 1].max()
    )
    diff[max(0, y0 - 1) : y1 + 1, max(0, x0 - 1) : x1 + 1] = 0
    exact["outside_max"] = int(diff.max())
    return exact


def sentinel(frame, generation):
    # Saturated colors deliberately absent from the map and either specimen palette.
    r, g, b = np.moveaxis(frame, 2, 0)
    if generation == "edge":
        mask = (r > 48) & (r < 96) & (g < 44) & (b > 218)
    elif generation:
        mask = (r > 210) & (g < 60) & (b > 150) & (b < 215)
    else:
        mask = (r < 52) & (g > 210) & (b > 140) & (b < 201)
    yy, xx = np.nonzero(mask)
    return (
        [int(xx.min()), int(yy.min()), int(xx.max()), int(yy.max()), int(xx.size)]
        if xx.size
        else None
    )


def _draws(report, operations, style='shader'):
    return sum(row.get('drawn_frames', 0) for row in report.get('styles', [])
               if row.get('domain') == 'window' and row.get('style') == style
               and row.get('operation') in operations)


def _require(condition, detail):
    if not condition:
        raise RuntimeError(detail)


def witness(session, duration_ms, variant):
    session.scale(1)
    settings = session.configure_package(duration_ms=duration_ms, variant=variant)
    time.sleep(0.5)
    background = session.snap('background')
    duration_s = duration_ms / 1000.0
    results = {'settings': settings, 'transport': variant}

    def stage(label, operations, action, settle, active_at=0.3):
        offset = session.instance_log.stat().st_size
        session.hc('hyprimate:profile', 'start')
        action()
        if active_at:
            time.sleep(active_at)
            session.snap(label + '-active')
        time.sleep(settle)
        report = json.loads(session.hc('hyprimate:profile', 'stop'))
        save(session.out / f'{label}-profile.json', report)
        with session.instance_log.open() as stream:
            stream.seek(offset)
            segment = stream.readlines()
        fault = [line.rstrip() for line in segment
                 if 'using native fallback' in line or 'instance fault' in line]
        _require(not fault, (label, 'package fallback/fault', fault))
        counts = {op: _draws(report, (op,), 'shader')
                  for op in ('open', 'move', 'resize', 'close', 'shared')}
        other = sum(row.get('drawn_frames', 0) for row in report.get('styles', [])
                    if row.get('domain') == 'window' and row.get('style') != 'shader'
                    and row.get('operation') in operations)
        total = sum(counts[op] for op in operations)
        if operations:
            _require(total > 0 and other == 0,
                     (label, 'missing or substituted package ownership', counts, other, report))
        results[label] = dict(drawn_frames=counts, package_frames=sum(counts.values()),
                              other_style_frames=other, fault_lines=fault)
        return report

    def open_window(ident, width=480, height=320, pattern='light'):
        session.send('open', ident, width=width, height=height, construction=pattern)
        return until(lambda: session.lookup(ident), session.scene)

    def close_window(ident):
        session.send('close', ident)
        until(lambda: not session.lookup(ident), session.scene)

    def ordinary_endpoint(label):
        session.hc('eval', 'hl.config({plugin={hyprimate={window={enabled=false}}}})')
        time.sleep(0.35)
        image = session.snap(label)
        session.configure_package(duration_ms=duration_ms, variant=variant)
        time.sleep(0.2)
        return image

    def exact(image, reference):
        return ImageChops.difference(image, reference).getbbox() is None

    def erased(label):
        frame = session.snap(label)
        _require(exact(frame, background), (label, 'background not restored exactly'))
        results[label + '-exact-background'] = True

    stage('open', ['open', 'shared'], lambda: open_window(10), duration_s + 0.2)
    item = session.lookup(10)
    _require(item and item['size'] == [480, 320], ('open geometry', item))
    settled = session.snap('open-settled')
    _require(exact(settled, ordinary_endpoint('open-ordinary')),
             'open-settled differs from ordinary presentation at same geometry')
    results['open-ordinary-exact'] = True
    stage('close', ['close'], lambda: close_window(10), 0.8)
    erased('closed')

    stage('move-open', ['open', 'shared'], lambda: open_window(11), duration_s + 0.2)

    def move_steps():
        current = session.lookup(11)
        start = tuple(current['at'])
        for index in range(1, 9):
            x = round(start[0] + 120 * index / 8)
            y = round(start[1] + 90 * index / 8)
            session.move_item(session.lookup(11), x, y)
            time.sleep(0.045)

    stage('move', ['move', 'shared'], move_steps, 1.2)
    item = session.lookup(11)
    _require(item and item['at'] == [216, 186] and item['size'] == [480, 320],
             ('move geometry', item))
    _require(exact(session.snap('move-settled'), ordinary_endpoint('move-ordinary')),
             'move-settled differs from ordinary presentation')
    results['move-ordinary-exact'] = True

    def resize_steps():
        for index in range(1, 9):
            width = round(480 - 96 * index / 8)
            height = round(320 - 64 * index / 8)
            session.resize_item(session.lookup(11), width, height)
            time.sleep(0.045)

    stage('resize', ['resize', 'shared'], resize_steps, 1.2)
    item = session.lookup(11)
    _require(item and item['size'] == [384, 256], ('resize extent', item))
    results['move-resize-readback'] = dict(at=item['at'], size=item['size'])
    _require(exact(session.snap('resize-settled'), ordinary_endpoint('resize-ordinary')),
             'resize-settled differs from ordinary presentation')
    results['resize-ordinary-exact'] = True
    stage('move-resize-close', ['close'], lambda: close_window(11), 0.8)
    erased('move-resize-closed')

    def interrupt_resize():
        open_window(12)
        time.sleep(0.25)
        session.resize_item(session.lookup(12), 352, 224)

    stage('interrupt-resize', ['open', 'resize', 'shared'], interrupt_resize,
          duration_s + 0.4, active_at=0)
    item = session.lookup(12)
    _require(item and item['size'] == [352, 224], ('interrupt-resize extent', item))
    _require(exact(session.snap('interrupt-resize-settled'),
                   ordinary_endpoint('interrupt-resize-ordinary')),
             'interrupt-resize settled differs from ordinary presentation')
    results['interrupt-resize-ordinary-exact'] = True
    stage('interrupt-resize-close', ['close'], lambda: close_window(12), 0.8)
    erased('interrupt-resize-closed')

    def interrupt_close():
        open_window(13)
        time.sleep(0.25)
        close_window(13)

    stage('interrupt-close', ['open', 'close', 'shared'], interrupt_close, 0.8, active_at=0)
    erased('interrupt-close-closed')

    def protected_open():
        item = open_window(900)
        rule = session.hc('getprop', 'address:' + item['address'], 'no_screen_share')
        _require(rule == 'true', ('protected rule', rule))
        return item

    stage('protected', [], protected_open, duration_s + 0.2)
    _require(results['protected']['package_frames'] == 0,
             ('protected shader draws', results['protected']))
    item = session.lookup(900)
    _require(item and item['size'] == [480, 320], ('protected geometry', item))
    stage('protected-close', [], lambda: close_window(900), 0.8)
    erased('protected-closed')
    results['protected-zero-shader-draws'] = True
    results['monitor'] = session.monitor()
    return results


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('output', type=Path)
    ap.add_argument('--plugin', type=Path, required=True)
    ap.add_argument('--render-node', type=Path,
                    help='DRM render node for the private KWin parent (e.g. /dev/dri/renderD130)')
    ap.add_argument('--duration', type=int, default=620,
                    help='Construction open/close duration in milliseconds')
    ap.add_argument('--transport', choices=('crew_carry', 'crane', 'piece_by_piece'),
                    default='crew_carry', help='movement variant mapped onto the package')
    args = ap.parse_args()
    if args.duration <= 0:
        ap.error('--duration must be positive')
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=False)
    plugin = args.plugin.resolve(strict=True)
    render_node = args.render_node.resolve(strict=True) if args.render_node else None
    manifest = dict(
        plugin_path=str(plugin),
        plugin_sha256=digest(plugin),
        render_node=str(render_node) if render_node else None,
        bundled_selector='bundled:wasm-construction/effect-unified',
        git_head=sp.check_output(['git', '-C', ROOT, 'rev-parse', 'HEAD'], text=True).strip(),
        sources={str(p.relative_to(ROOT)): digest(p) for p in (
            Path(__file__).resolve(), HERE / 'burn_evidence.py',
            HERE / 'paper_scene.py', HERE / 'hyprland.lua')},
        requested_duration_ms=args.duration,
        transport=args.transport,
    )
    save(out / 'manifest.json', manifest)
    (out / 'verdict.md').write_text('# Not validated\n\nCapture has not completed. Inspect logs.\n')

    def terminate(signum, _frame):
        raise SystemExit(128 + signum)

    signal.signal(signal.SIGTERM, terminate)
    results = None
    with tempfile.TemporaryDirectory(prefix='cs.', dir='/tmp') as tmp:
        session = Session(Path(tmp), out, plugin, None, render_node=render_node)
        try:
            manifest['instance'] = session.boot()
            manifest['system_info'] = session.hc('systeminfo')
            results = witness(session, args.duration, args.transport)
        finally:
            save(out / 'manifest.json', manifest)
            if results is not None:
                save(out / 'observations.json', results)
            session.cleanup()
    log = '\n'.join(p.read_text(errors='replace')
                    for p in [out / 'hyprland.log', out / 'private-hyprland.log'] if p.is_file())
    manifest['driver_log'] = [s for s in log.splitlines()
                              if re.search(r'\b(Vendor|Renderer|GL version):', s)]
    save(out / 'manifest.json', manifest)
    report = [
        '# Construction bundled package — witness',
        '',
        f'Artifact: `{plugin}` (SHA-256 `{manifest["plugin_sha256"]}`).',
        'Selector: `bundled:wasm-construction/effect-unified` (package-only; no native toggle).',
        'Per-stage `hyprimate:profile` shader draws and ordinary-endpoint comparisons are in',
        '`observations.json` and the `*-profile.json` files. Screenshots are geometry/lifecycle',
        'evidence, not a visual gate or a timing claim.',
    ]
    (out / 'verdict.md').write_text('\n'.join(report) + '\n')
    print(out / 'verdict.md')


if __name__ == '__main__':
    main()
