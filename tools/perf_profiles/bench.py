"""Automated stock-compositor vs. animation benchmark runner using Hyprimate's live profiler."""

from __future__ import annotations

from datetime import datetime, timezone
import json
import os
from pathlib import Path
import platform
import re
import subprocess
import sys
import tempfile
import time
from typing import Any

from .schema import (
    BENCHMARK_RESOLUTIONS,
    DEFAULT_REFRESH_HZ,
    DEFAULT_RESOLUTION,
    DEFAULT_SCHEMA_PATH,
    IdleMeasurement,
    MeasurementsDocument,
    ResolutionMeasurement,
    ROOT,
    SCHEMA_VERSION,
    StyleProfile,
    load_schema_styles,
)

DEFAULT_GPU_PCI = "0000:04:00.0"
DEFAULT_PRIVATE_LIB = Path("/usr/lib")
NESTED_DIR = ROOT / "tests/nested"


def _series_p50_ms(series: dict[str, Any] | None) -> float:
    if not isinstance(series, dict) or not series.get("samples"):
        return 0.0
    for key in ("p50_ms", "mean_ms"):
        val = series.get(key)
        if isinstance(val, (int, float)) and val >= 0.0:
            return float(val)
    return 0.0


def _output_monitor_metrics(report: dict[str, Any]) -> tuple[float, float, int]:
    """Extract (thread_cpu_ms, gpu_bound_ms, sample_count) from output_timing."""
    timing = report.get("output_timing") or {}
    monitors = timing.get("monitors") or []
    if not monitors:
        return (0.0, 0.0, 0)
    # Pick the monitor with the most frame samples.
    mon = max(monitors, key=lambda m: int((m.get("wall") or {}).get("samples", 0)))
    wall_series = mon.get("wall") or {}
    cpu_series = mon.get("thread_cpu") or {}
    finish_series = mon.get("terminal_finish_wall") or {}
    samples = int(wall_series.get("samples", 0))
    wall_ms = _series_p50_ms(wall_series)
    cpu_ms = _series_p50_ms(cpu_series)
    finish_ms = _series_p50_ms(finish_series)
    # GPU completion time is bounded by finish wait and non-CPU wall span.
    gpu_ms = max(finish_ms, max(0.0, wall_ms - cpu_ms))
    return (cpu_ms, gpu_ms, samples)


def _matching_style_rows(report: dict[str, Any], domain: str, style: str) -> list[dict[str, Any]]:
    rows = report.get("styles") or []
    exact = [r for r in rows if r.get("domain") == domain and r.get("style") == style]
    if exact:
        return exact
    # Bundled shader packages can report under the generic 'shader' style row.
    return [r for r in rows if r.get("domain") == domain and r.get("drawn_frames", 0) > 0]


