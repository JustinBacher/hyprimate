"""Profile normal animation workloads in disposable nested Hyprland sessions."""
from __future__ import annotations

import hashlib
import json
import math
import os
from pathlib import Path
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

ROOT = Path(__file__).resolve().parents[3]
NESTED = ROOT / "tests/nested"
GPU_PCI = "0000:04:00.0"
SCENARIOS = {
    "windows.many": "Concurrent Construction closes on one output (16 windows by default)",
    "capture.blend": "Planet Hop preview and live capture on two outputs (1.2 s transition)",
    "burn.close": "Burn close, detached debris and shared ground",
    "planet.handoff": "Planet Hop handoff with one textured neighbour",
}
SECONDARY = "BENCH-SECONDARY"
CONSTRUCTION_SECONDS = .85
CAPTURE_SECONDS = 1.20
PLANET_LIVE_BOUNDARY = .22
BLEND_INTERVAL_NS = 80_000_000  # WorkspaceTurn::blend_mix maximum interior lifetime.
# Launch offsets around the calibrated hint; later-skewed because observed
# grim latency exceeded its single-shot calibration by up to ~40 ms.
BLEND_MIN_LIT_PIXELS = 1000  # Lit colour samples: a visible destination planet, not a blank frame.
LIT_TABLE = bytes(int(value > 40) for value in range(256))
BLEND_CAPTURE_OFFSETS_NS = tuple(offset * 1_000_000 for offset in range(-40, 81, 15))

PLANET_SECONDS = .80
PLANET_MARK_REGION = (450, 30, 720, 470)
BURN_SECONDS = .65
NATIVE_SETTLE = .13


def _plugin(path: Path) -> tuple[Path, str]:
    path = path.resolve(strict=True)
    if not path.is_file():
        raise ValueError(f"expected a plugin shared object: {path}")
    with path.open("rb") as stream:
        header = stream.read(64)
        # Require an ELF shared object before the private GPU inventory is queried.
        order = {1: "little", 2: "big"}.get(header[5]) if len(header) == 64 else None
        if (not order or header[:4] != b"\x7fELF" or header[4] not in (1, 2)
                or int.from_bytes(header[16:18], order) != 3):
            raise ValueError(f"expected an ELF plugin shared object: {path}")
        stream.seek(0)
        return path, hashlib.file_digest(stream, "sha256").hexdigest()


def run_compositor(binary: Path | None, windows: int, callback, *, native_plugin: Path | None = None,
                   candidate_plugin: Path | None = None, private_lib: Path = Path("/usr/lib"),
                   gpu_pci: str = GPU_PCI, bundle_root: Path | None = None):
    """Run a workload against the loaded plugin in the approved private GPU session."""
    if windows not in (4, 16):
        raise ValueError("windows.many supports exactly 4 or 16 windows")
    if gpu_pci.lower() != GPU_PCI:
        raise ValueError(f"compositor benchmarks are restricted to the approved GPU {GPU_PCI}")
    if native_plugin is not None and candidate_plugin is not None:
        raise ValueError("native_plugin and candidate_plugin are mutually exclusive")
    selected = native_plugin if native_plugin is not None else candidate_plugin
    if selected is None:
        if binary is None:
            raise ValueError("benchmark binary is required when no plugin is specified")
        selected = binary.resolve(strict=True).parent.parent / "hyprimate" / "hyprimate.so"
    plugin, digest = _plugin(selected)
    sys.path.insert(0, str(NESTED))
    try:
        import smoke_gpu_session
        from lava_cutover_evidence import start_follow
        from workspace_swipe_evidence import PRESENTED
    finally:
        sys.path.pop(0)

    def collect(session):
        bench = CompositorBench(session, windows, native_plugin is not None, digest, PRESENTED, start_follow)
        # session_run attaches its own device evidence to a mapping. Keep the
        # public callback result (which can be a tuple or any other value) intact.
        return {"result": callback(bench)}

    with tempfile.TemporaryDirectory(prefix="hyprimate-compositor-bench-") as temp:
        out = Path(temp) / "session"
        try:
            return smoke_gpu_session.session_run(
                out, plugin, collect, private_lib=private_lib, pci=gpu_pci, bundle_root=bundle_root,
                child_env={"GDK_BACKEND": "wayland", "GTK_USE_PORTAL": "0", "NO_AT_BRIDGE": "1"})["result"]
        except BaseException:
            for name in ("parent.log", "hyprland.log", "private-hyprland.log", "gtk.log", "wallpaper.log",
                         "bench-workspace-follow.log"):
                path = out / name
                if path.is_file():
                    with path.open("rb") as log:
                        log.seek(max(0, path.stat().st_size - 8192))
                        print(f"--- {name} (tail) ---\n{log.read().decode(errors='replace')}", file=sys.stderr)
            raise