def extract_resolution_measurement(
    *,
    resolution: str,
    width: int,
    height: int,
    refresh_hz: float,
    domain: str,
    style: str,
    stock_report: dict[str, Any],
    style_report: dict[str, Any],
    stock_vram_bytes: int = 0,
    style_vram_bytes: int = 0,
) -> ResolutionMeasurement:
    """Derive standardized CPU/GPU frame-budget and RAM/VRAM deltas from two profiler reports."""
    stock_cpu_ms, stock_gpu_ms, stock_samples = _output_monitor_metrics(stock_report)
    anim_cpu_ms, anim_gpu_ms, anim_samples = _output_monitor_metrics(style_report)

    rows = _matching_style_rows(style_report, domain, style)
    total_drawn = sum(int(r.get("drawn_frames", 0)) for r in rows)

    # Attributed worker-thread CPU time (Paper, Cloth).
    worker_cpu_ms = 0.0
    for row in rows:
        worker_series = ((row.get("cpu") or {}).get("worker") or {}).get("thread_cpu")
        worker_cpu_ms = max(worker_cpu_ms, _series_p50_ms(worker_series))

    # Main-thread CPU delta vs. stock compositor, falling back to attributed phase sums if output_timing is absent.
    if stock_samples > 0 and anim_samples > 0:
        main_cpu_delta_ms = max(0.0, anim_cpu_ms - stock_cpu_ms)
    else:
        attributed_cpu = 0.0
        for row in rows:
            cpu_phases = row.get("cpu") or {}
            phase_sum = sum(
                _series_p50_ms((cpu_phases.get(phase) or {}).get("thread_cpu"))
                for phase in ("setup", "update", "draw", "capture")
            )
            attributed_cpu = max(attributed_cpu, phase_sum)
        main_cpu_delta_ms = attributed_cpu
    delta_cpu_ms = main_cpu_delta_ms + worker_cpu_ms

    # Hardware GL_EXT_disjoint_timer_query GPU measurement across attributed rows.
    gpu_query_ms = 0.0
    for row in rows:
        frame_gpu = _series_p50_ms(row.get("frame_gpu_query_sum"))
        scope_gpu = _series_p50_ms(row.get("gpu"))
        gpu_query_ms = max(gpu_query_ms, frame_gpu if frame_gpu > 0.0 else scope_gpu)

    output_gpu_delta_ms = max(0.0, anim_gpu_ms - stock_gpu_ms) if (stock_samples > 0 and anim_samples > 0) else 0.0
    delta_gpu_ms = max(output_gpu_delta_ms, gpu_query_ms)

    # RAM delta: tracked lower-bound per-animation CPU peak vs. observed RSS growth.
    tracked_cpu_bytes = max((int((r.get("memory") or {}).get("known_cpu_resource_peak_bytes", 0)) for r in rows), default=0)
    stock_rss = int((stock_report.get("memory") or {}).get("peak_sampled_rss_bytes", 0))
    anim_mem = style_report.get("memory") or {}
    anim_rss = int(anim_mem.get("peak_sampled_rss_bytes", 0))
    anim_base_rss = int(anim_mem.get("baseline_rss_bytes", 0))
    rss_delta_vs_stock = max(0, anim_rss - stock_rss) if (stock_rss > 0 and anim_rss > 0) else 0
    rss_delta_session = max(0, anim_rss - anim_base_rss) if (anim_base_rss > 0 and anim_rss > 0) else 0
    delta_ram_mb = max(tracked_cpu_bytes, rss_delta_vs_stock, rss_delta_session) / (1024.0 * 1024.0)

    # VRAM delta: tracked per-animation GPU peak vs. optional compositor process VRAM delta.
    tracked_gpu_bytes = max((int((r.get("memory") or {}).get("known_gpu_resource_peak_bytes", 0)) for r in rows), default=0)
    proc_vram_delta = max(0, style_vram_bytes - stock_vram_bytes) if (stock_vram_bytes > 0 and style_vram_bytes > 0) else 0
    delta_vram_mb = max(tracked_gpu_bytes, proc_vram_delta) / (1024.0 * 1024.0)

    samples = max(anim_samples, total_drawn)
    return ResolutionMeasurement(
        resolution=resolution,
        width=width,
        height=height,
        refresh_hz=refresh_hz,
        stock_cpu_ms=stock_cpu_ms,
        stock_gpu_ms=stock_gpu_ms,
        delta_cpu_ms=delta_cpu_ms,
        delta_gpu_ms=delta_gpu_ms,
        worker_cpu_ms=worker_cpu_ms,
        delta_ram_mb=delta_ram_mb,
        delta_vram_mb=delta_vram_mb,
        samples=samples,
    )


def extract_idle_measurement(
    *,
    resolution: str,
    width: int,
    height: int,
    refresh_hz: float,
    stock_report: dict[str, Any],
    idle_report: dict[str, Any],
    unloaded_rss_bytes: int = 0,
    loaded_rss_bytes: int = 0,
    mapped_plugin_rss_bytes: int = 0,
    unloaded_vram_bytes: int = 0,
    loaded_vram_bytes: int = 0,
) -> IdleMeasurement:
    """Derive idle base-engine CPU/GPU frame-budget and resident RAM/VRAM overhead."""
    stock_cpu_ms, stock_gpu_ms, stock_samples = _output_monitor_metrics(stock_report)
    idle_cpu_ms, idle_gpu_ms, idle_samples = _output_monitor_metrics(idle_report)
    delta_cpu_ms = max(0.0, idle_cpu_ms - stock_cpu_ms) if (stock_samples > 0 and idle_samples > 0) else 0.0
    delta_gpu_ms = max(0.0, idle_gpu_ms - stock_gpu_ms) if (stock_samples > 0 and idle_samples > 0) else 0.0
    rss_delta_bytes = (
        max(0, loaded_rss_bytes - unloaded_rss_bytes)
        if (loaded_rss_bytes > 0 and unloaded_rss_bytes > 0)
        else 0
    )
    delta_ram_mb = max(rss_delta_bytes, mapped_plugin_rss_bytes) / (1024.0 * 1024.0)
    delta_vram_mb = (
        max(0, loaded_vram_bytes - unloaded_vram_bytes) / (1024.0 * 1024.0)
        if (loaded_vram_bytes > 0 and unloaded_vram_bytes > 0)
        else 0.0
    )
    return IdleMeasurement(
        resolution=resolution,
        width=width,
        height=height,
        refresh_hz=refresh_hz,
        stock_cpu_ms=stock_cpu_ms,
        stock_gpu_ms=stock_gpu_ms,
        delta_cpu_ms=delta_cpu_ms,
        delta_gpu_ms=delta_gpu_ms,
        delta_ram_mb=delta_ram_mb,
        delta_vram_mb=delta_vram_mb,
        samples=min(stock_samples, idle_samples) if (stock_samples and idle_samples) else max(stock_samples, idle_samples),
    )


def _process_rss_bytes(pid: int) -> int:
    status = Path(f"/proc/{pid}/status")
    if status.is_file():
        for line in status.read_text(errors="replace").splitlines():
            if line.startswith("VmRSS:"):
                parts = line.split()
                if len(parts) >= 2 and parts[1].isdigit():
                    return int(parts[1]) * 1024
    return 0


def _mapped_plugin_rss_bytes(pid: int) -> int:
    """Sum resident RSS bytes of hyprimate.so and libwasmtime.so mappings from /proc/<pid>/smaps."""
    smaps = Path(f"/proc/{pid}/smaps")
    if not smaps.is_file():
        return 0
    total_kb = 0
    matched = False
    try:
        for line in smaps.read_text(errors="replace").splitlines():
            if "-" in line and (":" not in line[:12]):
                matched = ("hyprimate" in line) or ("wasmtime" in line)
            elif matched and line.startswith("Rss:"):
                parts = line.split()
                if len(parts) >= 2 and parts[1].isdigit():
                    total_kb += int(parts[1])
    except OSError:
        return 0
    return total_kb * 1024


def _git_head_short() -> str:
    try:
        out = subprocess.check_output(
            ["git", "-C", str(ROOT), "rev-parse", "--short", "HEAD"],
            text=True,
            stderr=subprocess.DEVNULL,
        )
        return out.strip()
    except (OSError, subprocess.SubprocessError):
        return "unknown"


def _cpu_model() -> str:
    cpuinfo = Path("/proc/cpuinfo")
    if cpuinfo.is_file():
        for line in cpuinfo.read_text(errors="replace").splitlines():
            if line.startswith("model name"):
                _, _, value = line.partition(":")
                if value.strip():
                    return value.strip()
    return platform.processor() or platform.machine()


def _nvidia_driver_version() -> str:
    version = Path("/proc/driver/nvidia/version")
    if version.is_file():
        match = re.search(r"Module.*?([0-9]+(?:\.[0-9]+)+)", version.read_text(errors="replace"))
        if match:
            return f"NVIDIA {match.group(1)}"
    return "unknown"


def _process_vram_bytes(pid: int) -> int:
    """Query per-process VRAM usage via nvidia-smi if available (returns 0 if unavailable)."""
    try:
        out = subprocess.check_output(
            ["nvidia-smi", "--query-compute-apps=pid,used_memory", "--format=csv,noheader,nounits"],
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=3,
        )
        for line in out.splitlines():
            parts = [p.strip() for p in line.split(",")]
            if len(parts) == 2 and parts[0].isdigit() and int(parts[0]) == pid and parts[1].isdigit():
                return int(parts[1]) * 1024 * 1024
    except (OSError, subprocess.SubprocessError):
        pass
    try:
        out = subprocess.check_output(
            ["nvidia-smi", "pmon", "-c", "1", "-s", "m"],
            text=True,
            stderr=subprocess.DEVNULL,
            timeout=3,
        )
        for line in out.splitlines():
            if line.startswith("#") or not line.strip():
                continue
            cols = line.split()
            if len(cols) >= 4 and cols[1].isdigit() and int(cols[1]) == pid and cols[3].isdigit():
                return int(cols[3]) * 1024 * 1024
    except (OSError, subprocess.SubprocessError):
        pass
    return 0