class CompositorBench:
    def __init__(self, session, windows: int, native_reference: bool, plugin_sha256: str, frame_timestamp, start_follow):
        self.session = session
        self.frame_timestamp = frame_timestamp
        self.start_follow = start_follow
        self.workspace_log = session.out / "bench-workspace-follow.log"
        self.workspace_follower = None
        self.windows = windows
        self.native_reference = native_reference
        self.workspace_routes = None
        self.burn_ready = False
        self.provenance = {
            "role": "native_reference" if native_reference else "candidate",
            "plugin": str(session.plugin), "plugin_sha256": plugin_sha256,
            "backend": "nvidia-private-headless",
            "device": json.loads((session.out / "device.json").read_text()),
            "namespace": {path.stem: json.loads(path.read_text())
                          for path in sorted(session.out.glob("namespace-*.json"))},
            "isolated_primary": json.loads((session.out / "headless-monitor.json").read_text()),
        }
        outputs = self.monitors()
        if len(outputs) != 1 or outputs[0]["name"] != session.output:
            raise RuntimeError("benchmark requires the isolated private headless primary")
        self.primary = outputs[0]
        self.hc("eval", '''
hl.config({general={border_size=0},decoration={rounding=0,wobble={enabled=false},shadow={enabled=false},blur={enabled=false}}})
for _,leaf in ipairs({"windowsIn","windowsOut","fadeOut"}) do
    hl.animation({leaf=leaf,enabled=true,speed=leaf=="windowsIn" and 1 or 3,bezier="default"})
end
hl.animation({leaf="workspaces",enabled=true,speed=1,bezier="default"})
hl.window_rule({name="bench-fixtures",match={title="^PaperEvidence-.*$"},float=true,move="32 32",no_screen_share=false})
hl.window_rule({name="bench-burn",match={title="^PaperEvidence-20000$"},float=true,move="300 240"})
hl.window_rule({name="bench-anchor",match={title="^PaperEvidence-9000$"},float=true,move="1200 880",no_screen_share=false})
for i=0,15 do
    local x, y = 20 + (i % 4) * 310, 20 + (i // 4) * 220
    hl.window_rule({name="bench-window-"..i,match={title="^PaperEvidence-"..(10000+i).."$"},float=true,move=x.." "..y})
end
''')

    def _until(self, predicate, what: str, timeout: float = 10):
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline and self.session.hypr.poll() is None:
            if value := predicate():
                return value
            time.sleep(.02)
        raise RuntimeError(f"private compositor timed out waiting for {what}; exit={self.session.hypr.poll()}")

    def hc(self, *args: str) -> str:
        reply = self.session.hc(*args)
        if args[0] in ("dispatch", "output") and reply.lower() != "ok":
            raise RuntimeError((args, reply))
        return reply

    def monitors(self) -> list[dict]:
        values = (monitor for monitor in json.loads(self.hc("-j", "monitors"))
                  if monitor["name"] != "FALLBACK" and monitor["width"] > 0 and monitor["height"] > 0)
        return sorted(values, key=lambda monitor: (monitor["x"], monitor["y"]))

    def configure(self, settings: str) -> None:
        self.hc("eval", 'hl.config({plugin={hyprimate={' + settings + '}}})')
        errors = self.hc("configerrors")
        if errors:
            raise RuntimeError(("private compositor rejected benchmark configuration", errors))

    def _scene_send(self, operation: str, identifiers: list[int], **kwargs) -> None:
        scene = self.session.scene
        if scene.poll() is not None:
            raise RuntimeError("private GTK fixture controller exited")
        scene.stdin.write("".join(json.dumps({"op": operation, "id": ident, **kwargs}) + "\n"
                                  for ident in identifiers).encode())
        scene.stdin.flush()

    def clients(self) -> list[dict]:
        return json.loads(self.hc("-j", "clients"))

    def _wait_clients(self, predicate, label: str) -> None:
        self._until(lambda: predicate(self.clients()), label)

    def _focus_workspace(self, monitor: str, workspace: int) -> None:
        self.hc("dispatch", f'hl.dsp.focus({{monitor="{monitor}"}})')
        self.hc("dispatch", f'hl.dsp.focus({{workspace={workspace}}})')

    def _open(self, identifiers: list[int], size=(250, 150), workspace=1, monitor=None,
              **fixture_options) -> None:
        name = monitor or self.primary["name"]
        self._focus_workspace(name, workspace)
        before = {entry["title"] for entry in self.clients()}
        self._scene_send("open", identifiers, width=size[0], height=size[1], **fixture_options)
        titles = {f"PaperEvidence-{ident}" for ident in identifiers}
        self._wait_clients(lambda rows: titles <= {entry["title"] for entry in rows
                            if entry["mapped"] and self.session.owns_scene_client(entry["pid"])},
                           "fixture windows mapped")
        if titles & before:
            raise RuntimeError("benchmark fixture ID collided with an existing native window")

    def _close(self, identifiers: list[int]) -> None:
        self._scene_send("close", identifiers)
        titles = {f"PaperEvidence-{ident}" for ident in identifiers}
        self._wait_clients(lambda rows: not (titles & {entry["title"] for entry in rows if entry["mapped"]}),
                           "native fixture unmaps")

    @staticmethod
    def _topology(outputs: list[dict]) -> list[dict]:
        return [{key: output[key] for key in ("name", "x", "y", "width", "height")}
                for output in outputs]

    def sample(self, scenario: str) -> dict:
        if scenario == "windows.many":
            return self._windows()
        if scenario == "capture.blend":
            return self._workspace(two_outputs=True)
        if scenario == "burn.close":
            return self._burn()
        if scenario == "planet.handoff":
            return self._workspace(two_outputs=False)
        raise RuntimeError(f"unknown compositor scenario: {scenario}")

    def _start_profile(self) -> None:
        if self.hc("hyprimate:profile", "start") != "ok":
            raise RuntimeError("could not start the production live profiler")

    def _stop_profile(self) -> dict:
        profile = json.loads(self.hc("hyprimate:profile", "stop"))
        if profile.get("enabled") is not False:
            raise RuntimeError("production live profiler did not stop")
        return profile

    @staticmethod
    def _profile_row(profile, domain, style, operation, *, native_style=None, require_draw=True):
        allowed = (style,) if native_style is None else (style, native_style)
        rows = [row for row in profile["styles"]
                if row["domain"] == domain and row["operation"] == operation]
        active = [row for row in rows if row["drawn_frames"]]
        matches = active if require_draw else [row for row in rows if row["style"] in allowed]
        if (len(matches) != 1 or matches[0]["style"] not in allowed
                or any(row["style"] not in allowed for row in active)):
            raise RuntimeError(f"incorrect or absent live profile owner for {domain}/{' or '.join(allowed)}/{operation}")
        return matches[0]

    @staticmethod
    def _gpu_mean(profile, row, label):
        gpu = row["gpu"]
        status, disjoint = profile.get("gpu_status"), profile.get("gpu_disjoint_events")
        samples, mean = gpu["samples"], gpu.get("mean_ms", 0)
        # The session-global drop counter includes intentionally skipped nested
        # queries. It cannot invalidate collected samples in this selected row.
        if status != "available" or disjoint != 0 or samples < 1 or not math.isfinite(mean) or mean <= 0:
            raise RuntimeError(f"{label}: no valid GPU observations (status={status}, disjoint={disjoint}, "
                               f"global_drops={profile.get('gpu_dropped_samples')}, samples={samples}, mean_ms={mean})")
        return mean

    def _receipt(self, semantic, profile, started, metric, value_ns, *, style, **witnesses):
        if not math.isfinite(value_ns) or value_ns <= 0:
            raise RuntimeError(f"{metric}: no positive live timing observation")
        digest = hashlib.sha256(json.dumps(semantic, sort_keys=True, separators=(",", ":")).encode()).hexdigest()
        return {"checksum": digest, "semantic": semantic, "profile": profile,
                "evidence": self.provenance | {"style": style, "topology": semantic["topology"], **witnesses},
                "scope_metric": metric, "ns_per_run": value_ns,
                "runner_wall_ns": time.perf_counter_ns() - started}

    def _windows(self) -> dict:
        started = time.perf_counter_ns()
        if len(outputs := self.monitors()) != 1:
            raise RuntimeError(f"windows.many requires exactly one active output, got {len(outputs)}")
        primary = outputs[0]
        if primary["activeWorkspace"]["id"] != 1:
            self._focus_workspace(primary["name"], 1)
            if self.monitors()[0]["activeWorkspace"]["id"] != 1:
                raise RuntimeError("windows.many requires workspace 1 on the private primary")

        identifiers = list(range(10_000, 10_000 + self.windows))
        titles = [f"PaperEvidence-{ident}" for ident in identifiers]
        present = {entry["title"] for entry in self.clients()}
        if not present:
            self.configure('workspace={enabled=false},window={style="construction",open={enabled=false},'
                           f'close={{enabled=true,options={{construction={{duration={CONSTRUCTION_SECONDS * 1000}}}}}}},'
                           'options={construction={worker_size=1}}}')
        missing = [ident for ident, title in zip(identifiers, titles) if title not in present]
        if missing:
            self._open(missing, size=(250, 150), workspace=1, monitor=primary["name"])
        if "PaperEvidence-9000" not in present:
            self._open([9_000], size=(80, 60), workspace=1, monitor=primary["name"])

        clients = {entry["title"]: entry for entry in self.clients()}
        fixtures = [clients.get(title) for title in titles]
        anchor = clients.get("PaperEvidence-9000")
        if (any(entry is None for entry in fixtures) or anchor is None
                or any(tuple(entry["size"]) != (250, 150) for entry in fixtures if entry is not None)
                or len({tuple(entry["at"]) for entry in fixtures if entry is not None}) != self.windows
                or tuple(anchor["size"]) != (80, 60) or tuple(anchor["at"]) != (1200, 880)):
            raise RuntimeError("windows.many mapped fixtures lack their distinct expected geometry and anchor")
        geometry = [{"title": entry["title"], "at": list(entry["at"]), "size": list(entry["size"])}
                    for entry in sorted(fixtures, key=lambda item: item["title"]) if entry is not None]
        anchor_geometry = {"title": anchor["title"], "at": list(anchor["at"]), "size": list(anchor["size"])}

        # Native opening poses are setup, not a profiled workload.
        time.sleep(NATIVE_SETTLE)
        self._start_profile()
        try:
            self._close(identifiers)
            # Wait for the configured close plus the next natural refresh and query drain.
            time.sleep(CONSTRUCTION_SECONDS + .05)
        finally:
            profile = self._stop_profile()
        close_row = self._profile_row(profile, "window", "shader", "close",
                                      native_style="construction" if self.native_reference else None)
        setup_cpu = close_row["cpu"]["setup"]["thread_cpu"]
        setup_wall = close_row["cpu"]["setup"]["wall"]
        setup_samples = setup_cpu.get("samples", 0)
        if setup_samples != self.windows or setup_wall.get("samples") != self.windows:
            raise RuntimeError(f"construction.close setup sample count mismatch: "
                               f"thread_cpu={setup_samples}, wall={setup_wall.get('samples')}, "
                               f"expected={self.windows}")
        update = close_row["cpu"]["update"]["thread_cpu"]
        draw = close_row["cpu"]["draw"]["thread_cpu"]
        frames = close_row["drawn_frames"]
        if (frames < 2 or update["samples"] < self.windows
                or draw["samples"] <= (self.windows - 1) * frames):
            raise RuntimeError("windows.many did not observe the concurrent Construction close load")
        remaining = {entry["title"] for entry in self.clients()}
        if remaining != {"PaperEvidence-9000"}:
            raise RuntimeError(f"unexpected windows after close: {sorted(remaining)}")
        closed_windows = [title for title in titles if title not in remaining]
        semantic = {
            "scenario": "windows.many",
            "topology": self._topology(outputs),
            "windows": geometry,
            "anchor": anchor_geometry,
            "closed_windows": closed_windows,
            "construction_close_setup_samples": setup_samples,
        }
        # These are sums of actual scoped CPU observations, divided by the number
        # of output frames that presented Construction. The frame count is not fixed.
        cpu_ms = sum(phase["mean_ms"] * phase["samples"] for phase in (update, draw))
        return self._receipt(semantic, profile, started,
                             "Construction close update+draw thread CPU per drawn output frame",
                             cpu_ms * 1_000_000 / frames, style=close_row["style"])

    def _screenshot(self, region):
        x, y, width, height = region
        return self._capture_pixels(["-g", f"{x},{y} {width}x{height}"])[0]

    def _capture_pixels(self, selection, *, timestamp=False):
        from io import BytesIO
        try:
            from PIL import Image
        except ImportError as error:
            raise RuntimeError("native visual benchmark witnesses require Pillow") from error
        started_ns = time.monotonic_ns()
        result = self.session.run_capture(["grim", *selection, "-t", "ppm", "-"],
                                          extra={"WAYLAND_DEBUG": "client"} if timestamp else None,
                                          capture_output=True, check=True, timeout=5)
        returned_ns = time.monotonic_ns()
        with Image.open(BytesIO(result.stdout)) as decoded:
            pixels = (decoded if decoded.mode == "RGB" else decoded.convert("RGB")).tobytes()
        if not timestamp:
            return pixels, None
        debug = result.stderr.decode(errors="replace")
        frame_ns = self._screencopy_timestamp(debug, self.frame_timestamp)
        capture = {"started_ns": started_ns, "returned_ns": returned_ns, "frame_ns": frame_ns}
        if frame_ns is None:
            capture["wayland_debug_tail"] = debug[-4096:]
        return pixels, capture

    @staticmethod
    def _screencopy_timestamp(debug, timestamp_pattern):
        # Use the same last compositor receipt as the fenced screenshot witness,
        # not the WAYLAND_DEBUG prefix (client receive time).
        matches = timestamp_pattern.findall(debug)
        if not matches:
            return None
        hi, lo, ns = map(int, matches[-1])
        if hi > 0xffffffff or lo > 0xffffffff or ns >= 1_000_000_000:
            return None
        return ((hi << 32) | lo) * 1_000_000_000 + ns

    def _burn(self) -> dict:
        started = time.perf_counter_ns()
        if not self.burn_ready:
            if "burn-evidence" not in self.hc("-j", "layers"):
                raise RuntimeError("private Burn wallpaper is missing")
            self.configure('workspace={enabled=false},window={style="burn",open={enabled=false},'
                           f'close={{enabled=true,options={{burn={{duration={BURN_SECONDS * 1000},'
                           'closing_style="consume",debris_direction="wind"}}},'
                           'options={burn={ember_density=1,fragment_density=1,wind_strength=800,'
                           'scorch_lifetime=.05,healing_duration=.11}}}')
            self.burn_ready = True
        self.configure("window={enabled=true}")
        outputs = self.monitors()
        if len(outputs) != 1:
            raise RuntimeError("burn.close requires one private output")
        ident, title = 20_000, "PaperEvidence-20000"
        self._open([ident], size=(640, 400))
        time.sleep(NATIVE_SETTLE)
        fixtures = [c for c in self.clients() if c["title"] == title and c["mapped"]]
        if len(fixtures) != 1 or fixtures[0]["size"] != [640, 400]:
            raise RuntimeError("burn.close fixture lacks the expected native geometry")
        fixture = fixtures[0]
        x, y = fixture["at"]
        right = x + fixture["size"][0] + 14
        # Outside the sheet and the scorch field: the close front, native
        # fadeout and wallpaper char cannot add warm pixels here.
        region = (right, y - 10, min(220, outputs[0]["width"] - right), fixture["size"][1] + 40)
        pristine = self._screenshot(region)
        log_path = self.session.out / "hyprland.log"
        log_offset = log_path.stat().st_size
        self._start_profile()
        try:
            close_started = time.monotonic()
            self._close([ident])
            ember_visible = False
            for offset in (.32, .53):
                time.sleep(max(0, close_started + offset - time.monotonic()))
                current = self._screenshot(region)
                hot_pixels = sum(
                    current[i] >= pristine[i] + 28 and current[i] > current[i + 1] + 24
                    and current[i + 1] > current[i + 2] + 6 for i in range(0, len(current), 3))
                ember_visible |= hot_pixels >= 4
            time.sleep(max(0, close_started + BURN_SECONDS + .10 - time.monotonic()))
        finally:
            profile = self._stop_profile()
        remaining = self.clients()
        # The scenario measures active combustion and detached debris, not
        # idle wallpaper recovery. Clear the remaining tail before reuse.
        self.configure("window={enabled=false}")
        close = self._profile_row(profile, "window", "shader", "close",
                                  native_style="burn" if self.native_reference else None)
        style = close["style"]
        if remaining or close["cpu"]["setup"]["thread_cpu"]["samples"] != 1 or close["drawn_frames"] < 2:
            raise RuntimeError("burn.close did not witness one owned close and unmap")
        if not ember_visible:
            raise RuntimeError("burn.close did not see detached embers outside the window and scorch field")
        if style == "burn":
            ground = self._profile_row(profile, "window", style, "shared", require_draw=False)
            self._gpu_mean(profile, ground, "Burn shared ground")
            ground_evidence = {"style": style, "operation": "shared"}
        else:
            # Package Burn ground runs as a post-wallpaper continuation,
            # not a window/shader/shared GPU timing row.
            with log_path.open("rb") as stream:
                stream.seek(log_offset)
                ground_evidence = self._burn_ground_receipt(stream.read().decode(errors="replace").splitlines())
        semantic = {"scenario": "burn.close", "topology": self._topology(outputs),
                    "window": {key: fixture[key] for key in ("title", "at", "size")},
                    "mapped_after": [c["title"] for c in remaining],
                    "burn_close_setups": close["cpu"]["setup"]["thread_cpu"]["samples"],
                    "detached_embers_visible": ember_visible}
        return self._receipt(semantic, profile, started, "Burn close mean scoped GPU time per sample",
                             self._gpu_mean(profile, close, "Burn close") * 1_000_000,
                             style=style, shared_ground=ground_evidence)

    @staticmethod
    def _burn_ground_receipt(lines):
        identity = ("output", "incarnation", "submission", "generation", "declaration")
        paints = {}
        for line in lines:
            _, found, tail = line.partition("hyprimate continuation ")
            if not found:
                continue
            fields = dict(field.split("=", 1) for field in tail.split() if "=" in field)
            key = tuple(fields.get(name) for name in identity)
            if not all(key):
                continue
            if tail.startswith("candidate painted "):
                paints[key] = fields
            elif tail.startswith("committed ") and key in paints:
                return {"painted": paints[key], "committed": fields}
        # Stock Hyprland cannot associate a present with a submission, so it
        # fails every detached ground continuation closed before painting
        # (47e1eeb). Record that denial; never count it as a committed draw.
        denials = [line.partition("stock continuation denied: ")[2].strip() for line in lines
                   if "stock continuation denied: " in line]
        if denials and not paints:
            return {"stock_fail_closed": sorted(set(denials)), "denials": len(denials)}
        raise RuntimeError("burn.close: no committed package ground continuation draw")

    def _prepare_workspace(self, two_outputs: bool, duration: float):
        layout = ('planet_layout="all"' if two_outputs else
                  'planet_layout="monitor",planet_separation=2.5,solar_background_scale=1')
        # The package-only candidate's selector picks the wide manifest for
        # monitor/all layouts and maps the requested options to its shader.
        backend = ',backend="native"' if self.native_reference else ''
        self.configure('window={enabled=false},workspace={enabled=false,style="planet_hop",effect="",'
                       f'options={{planet_hop={{duration={duration * 1000},{layout}{backend},'
                       f'curve="linear",live_boundary={PLANET_LIVE_BOUNDARY},'
                       'stars_enabled=false,clouds_enabled=false,atmosphere_enabled=false,'
                       'lighting_enabled=false,depth_enabled=false}}}')
        primary = self.primary["name"]
        for workspace in (1, 2, 3):
            if workspace == 3:
                # Only the neighbour carries these saturated purple blocks,
                # large enough to stay countable on a small all-layout planet.
                marks = [([71, 13, 250], column / 8, line / 6, 60, 52)
                         for column in range(8) for line in range(6)]
                self._open([30_003], size=(600, 400), workspace=3, monitor=primary,
                           construction="dark", evidence_marks=marks)
            else:
                self._open([30_000 + workspace], workspace=workspace, monitor=primary)
        routes = [(primary, 1, 2)]
        if two_outputs:
            self.hc("eval", f'hl.monitor({{output="{SECONDARY}",mode="1280x720@60",position="1280x0",scale=1,bitdepth=8}})')
            self.hc("output", "create", "headless", SECONDARY)
            self._until(lambda: self._two_output_topology(self.monitors()), "second private headless output")
            for workspace in (4, 5):
                self._open([30_000 + workspace], workspace=workspace, monitor=SECONDARY)
            routes.append((SECONDARY, 4, 5))
        self.workspace_routes = routes

    def _two_output_topology(self, outputs):
        return [(m["name"], m["x"], m["y"], m["width"], m["height"], m["scale"])
                for m in outputs] == [(self.primary["name"], 0, 0, 1280, 960, 1),
                                     (SECONDARY, 1280, 0, 1280, 720, 1)]

    def _workspace(self, two_outputs: bool) -> dict:
        started = time.perf_counter_ns()
        duration = CAPTURE_SECONDS if two_outputs else PLANET_SECONDS
        if self.workspace_routes is None:
            self._prepare_workspace(two_outputs, duration)
        routes = self.workspace_routes
        if len(routes) != (2 if two_outputs else 1):
            raise RuntimeError("use a fresh private compositor for each workspace scenario")
        for monitor, source, _ in routes:
            self._focus_workspace(monitor, source)
        before = self.monitors()
        if two_outputs and not self._two_output_topology(before):
            raise RuntimeError("capture.blend no longer has the two private headless outputs")
        if {m["name"]: m["activeWorkspace"]["id"] for m in before} != {m: a for m, a, _ in routes}:
            raise RuntimeError("workspace benchmark source topology does not match the fixture")
        windows = sorted((client for client in self.clients() if client["mapped"]), key=lambda c: c["title"])
        expected = {workspace: before[0]["id"] for workspace in (1, 2, 3)}
        if two_outputs:
            expected.update({workspace: before[1]["id"] for workspace in (4, 5)})
        if {c["workspace"]["id"]: c["monitor"] for c in windows} != expected or len(windows) != len(expected):
            raise RuntimeError("workspace benchmark windows are missing or on unexpected outputs")
        # The fixture reset is a short native slide, not part of the hop.
        time.sleep(NATIVE_SETTLE)
        regions = [(m["x"], m["y"], m["width"], m["height"]) if two_outputs else PLANET_MARK_REGION
                   for m in before]
        calibrations = {}
        for output, region in zip(before, regions, strict=True):
            if two_outputs and not self.native_reference:
                # Reuse the source absence control to calibrate the complete
                # sandbox/grim launch to actual Wayland frame-ready latency.
                name = output["name"]
                pixels, calibration = self._capture_pixels(["-o", name], timestamp=True)
                stamp = calibration["frame_ns"]
                if (stamp is None or not calibration["started_ns"] <= stamp <= calibration["returned_ns"]):
                    raise RuntimeError(f"capture.blend: invalid pre-turn capture calibration on {name}: {calibration}")
                calibrations[name] = calibration
                purple = self._count_purple(pixels)
            else:
                purple = self._purple_pixels(region)
            if purple:
                raise RuntimeError("workspace source presents the inactive neighbour's exclusive marker")

        if self.workspace_follower is None:
            self.workspace_follower = self.start_follow(self.session, self.workspace_log)
            self._until(self._workspace_log_ready, "private workspace rolling log follower")
        self.configure("workspace={enabled=true}")
        # Profile each private output independently; a style-wide aggregate
        # cannot prove which of the two outputs actually drew a transition.
        profiles, gpu_means, turns = [], [], []
        for output, (_, _, destination), region in zip(before, routes, regions, strict=True):
            profile, gpu_mean, turn = self._workspace_turn(
                output, destination, duration, region, two_outputs, calibrations.get(output["name"]))
            profiles.append({"output": output["name"], "profile": profile})
            gpu_means.append(gpu_mean)
            turns.append(turn)
        after = self.monitors()
        if {m["name"]: m["activeWorkspace"]["id"] for m in after} != {m: b for m, _, b in routes}:
            raise RuntimeError("workspace benchmark failed to reach the native destination topology")
        if two_outputs and not self._two_output_topology(after):
            raise RuntimeError("capture.blend changed its private output geometry")
        if any(self._purple_pixels(region) for region in regions):
            raise RuntimeError("workspace benchmark did not return to the unmarked native destinations")
        if two_outputs and self.native_reference:
            raise RuntimeError("capture.blend: frozen native Planet Hop exposes no display-time stale/current "
                               "capture generation and mix receipt; a framebuffer high-water mark cannot "
                               "prove overlap with either output's visible preview")
        self.configure("workspace={enabled=false}")

        scope = "Planet Hop mean scoped GPU duration per sample"
        if two_outputs:
            scope += " (equal weights per output)"
        semantic = {
            "scenario": "capture.blend" if two_outputs else "planet.handoff",
            "duration_ms": round(duration * 1000),
            "topology": self._topology(after),
            "before": [(m["name"], m["activeWorkspace"]["id"]) for m in before],
            "after": [(m["name"], m["activeWorkspace"]["id"]) for m in after],
            "windows": [{key: c[key] for key in ("title", "at", "size")} | {"workspace": c["workspace"]["id"]}
                        for c in windows],
            "presented": [turn["monitor"] for turn in turns],
            **({"live_preview_and_stale_capture": [turn["monitor"] for turn in turns if turn["blend"]]}
               if two_outputs else {"textured_neighbours": [windows[-1]["title"]]}),
        }
        return self._receipt(semantic, {"outputs": profiles}, started, scope,
                             sum(gpu_means) * 1_000_000 / len(gpu_means),
                             style=self.planet_style, turns=turns)

    @property
    def planet_style(self):
        return "planet_hop" if self.native_reference else "shader"

    def _purple_pixels(self, region) -> int:
        return self._count_purple(self._screenshot(region))

    @staticmethod
    def _count_lit(pixels):
        # Lit colour samples; C-speed so a capture burst does not stall on decode.
        return bytes(pixels).translate(LIT_TABLE).count(1)

    @staticmethod
    def _count_purple(pixels):
        return sum(pixels[i + 2] > pixels[i + 1] + 55 and pixels[i] > pixels[i + 1] + 14
                   for i in range(0, len(pixels), 3))

    @staticmethod
    def _workspace_events(lines, monitor):
        events = []
        prefix = "[hyprimate] workspace "
        for line in lines:
            _, found, text = line.partition(prefix)
            if not found:
                continue
            kind, _, fields = text.partition(" ")
            values = dict(field.split("=", 1) for field in fields.split() if "=" in field)
            if values.get("monitor") == monitor:
                events.append((kind, values))
        return events

    @staticmethod
    def _workspace_identity(events, monitor, style):
        accepted = [(i, row) for i, (kind, row) in enumerate(events)
                    if kind == "request" and row.get("accepted") == "true"]
        draws = [(i, row) for i, (kind, row) in enumerate(events) if kind == "presented"]
        landings = [i for i, (kind, _) in enumerate(events) if kind == "landed"]
        if (len(accepted) != 1 or len(draws) != 1 or draws[0][1].get("style") != style
                or not landings or not accepted[0][0] < draws[0][0] < landings[0]):
            raise RuntimeError(f"no unambiguous {style} request, presentation and landing on {monitor}")
        request, draw = accepted[0][1], draws[0][1]
        identity = (request.get("before"), request.get("after"))
        if (not all(value and value.isdecimal() and int(value) > 0 for value in identity)
                or identity[0] == identity[1]
                or identity != (draw.get("source"), draw.get("destination"))):
            raise RuntimeError(f"Planet Hop presented the wrong composition on {monitor}")
        return identity

    @staticmethod
    def _blended_capture(before, after):
        """Require the same retained and live endpoint across the visual observation."""
        match = ("generation", "source", "destination")
        if any(not before.get(key) or before[key] != after.get(key) for key in match):
            return None
        for endpoint in ("source", "destination"):
            current_key, previous_key = (endpoint + "_receipt", endpoint + "_previous")
            receipts = (before.get(previous_key, ""), before.get(current_key, ""), after.get(current_key, ""))
            if (before.get(previous_key) != after.get(previous_key)
                    or not all(value.isdecimal() for value in receipts)):
                continue
            stale, prior_current, next_current = map(int, receipts)
            # Live refresh seals a new current capture on each refresh while
            # retaining the same stale generation until blend retirement.
            if not 0 < stale < prior_current <= next_current:
                continue
            try:
                start, end = (float(frame[endpoint + "_mix"]) for frame in (before, after))
            except (KeyError, ValueError):
                continue
            if 0 < start <= end < 1:
                return {"endpoint": endpoint, "before": before, "after": after}
        return None

    def _workspace_log_ready(self):
        self._check_workspace_follower()
        return (self.workspace_log.is_file()
                and "Following log to socket" in self.workspace_log.read_text(errors="replace"))

    def _check_workspace_follower(self):
        if (status := self.workspace_follower.poll()) is not None:
            raise RuntimeError(f"private workspace rolling log follower exited: {status}")

    @classmethod
    def _read_follow_events(cls, stream, monitor, dispatch_ns):
        lines = []
        while True:
            offset = stream.tell()
            line = stream.readline()
            if not line.endswith(b"\n"):
                # The PTY copy thread can be midway through this line.
                stream.seek(offset)
                break
            lines.append(line.decode(errors="replace"))
        return [(kind, row) for kind, row in cls._workspace_events(lines, monitor)
                if kind != "scene_stack" or not cls._display_time(row) or cls._display_time(row) >= dispatch_ns]

    @staticmethod
    def _display_time(frame):
        value = frame.get("monotonic_ns", "")
        return int(value) if value.isdecimal() else 0

    @classmethod
    def _preview_overlap(cls, frames, captures):
        # Use adjacent compositor draws, not the time at which rollinglog or
        # grim returned. Neither IPC latency nor image decode proves ordering.
        for capture in captures:
            stamp = capture["frame_ns"]
            # Late in the hop only the destination planet is on screen; the
            # neighbour's purple texture is proved by the earlier probes.
            if (stamp is None or not capture["started_ns"] <= stamp <= capture["returned_ns"]
                    or capture["lit_pixels"] < BLEND_MIN_LIT_PIXELS):
                continue
            for before, after in zip(frames, frames[1:]):
                a, b = cls._display_time(before), cls._display_time(after)
                if 0 < a <= stamp <= b and 0 < b - a <= BLEND_INTERVAL_NS:
                    if blend := cls._blended_capture(before, after):
                        return blend | {"capture": capture}
        return None

    @classmethod
    def _preview_launch_ns(cls, frame, duration, calibration):
        display_ns = cls._display_time(frame)
        try:
            progress = float(frame["progress"])
        except (KeyError, ValueError):
            return None
        if not display_ns or not 0 <= progress < 1:
            return None
        # Live refresh begins near the late boundary, but the blend itself
        # still lasts at most 80 ms even on a longer benchmark transition.
        # This is a launch hint; presentation and preview are proved later.
        late_boundary = 1 - PLANET_LIVE_BOUNDARY
        latency = calibration["frame_ns"] - calibration["started_ns"]
        return (display_ns + round((late_boundary - progress) * duration * 1_000_000_000)
                + BLEND_INTERVAL_NS // 2 - latency)

    def _workspace_turn(self, output: dict, destination: int, duration: float, region, two_outputs: bool, calibration):
        monitor = output["name"]
        style = self.planet_style
        events = []
        frames, captures = [], []
        scheduled_launch_ns = None
        last_draw_ns = 0

        def read_events():
            nonlocal last_draw_ns
            self._check_workspace_follower()
            for kind, row in self._read_follow_events(stream, monitor, dispatch_ns):
                if kind == "scene_stack":
                    stamp = self._display_time(row)
                    if stamp:
                        if stamp <= last_draw_ns:
                            raise RuntimeError(f"non-monotonic workspace display receipts on {monitor}")
                        last_draw_ns = stamp
                    frames.append(row)
                events.append((kind, row))
            return any(kind == "landed" for kind, _ in events)

        def capture_at_deadline():
            if scheduled_launch_ns is None or captures:
                return False
            remaining = scheduled_launch_ns - time.monotonic_ns()
            if remaining > BLEND_INTERVAL_NS:
                return False
            # Do not start another blocking rollinglog round trip this close
            # to the target. Sandboxed grim latency varies by tens of
            # milliseconds against a ~50 ms blend, so stagger a bounded burst
            # around the hint. Every capture is retained; only its compositor
            # frame timestamp and adjacent producer receipts decide qualification.
            def capture_once(offset_ns):
                delay = scheduled_launch_ns + offset_ns - time.monotonic_ns()
                if delay > 0:
                    time.sleep(delay / 1_000_000_000)
                pixels, record = self._capture_pixels(["-o", monitor], timestamp=True)
                return record | {"lit_pixels": self._count_lit(pixels), "offset_ns": offset_ns}

            with ThreadPoolExecutor(len(BLEND_CAPTURE_OFFSETS_NS)) as pool:
                captures.extend(pool.map(capture_once, BLEND_CAPTURE_OFFSETS_NS))
            return True

        def observe_overlap():
            nonlocal scheduled_launch_ns
            if capture_at_deadline():
                return None
            if read_events():
                return True
            if frames and not captures:
                launch_ns = self._preview_launch_ns(frames[-1], duration, calibration)
                if launch_ns is not None:
                    scheduled_launch_ns = launch_ns
                capture_at_deadline()
            return None

        with self.workspace_log.open("rb") as stream:
            stream.seek(0, os.SEEK_END)
            texture = False
            self._start_profile()
            try:
                dispatch_ns = time.monotonic_ns()
                first = dispatch_ns / 1_000_000_000
                self._focus_workspace(monitor, destination)
                # Producer receipts stay in the rolling log while these
                # blocking probes run; the late blend is observed afterwards.
                # The marked neighbour lives only on the primary output.
                neighbour = monitor == self.primary["name"]
                for offset in ((.12, .24, .34) if two_outputs else (.24, .36)) if neighbour else ():
                    time.sleep(max(0, first + offset - time.monotonic()))
                    if self._purple_pixels(region) >= 8:
                        texture = True
                        break
                if neighbour and not texture:
                    raise RuntimeError(f"Planet Hop did not present the neighbour's live window texture on {monitor}")
                if two_outputs and not self.native_reference:
                    self._until(observe_overlap, f"Planet Hop landing on {monitor}", duration + 1.0)
                else:
                    self._until(read_events, f"Planet Hop landing on {monitor}", duration + 1.0)
            finally:
                profile = self._stop_profile()

        blend = self._preview_overlap(frames, captures)
        identity = self._workspace_identity(events, monitor, style)
        row = self._profile_row(profile, "workspace", style, "transition")
        if row["drawn_frames"] < 3:
            raise RuntimeError(f"no Planet Hop frame sequence on {monitor}")
        gpu_mean = self._gpu_mean(profile, row, f"Planet Hop on {monitor}")
        if two_outputs and not self.native_reference and (
                blend is None or identity != tuple(blend["before"][key] for key in ("source", "destination"))):
            interior = [frame for frame in frames if self._blended_capture(frame, frame)]
            details = {"producer_frame_count": len(frames), "interior_frame_count": len(interior),
                       "timestamped_frame_count": sum(bool(self._display_time(frame)) for frame in frames),
                       "interior_frames": interior, "capture_count": len(captures), "captures": captures,
                       "calibration": calibration, "scheduled_launch_ns": scheduled_launch_ns}
            raise RuntimeError(f"capture.blend did not witness overlap for the requested hop on {monitor}: "
                               + json.dumps(details))
        return profile, gpu_mean, {"monitor": monitor, "style": style, "composition": identity,
                                   "landing": True, "textured_neighbour": texture,
                                   "blend": blend, **({"capture_calibration": calibration,
                                                       "scheduled_launch_ns": scheduled_launch_ns}
                                                      if calibration is not None else {})}