def _discover_bundle_root(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve(strict=True)
    candidates = [
        Path("/usr/local/share/hyprimate/shaders"),
        *sorted((ROOT / "build").glob("audit-install*/share/hyprimate/shaders"), reverse=True),
    ]
    for candidate in candidates:
        if candidate.is_dir():
            return candidate.resolve(strict=True)
    # Stage into a deterministic build directory via cmake --install if built.
    staged = ROOT / "build/perf-profile-install"
    subprocess.run(
        ["cmake", "--install", str(ROOT / "build"), "--prefix", str(staged)],
        check=True,
        stdout=subprocess.DEVNULL,
    )
    shaders = staged / "share/hyprimate/shaders"
    if not shaders.is_dir():
        raise FileNotFoundError(f"failed to locate installed shader bundles at {shaders}")
    return shaders.resolve(strict=True)


def _discover_plugin(explicit: Path | None) -> Path:
    if explicit is not None:
        return explicit.resolve(strict=True)
    for candidate in (
        ROOT / "build/hyprimate.so",
        *sorted((ROOT / "build").glob("audit-install*/lib/hyprimate.so"), reverse=True),
    ):
        if candidate.is_file():
            return candidate.resolve(strict=True)
    raise FileNotFoundError("built hyprimate.so not found; pass --plugin PATH or build first")


def _set_output_mode(session: Any, width: int, height: int, refresh_hz: int) -> None:
    mode = f"{width}x{height}@{refresh_hz}"
    session.hc("eval", f'hl.monitor({{output="{session.output}",mode="{mode}",position="0x0",scale=1}})')
    deadline = time.monotonic() + 8.0
    while time.monotonic() < deadline:
        monitors = json.loads(session.hc("-j", "monitors"))
        match = next(
            (m for m in monitors if m["name"] == session.output and m["width"] == width and m["height"] == height),
            None,
        )
        if match is not None:
            time.sleep(0.15)
            return
        time.sleep(0.05)
    raise RuntimeError(f"headless output {session.output} did not switch to {mode}")


def _configure_hyprimate(session: Any, settings_lua: str) -> None:
    session.hc("eval", f"hl.config({{plugin={{hyprimate={{{settings_lua}}}}}}})")
    errors = session.hc("configerrors")
    if errors.strip():
        raise RuntimeError(f"hyprimate configuration errors: {errors.strip()}")
    session.hc("dismissnotify", "-1")


def _open_window(session: Any, ident: str, width: int, height: int) -> dict[str, Any]:
    session.send("open", ident, width=width, height=height, construction="light")
    deadline = time.monotonic() + 10.0
    while time.monotonic() < deadline:
        found = session.lookup(ident)
        if found is not None:
            return found
        time.sleep(0.02)
    raise RuntimeError(f"fixture window {ident!r} did not appear")


def _run_window_sequence(session: Any, width: int, height: int, cycles: int, tag: str) -> None:
    win_w = max(480, int(round(width * 0.50)))
    win_h = max(320, int(round(height * 0.55)))
    x0 = max(24, int(round(width * 0.12)))
    y0 = max(24, int(round(height * 0.14)))
    x1 = max(x0 + 120, int(round(width * 0.36)))
    y1 = max(y0 + 80, int(round(height * 0.28)))

    for cycle in range(cycles):
        ident = f"perf-{tag}-{cycle}"
        item = _open_window(session, ident, win_w, win_h)
        session.move(item, x0, y0)
        time.sleep(1.10)
        steps = 20
        for step in range(1, steps + 1):
            t = step / steps
            session.move(item, int(round(x0 + (x1 - x0) * t)), int(round(y0 + (y1 - y0) * t)))
            time.sleep(0.02)
        for step in range(1, steps + 1):
            t = step / steps
            session.move(item, int(round(x1 + (x0 - x1) * t)), int(round(y1 + (y0 - y1) * t)))
            time.sleep(0.02)
        time.sleep(0.65)
        session.close(ident)
        time.sleep(1.15)


def _run_workspace_sequence(session: Any, turns: int) -> None:
    for idx in range(turns):
        target = 2 if idx % 2 == 0 else 1
        session.hc("dispatch", f'hl.dsp.focus({{workspace="{target}"}})')
        time.sleep(1.25)


def _run_idle_cursor_sequence(session: Any, width: int, height: int, steps: int = 60) -> None:
    """Trigger steady non-animating compositor frames by moving the cursor gently."""
    x0 = int(round(width * 0.25))
    y0 = int(round(height * 0.25))
    for step in range(steps):
        x = x0 + (step % 20) * 6
        y = y0 + (step // 20) * 6
        session.hc("dispatch", f"hl.dsp.cursor.move({{x={x},y={y}}})")
        time.sleep(0.02)


def run_benchmarks(
    *,
    plugin: Path | None = None,
    bundle_root: Path | None = None,
    private_lib: Path = DEFAULT_PRIVATE_LIB,
    gpu_pci: str = DEFAULT_GPU_PCI,
    schema_path: Path = DEFAULT_SCHEMA_PATH,
    only_styles: list[str] | None = None,
    include_idle: bool = True,
    idle_only: bool = False,
    window_cycles: int = 2,
    workspace_turns: int = 4,
    refresh_hz: int = DEFAULT_REFRESH_HZ,
    resolutions: tuple[tuple[str, int, int], ...] = BENCHMARK_RESOLUTIONS,
) -> MeasurementsDocument:
    """Run standardized stock-compositor vs. animation benchmarks in the isolated GPU session."""
    plugin_path = _discover_plugin(plugin)
    bundle_path = _discover_bundle_root(bundle_root)
    schema_styles = load_schema_styles(schema_path)
    window_styles = [] if idle_only else list(schema_styles["window"])
    workspace_styles = [] if idle_only else list(schema_styles["workspace"])
    if only_styles and not idle_only:
        wanted = set(only_styles)
        window_styles = [s for s in window_styles if s in wanted]
        workspace_styles = [s for s in workspace_styles if s in wanted]

    sys.path.insert(0, str(NESTED_DIR))
    try:
        import smoke_gpu_session
    finally:
        sys.path.pop(0)

    style_measurements: dict[str, dict[str, ResolutionMeasurement]] = {
        s: {} for s in (*window_styles, *workspace_styles)
    }
    idle_result: list[IdleMeasurement] = []
    device_info: dict[str, Any] = {}

    def collect(session: Any) -> dict[str, Any]:
        session.hc(
            "eval",
            "hl.config({general={border_size=0},decoration={rounding=0,wobble={enabled=false},"
            "shadow={enabled=false},blur={enabled=false}}})\n"
            'hl.animation({leaf="windowsIn",enabled=true,speed=6,bezier="default"})\n'
            'hl.animation({leaf="windowsOut",enabled=true,speed=6,bezier="default"})\n'
            'hl.animation({leaf="windowsMove",enabled=true,speed=6,bezier="default"})\n'
            'hl.animation({leaf="workspaces",enabled=true,speed=6,bezier="default"})\n'
            'hl.window_rule({name="perf-float",match={title="^PaperEvidence-.*$"},float=true,no_screen_share=false})\n',
        )
        # Ensure base workspace 1.
        session.hc("dispatch", 'hl.dsp.focus({workspace="1"})')

        if window_styles or workspace_styles:
            for label, width, height in resolutions:
                _set_output_mode(session, width, height, refresh_hz)

                if window_styles:
                    # 1) Stock compositor window baseline at this resolution.
                    _configure_hyprimate(
                        session,
                        "window={enabled=false,movement={enabled=false}},workspace={enabled=false}",
                    )
                    _run_window_sequence(session, width, height, 1, f"warm-stock-{label}")
                    session.hc("hyprimate:profile", "start")
                    _run_window_sequence(session, width, height, window_cycles, f"stock-{label}")
                    stock_win_vram = _process_vram_bytes(session.hypr_pid)
                    stock_win_report = json.loads(session.hc("hyprimate:profile", "stop"))

                    # 2) Each built-in window style at default settings.
                    for style in window_styles:
                        _configure_hyprimate(
                            session,
                            f'workspace={{enabled=false}},window={{enabled=true,style={json.dumps(style)},'
                            "movement={enabled=true},open={enabled=true},close={enabled=true}}",
                        )
                        _run_window_sequence(session, width, height, 1, f"warm-{style}-{label}")
                        session.hc("hyprimate:profile", "start")
                        _run_window_sequence(session, width, height, window_cycles, f"{style}-{label}")
                        style_vram = _process_vram_bytes(session.hypr_pid)
                        style_report = json.loads(session.hc("hyprimate:profile", "stop"))
                        style_measurements[style][label] = extract_resolution_measurement(
                            resolution=label,
                            width=width,
                            height=height,
                            refresh_hz=float(refresh_hz),
                            domain="window",
                            style=style,
                            stock_report=stock_win_report,
                            style_report=style_report,
                            stock_vram_bytes=stock_win_vram,
                            style_vram_bytes=style_vram,
                        )

                if workspace_styles:
                    # Populate two standardized workspaces for workspace transition benchmarks.
                    _configure_hyprimate(
                        session,
                        "window={enabled=false,movement={enabled=false}},workspace={enabled=false}",
                    )
                    ws_w = max(480, int(round(width * 0.45)))
                    ws_h = max(320, int(round(height * 0.50)))
                    session.hc("dispatch", 'hl.dsp.focus({workspace="2"})')
                    ws2_win = _open_window(session, f"ws2-{label}", ws_w, ws_h)
                    session.move(ws2_win, int(round(width * 0.35)), int(round(height * 0.28)))
                    time.sleep(0.4)
                    session.hc("dispatch", 'hl.dsp.focus({workspace="1"})')
                    ws1_win = _open_window(session, f"ws1-{label}", ws_w, ws_h)
                    session.move(ws1_win, int(round(width * 0.14)), int(round(height * 0.16)))
                    time.sleep(0.4)

                    # 1) Stock compositor workspace baseline.
                    _run_workspace_sequence(session, 2)
                    session.hc("hyprimate:profile", "start")
                    _run_workspace_sequence(session, workspace_turns)
                    stock_ws_vram = _process_vram_bytes(session.hypr_pid)
                    stock_ws_report = json.loads(session.hc("hyprimate:profile", "stop"))

                    # 2) Each built-in workspace style at default settings.
                    for style in workspace_styles:
                        _configure_hyprimate(
                            session,
                            f'window={{enabled=false,movement={{enabled=false}}}},workspace={{enabled=true,style={json.dumps(style)}}}',
                        )
                        _run_workspace_sequence(session, 2)
                        session.hc("hyprimate:profile", "start")
                        _run_workspace_sequence(session, workspace_turns)
                        style_vram = _process_vram_bytes(session.hypr_pid)
                        style_report = json.loads(session.hc("hyprimate:profile", "stop"))
                        style_measurements[style][label] = extract_resolution_measurement(
                            resolution=label,
                            width=width,
                            height=height,
                            refresh_hz=float(refresh_hz),
                            domain="workspace",
                            style=style,
                            stock_report=stock_ws_report,
                            style_report=style_report,
                            stock_vram_bytes=stock_ws_vram,
                            style_vram_bytes=style_vram,
                        )

                    # Clean up workspace fixture windows before next resolution.
                    session.hc("dispatch", 'hl.dsp.focus({workspace="1"})')
                    session.close(f"ws1-{label}")
                    session.hc("dispatch", 'hl.dsp.focus({workspace="2"})')
                    session.close(f"ws2-{label}")
                    session.hc("dispatch", 'hl.dsp.focus({workspace="1"})')
                    time.sleep(0.3)

        if include_idle or idle_only:
            idle_w, idle_h = 1920, 1080
            _set_output_mode(session, idle_w, idle_h, refresh_hz)
            _configure_hyprimate(
                session,
                "window={enabled=false,movement={enabled=false}},workspace={enabled=false}",
            )
            idle_win = _open_window(session, "perf-idle-win", 960, 594)
            session.move(idle_win, 240, 160)
            time.sleep(0.5)

            # 1) Measure clean unloaded stock compositor resident RAM/VRAM first.
            session.unload_plugin()
            time.sleep(0.5)
            _run_idle_cursor_sequence(session, idle_w, idle_h, steps=20)
            time.sleep(0.2)
            unloaded_rss = _process_rss_bytes(session.hypr_pid)
            unloaded_vram = _process_vram_bytes(session.hypr_pid)

            # 2) Load Hyprimate cleanly at rest (no animations triggered) and measure resident delta.
            session.hc("plugin", "load", str(session.plugin))
            session.plugin_loaded = True
            time.sleep(0.5)
            _configure_hyprimate(
                session,
                'window={enabled=true,style="liquid",movement={enabled=true},open={enabled=true},close={enabled=true}},'
                'workspace={enabled=true,style="rotation"}',
            )
            _run_idle_cursor_sequence(session, idle_w, idle_h, steps=20)
            session.hc("hyprimate:profile", "start")
            _run_idle_cursor_sequence(session, idle_w, idle_h, steps=80)
            loaded_rss = _process_rss_bytes(session.hypr_pid)
            mapped_plugin_rss = _mapped_plugin_rss_bytes(session.hypr_pid)
            loaded_vram = _process_vram_bytes(session.hypr_pid)
            idle_report = json.loads(session.hc("hyprimate:profile", "stop"))

            # 3) Measure matched stock steady non-animating frame timing (hooks disabled).
            _configure_hyprimate(
                session,
                "window={enabled=false,movement={enabled=false}},workspace={enabled=false}",
            )
            _run_idle_cursor_sequence(session, idle_w, idle_h, steps=20)
            session.hc("hyprimate:profile", "start")
            _run_idle_cursor_sequence(session, idle_w, idle_h, steps=80)
            stock_idle_report = json.loads(session.hc("hyprimate:profile", "stop"))

            idle_result.append(
                extract_idle_measurement(
                    resolution=DEFAULT_RESOLUTION,
                    width=idle_w,
                    height=idle_h,
                    refresh_hz=float(refresh_hz),
                    stock_report=stock_idle_report,
                    idle_report=idle_report,
                    unloaded_rss_bytes=unloaded_rss,
                    loaded_rss_bytes=loaded_rss,
                    mapped_plugin_rss_bytes=mapped_plugin_rss,
                    unloaded_vram_bytes=unloaded_vram,
                    loaded_vram_bytes=loaded_vram,
                )
            )
            session.close("perf-idle-win")

        return {"status": "ok"}

    with tempfile.TemporaryDirectory(prefix="hyprimate-perf-bench-") as temp:
        out_dir = Path(temp) / "session"
        result = smoke_gpu_session.session_run(
            out_dir,
            plugin_path,
            collect,
            private_lib=private_lib,
            bundle_root=bundle_path,
            pci=gpu_pci,
            child_env={"GDK_BACKEND": "wayland", "GTK_USE_PORTAL": "0", "NO_AT_BRIDGE": "1"},
            hyprland_env={"HYPRIMATE_OUTPUT_TIMING": "1"},
        )
        device_info = result.get("device") or {}

    gpu_model = "Unknown GPU"
    for line in device_info.get("lines") or ():
        match = re.search(r"Renderer:\s*(.+)$", line)
        if match:
            gpu_model = re.sub(r"/PCIe/SSE2\s*$", "", match.group(1).strip())
            break

    profiles: dict[str, StyleProfile] = {}
    for style in window_styles:
        profiles[style] = StyleProfile(
            style=style,
            domain="window",
            workload="Standardized open, move trajectory, and close of a 50%x55% floating window",
            measurements=style_measurements[style],
        )
    for style in workspace_styles:
        profiles[style] = StyleProfile(
            style=style,
            domain="workspace",
            workload="Standardized round-trip workspace transitions with populated floating windows",
            measurements=style_measurements[style],
        )

    return MeasurementsDocument(
        schema_version=SCHEMA_VERSION,
        recorded_at=datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        git_commit=_git_head_short(),
        environment={
            "compositor": "Hyprland (isolated headless GPU session)",
            "cpu_model": _cpu_model(),
            "gpu_model": gpu_model,
            "gpu_pci": gpu_pci,
            "gpu_driver": _nvidia_driver_version(),
        },
        methodology={
            "refresh_hz": refresh_hz,
            "resolutions": [label for label, _, _ in resolutions],
            "window_cycles": window_cycles,
            "workspace_turns": workspace_turns,
            "output_timing": True,
        },
        styles=profiles,
        idle=idle_result[0] if idle_result else None,
    )
