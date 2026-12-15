"""Deterministic, GitHub-Wiki-compatible animated SVG performance profile renderer."""

from __future__ import annotations

from dataclasses import dataclass
from html import escape
import math
from typing import Callable

from .schema import IdleMeasurement, ResolutionMeasurement, StyleSummary, format_mb, format_pct

SVG_WIDTH = 360
SVG_HEIGHT = 236
IDLE_SVG_WIDTH = 660
IDLE_SVG_HEIGHT = 56

# Concentric 270-degree open-bottom radial gauge geometry.
GAUGE_CX = 82.0
GAUGE_CY = 80.0
CPU_RADIUS = 56.0
GPU_RADIUS = 41.5
RING_STROKE_WIDTH = 9.5
SWEEP_DEGREES = 270.0
START_ANGLE_DEG = 135.0
END_ANGLE_DEG = 45.0

STANDARD_DURATION_S = 1.50
SWEEP_DURATION_S = 6.40

FONT_STACK = "-apple-system, BlinkMacSystemFont, 'Segoe UI', 'Noto Sans', Helvetica, Arial, sans-serif"


@dataclass(frozen=True)
class ThemePalette:
    name: str
    card_bg: str
    card_border: str
    divider: str
    track: str
    baseline: str
    cpu_accent: str
    cpu_grad_start: str
    cpu_grad_end: str
    gpu_accent: str
    gpu_grad_start: str
    gpu_grad_end: str
    text_primary: str
    text_secondary: str
    text_muted: str
    pill_bg: str
    pill_border: str
    pill_text: str


THEMES: dict[str, ThemePalette] = {
    "dark": ThemePalette(
        name="dark",
        card_bg="#141921",
        card_border="#2a313c",
        divider="#28303b",
        track="#212730",
        baseline="#6e7784",
        cpu_accent="#60a5fa",
        cpu_grad_start="#3b82f6",
        cpu_grad_end="#7dd3fc",
        gpu_accent="#c084fc",
        gpu_grad_start="#9333ea",
        gpu_grad_end="#d8b4fe",
        text_primary="#edf2f7",
        text_secondary="#aeb7c4",
        text_muted="#7e8896",
        pill_bg="#1b212b",
        pill_border="#2c3442",
        pill_text="#a6b0be",
    ),
    "light": ThemePalette(
        name="light",
        card_bg="#f8fafc",
        card_border="#d8dee6",
        divider="#dce3ec",
        track="#e6ecf2",
        baseline="#94a3b8",
        cpu_accent="#2563eb",
        cpu_grad_start="#1d4ed8",
        cpu_grad_end="#3b82f6",
        gpu_accent="#7c3aed",
        gpu_grad_start="#6d28d9",
        gpu_grad_end="#a855f7",
        text_primary="#1e242c",
        text_secondary="#4b5563",
        text_muted="#6b7280",
        pill_bg="#ffffff",
        pill_border="#d8dee6",
        pill_text="#4b5563",
    ),
}


def _arc_path(cx: float, cy: float, radius: float) -> str:
    start_rad = math.radians(START_ANGLE_DEG)
    end_rad = math.radians(END_ANGLE_DEG)
    sx = cx + radius * math.cos(start_rad)
    sy = cy + radius * math.sin(start_rad)
    ex = cx + radius * math.cos(end_rad)
    ey = cy + radius * math.sin(end_rad)
    return f"M {sx:.2f} {sy:.2f} A {radius:.2f} {radius:.2f} 0 1 1 {ex:.2f} {ey:.2f}"


def _arc_length(radius: float) -> float:
    return 2.0 * math.pi * radius * (SWEEP_DEGREES / 360.0)


def _clamp_pct(value: float) -> float:
    return max(0.0, min(100.0, value))


def _arc_offsets(radius: float, baseline_pct: float, delta_pct: float) -> tuple[float, float, bool, bool]:
    """Return (baseline_offset, total_offset, show_baseline, show_delta) for a radial ring."""
    length = _arc_length(radius)
    base_clamped = _clamp_pct(baseline_pct)
    total_clamped = _clamp_pct(baseline_pct + max(0.0, delta_pct))
    base_len = length * (base_clamped / 100.0)
    total_len = length * (total_clamped / 100.0)
    show_base = base_clamped > 0.05
    show_delta = delta_pct > 0.05
    # Ensure a small non-zero delta protrudes visibly past the rounded gray baseline cap.
    if show_delta and show_base and (total_len - base_len) < 2.2:
        total_len = min(length, base_len + 2.2)
    elif show_delta and not show_base and total_len < 2.0:
        total_len = min(length, 2.0)
    return (length - base_len, length - total_len, show_base, show_delta)


def _wrap_description(text: str, max_chars: int = 48, max_lines: int = 2) -> list[str]:
    words = text.split()
    if not words:
        return []
    lines: list[str] = []
    current = words[0]
    for word in words[1:]:
        candidate = f"{current} {word}"
        if len(candidate) <= max_chars:
            current = candidate
        else:
            lines.append(current)
            current = word
            if len(lines) == max_lines - 1:
                break
    remaining_index = sum(len(line.split()) for line in lines) + len(current.split())
    if remaining_index < len(words):
        tail = " ".join([current, *words[remaining_index:]])
        if len(tail) > max_chars:
            tail = tail[: max_chars - 1].rstrip(" ,;:-") + "…"
        lines.append(tail)
    else:
        lines.append(current)
    return lines[:max_lines]


def _estimate_pill_width(label: str) -> float:
    narrow = set("ilI1.,:;|!'- ")
    wide = set("mwMWQG")
    units = 0.0
    for ch in label:
        if ch in narrow:
            units += 3.6
        elif ch in wide:
            units += 7.8
        elif ch.isupper():
            units += 6.7
        else:
            units += 5.7
    return round(units + 16.0, 1)


def _ease_out_values(start: float, end: float, steps: int) -> list[float]:
    if steps <= 1:
        return [end]
    values = []
    for idx in range(steps):
        t = idx / (steps - 1)
        eased = 1.0 - (1.0 - t) ** 2.2
        values.append(start + (end - start) * eased)
    values[0] = start
    values[-1] = end
    return values


def _build_discrete_timeline(
    segments: list[tuple[float, float, float, float, int]],
    formatter: Callable[[float], str],
    final_label: str,
) -> tuple[dict[str, list[tuple[float, float]]], list[str]]:
    """Build visibility intervals [(start_pct, end_pct), ...] for each formatted text label.

    Each segment is (t0_pct, t1_pct, start_value, end_value, step_count).
    Adjacent identical formatted labels are merged into contiguous intervals.
    """
    raw_slots: list[tuple[float, float, str]] = []
    for t0, t1, v0, v1, count in segments:
        if count <= 1 or abs(v1 - v0) < 1e-9:
            raw_slots.append((t0, t1, formatter(v1)))
            continue
        vals = _ease_out_values(v0, v1, count)
        labels = [formatter(v) for v in vals]
        # Compress repeated intermediate labels while preserving monotonic time.
        unique_run: list[str] = []
        for lbl in labels:
            if not unique_run or unique_run[-1] != lbl:
                unique_run.append(lbl)
        span = t1 - t0
        n = len(unique_run)
        for idx, lbl in enumerate(unique_run):
            s0 = t0 + span * (idx / n)
            s1 = t0 + span * ((idx + 1) / n)
            raw_slots.append((s0, s1, lbl))

    merged: list[tuple[float, float, str]] = []
    for s0, s1, lbl in raw_slots:
        if merged and merged[-1][2] == lbl and abs(merged[-1][1] - s0) < 1e-6:
            merged[-1] = (merged[-1][0], s1, lbl)
        else:
            merged.append((s0, s1, lbl))

    # Guarantee final_label holds through 100%.
    if merged and merged[-1][2] == final_label:
        merged[-1] = (merged[-1][0], 100.0, final_label)
    else:
        start = merged[-1][1] if merged else 0.0
        merged.append((start, 100.0, final_label))

    intervals_by_label: dict[str, list[tuple[float, float]]] = {}
    order: list[str] = []
    for s0, s1, lbl in merged:
        if lbl not in intervals_by_label:
            intervals_by_label[lbl] = []
            order.append(lbl)
        intervals_by_label[lbl].append((s0, s1))
    return intervals_by_label, order


def _step_opacity_keyframes(
    name: str,
    intervals: list[tuple[float, float]],
    is_final: bool,
) -> str:
    """Emit a deterministic step-end opacity @keyframes block for a label's active windows."""
    # Map percent -> opacity value (0 or 1); step-end holds each value until next keyframe.
    stops: dict[float, int] = {0.0: 0}
    for s0, s1 in intervals:
        s0_r = round(s0, 3)
        s1_r = round(s1, 3)
        stops[s0_r] = 1
        if s1_r < 100.0:
            stops[s1_r] = 0
    stops[100.0] = 1 if is_final else 0

    lines = [f"      @keyframes {name} {{"]
    for pct in sorted(stops):
        lines.append(f"        {pct:.3f}% {{ opacity: {stops[pct]}; }}")
    lines.append("      }")
    return "\n".join(lines)


def _metric_timeline_segments(
    summary: StyleSummary,
    getter: Callable[[ResolutionMeasurement], float],
) -> list[tuple[float, float, float, float, int]]:
    m1080 = summary.resolutions["1080p"]
    v1080 = getter(m1080)
    if not summary.resolution_sensitive:
        return [
            (0.0, 4.0, 0.0, 0.0, 1),
            (4.0, 72.0, 0.0, v1080, 7),
            (72.0, 100.0, v1080, v1080, 1),
        ]
    v1440 = getter(summary.resolutions["1440p"])
    v4k = getter(summary.resolutions["4K"])
    return [
        (0.0, 1.0, 0.0, 0.0, 1),
        (1.0, 13.0, 0.0, v1080, 6),
        (13.0, 30.0, v1080, v1080, 1),
        (30.0, 40.0, v1080, v1440, 4),
        (40.0, 57.0, v1440, v1440, 1),
        (57.0, 67.0, v1440, v4k, 5),
        (67.0, 85.0, v4k, v4k, 1),
        (85.0, 96.0, v4k, v1080, 5),
        (96.0, 100.0, v1080, v1080, 1),
    ]


def _arc_keyframes(
    name: str,
    radius: float,
    summary: StyleSummary,
    baseline_getter: Callable[[ResolutionMeasurement], float],
    delta_getter: Callable[[ResolutionMeasurement], float],
    layer: str,
) -> str:
    length = _arc_length(radius)
    idx = 0 if layer == "baseline" else 1
    vis_idx = 2 if layer == "baseline" else 3

    def state_for(res: str) -> tuple[float, int]:
        m = summary.resolutions[res]
        res_tuple = _arc_offsets(radius, baseline_getter(m), delta_getter(m))
        return res_tuple[idx], (1 if res_tuple[vis_idx] else 0)

    off_1080, vis_1080 = state_for("1080p")
    if not summary.resolution_sensitive:
        return "\n".join([
            f"      @keyframes {name} {{",
            f"        0.000% {{ stroke-dashoffset: {length:.3f}; opacity: 0; }}",
            f"        2.000% {{ stroke-dashoffset: {length:.3f}; opacity: {vis_1080}; }}",
            f"        74.000% {{ stroke-dashoffset: {off_1080:.3f}; opacity: {vis_1080}; }}",
            f"        100.000% {{ stroke-dashoffset: {off_1080:.3f}; opacity: {vis_1080}; }}",
            "      }",
        ])

    off_1440, vis_1440 = state_for("1440p")
    off_4k, vis_4k = state_for("4K")
    return "\n".join([
        f"      @keyframes {name} {{",
        f"        0.000% {{ stroke-dashoffset: {length:.3f}; opacity: 0; animation-timing-function: cubic-bezier(0.22, 1, 0.36, 1); }}",
        f"        1.500% {{ stroke-dashoffset: {length:.3f}; opacity: {vis_1080}; animation-timing-function: cubic-bezier(0.22, 1, 0.36, 1); }}",
        f"        13.500% {{ stroke-dashoffset: {off_1080:.3f}; opacity: {vis_1080}; }}",
        f"        30.000% {{ stroke-dashoffset: {off_1080:.3f}; opacity: {vis_1080}; animation-timing-function: cubic-bezier(0.4, 0, 0.2, 1); }}",
        f"        40.000% {{ stroke-dashoffset: {off_1440:.3f}; opacity: {vis_1440}; }}",
        f"        57.000% {{ stroke-dashoffset: {off_1440:.3f}; opacity: {vis_1440}; animation-timing-function: cubic-bezier(0.4, 0, 0.2, 1); }}",
        f"        67.000% {{ stroke-dashoffset: {off_4k:.3f}; opacity: {vis_4k}; }}",
        f"        85.000% {{ stroke-dashoffset: {off_4k:.3f}; opacity: {vis_4k}; animation-timing-function: cubic-bezier(0.4, 0, 0.2, 1); }}",
        f"        96.000% {{ stroke-dashoffset: {off_1080:.3f}; opacity: {vis_1080}; }}",
        f"        100.000% {{ stroke-dashoffset: {off_1080:.3f}; opacity: {vis_1080}; }}",
        "      }",
    ])


def accessible_alt_text(summary: StyleSummary) -> str:
    """Build a concise screen-reader / text-fallback description of the SVG profile."""
    ref = summary.reference
    hz = int(round(ref.refresh_hz))
    parts = [
        f"{summary.title} performance profile at {ref.resolution} {hz} Hz:",
        f"CPU {format_pct(ref.delta_cpu_pct)} frame budget ({format_mb(ref.delta_ram_mb)} RAM),",
        f"GPU {format_pct(ref.delta_gpu_pct)} frame budget ({format_mb(ref.delta_vram_mb)} VRAM).",
    ]
    if summary.resolution_sensitive:
        m4k = summary.resolutions["4K"]
        parts.append(
            f"At 4K: CPU {format_pct(m4k.delta_cpu_pct)}, GPU {format_pct(m4k.delta_gpu_pct)} "
            f"({format_mb(m4k.delta_vram_mb)} VRAM)."
        )
    if summary.conditions:
        parts.append("Conditions: " + ", ".join(summary.conditions) + ".")
    return " ".join(parts)


def render_svg(summary: StyleSummary, theme: str = "dark") -> str:
    """Render a deterministic, self-contained animated SVG performance profile."""
    if theme not in THEMES:
        raise ValueError(f"unsupported theme {theme!r}; expected one of {sorted(THEMES)}")
    palette = THEMES[theme]
    ref = summary.reference
    duration = SWEEP_DURATION_S if summary.resolution_sensitive else STANDARD_DURATION_S
    hz_text = f"{int(round(ref.refresh_hz))} Hz"

    cpu_path = _arc_path(GAUGE_CX, GAUGE_CY, CPU_RADIUS)
    gpu_path = _arc_path(GAUGE_CX, GAUGE_CY, GPU_RADIUS)
    cpu_len = _arc_length(CPU_RADIUS)
    gpu_len = _arc_length(GPU_RADIUS)
    cpu_base_off, cpu_tot_off, show_cpu_base, show_cpu_delta = _arc_offsets(
        CPU_RADIUS, ref.stock_cpu_pct, ref.delta_cpu_pct
    )
    gpu_base_off, gpu_tot_off, show_gpu_base, show_gpu_delta = _arc_offsets(
        GPU_RADIUS, ref.stock_gpu_pct, ref.delta_gpu_pct
    )

    desc_lines = _wrap_description(summary.description, max_chars=48, max_lines=2)
    pill_y = 201 if len(desc_lines) >= 2 else 187

    # Collect dynamic CSS animations (wrapped in prefers-reduced-motion: no-preference).
    keyframes_blocks: list[str] = []
    anim_rules: list[str] = []

    keyframes_blocks.append(
        _arc_keyframes("cpu-base-anim", CPU_RADIUS, summary, lambda m: m.stock_cpu_pct, lambda m: m.delta_cpu_pct, "baseline")
    )
    keyframes_blocks.append(
        _arc_keyframes("cpu-delta-anim", CPU_RADIUS, summary, lambda m: m.stock_cpu_pct, lambda m: m.delta_cpu_pct, "delta")
    )
    keyframes_blocks.append(
        _arc_keyframes("gpu-base-anim", GPU_RADIUS, summary, lambda m: m.stock_gpu_pct, lambda m: m.delta_gpu_pct, "baseline")
    )
    keyframes_blocks.append(
        _arc_keyframes("gpu-delta-anim", GPU_RADIUS, summary, lambda m: m.stock_gpu_pct, lambda m: m.delta_gpu_pct, "delta")
    )

    arc_easing = "linear" if summary.resolution_sensitive else "cubic-bezier(0.22, 1, 0.36, 1)"
    anim_rules.extend([
        f"      .cpu-base {{ animation: cpu-base-anim {duration:.2f}s {arc_easing} 1 both; }}",
        f"      .cpu-delta {{ animation: cpu-delta-anim {duration:.2f}s {arc_easing} 1 both; }}",
        f"      .gpu-base {{ animation: gpu-base-anim {duration:.2f}s {arc_easing} 1 both; }}",
        f"      .gpu-delta {{ animation: gpu-delta-anim {duration:.2f}s {arc_easing} 1 both; }}",
    ])

    # Build discrete text count-up / resolution-sweep elements.
    metric_specs: list[tuple[str, Callable[[ResolutionMeasurement], float], Callable[[float], str], float, float, str, str]] = [
        ("cpu-pct", lambda m: m.delta_cpu_pct, format_pct, 160.0, 66.0, "start", "metric-pct cpu-text"),
        ("ram-mb", lambda m: m.delta_ram_mb, format_mb, 340.0, 65.0, "end", "metric-mem"),
        ("gpu-pct", lambda m: m.delta_gpu_pct, format_pct, 160.0, 123.0, "start", "metric-pct gpu-text"),
        ("vram-mb", lambda m: m.delta_vram_mb, format_mb, 340.0, 122.0, "end", "metric-mem"),
    ]
    metric_elements: dict[str, list[str]] = {}

    for key, getter, formatter, x, y, anchor, css_class in metric_specs:
        final_label = formatter(getter(ref))
        segments = _metric_timeline_segments(summary, getter)
        intervals_by_label, order = _build_discrete_timeline(segments, formatter, final_label)
        elements: list[str] = []
        for idx, label in enumerate(order):
            is_final = label == final_label
            base_class = "val-final" if is_final else "val-step"
            cls = f"{key}-s{idx}"
            intervals = intervals_by_label[label]
            # Only animate if label is not permanently visible from 0% to 100%.
            always_on = is_final and len(intervals) == 1 and intervals[0][0] <= 0.001 and intervals[0][1] >= 99.999
            if not always_on:
                kf_name = f"kf-{cls}"
                keyframes_blocks.append(_step_opacity_keyframes(kf_name, intervals, is_final))
                anim_rules.append(f"      .{cls} {{ animation: {kf_name} {duration:.2f}s step-end 1 both; }}")
            elements.append(
                f'    <text x="{x:.1f}" y="{y:.1f}" text-anchor="{anchor}" '
                f'class="{css_class} {base_class} {cls}">{escape(label)}</text>'
            )
        metric_elements[key] = elements

    # Center resolution labels (static 1080p unless resolution-sensitive).
    center_res_elements: list[str] = []
    if summary.resolution_sensitive:
        res_windows = [
            ("1080p", [(0.0, 34.0), (90.0, 100.0)], True),
            ("1440p", [(34.0, 61.0)], False),
            ("4K", [(61.0, 90.0)], False),
        ]
        for idx, (res_label, windows, is_final) in enumerate(res_windows):
            cls = f"res-s{idx}"
            base_class = "val-final" if is_final else "val-step"
            kf_name = f"kf-{cls}"
            keyframes_blocks.append(_step_opacity_keyframes(kf_name, windows, is_final))
            anim_rules.append(f"      .{cls} {{ animation: {kf_name} {duration:.2f}s step-end 1 both; }}")
            center_res_elements.append(
                f'    <text x="{GAUGE_CX:.1f}" y="{GAUGE_CY - 2.0:.1f}" text-anchor="middle" '
                f'class="center-res {base_class} {cls}">{escape(res_label)}</text>'
            )
    else:
        center_res_elements.append(
            f'    <text x="{GAUGE_CX:.1f}" y="{GAUGE_CY - 2.0:.1f}" text-anchor="middle" '
            f'class="center-res val-final">{escape(ref.resolution)}</text>'
        )

    # Description and condition pill entrance (always one-shot, crisp and brief).
    keyframes_blocks.append(
        "\n".join([
            "      @keyframes fade-up {",
            "        0% { opacity: 0; transform: translateY(5px); }",
            "        100% { opacity: 1; transform: translateY(0); }",
            "      }",
        ])
    )
    anim_rules.extend([
        "      .desc-group { animation: fade-up 0.42s cubic-bezier(0.22, 1, 0.36, 1) 0.35s 1 both; }",
        "      .pills-group { animation: fade-up 0.42s cubic-bezier(0.22, 1, 0.36, 1) 0.50s 1 both; }",
    ])

    # Build condition pills with deterministic horizontal layout inside [20, 340].
    pill_nodes: list[str] = []
    pill_x = 20.0
    pill_gap = 6.0
    for cond in summary.conditions:
        pw = _estimate_pill_width(cond)
        if pill_x + pw > 340.5 and pill_nodes:
            break
        pill_nodes.append(
            f'      <rect x="{pill_x:.1f}" y="{pill_y}" width="{pw:.1f}" height="21" rx="10.5" class="pill-bg"/>\n'
            f'      <text x="{pill_x + pw / 2.0:.1f}" y="{pill_y + 14.0:.1f}" text-anchor="middle" class="pill-text">{escape(cond)}</text>'
        )
        pill_x += pw + pill_gap

    desc_nodes = [
        f'      <text x="20" y="{170 + i * 16}" class="desc-text">{escape(line)}</text>'
        for i, line in enumerate(desc_lines)
    ]

    title_text = f"{summary.title} Performance Profile"
    desc_aria = accessible_alt_text(summary)

    css = f"""    svg {{
      font-family: {FONT_STACK};
      text-rendering: geometricPrecision;
    }}
    .card {{ fill: {palette.card_bg}; stroke: {palette.card_border}; stroke-width: 1; }}
    .divider {{ stroke: {palette.divider}; stroke-width: 1; }}
    .divider-fade {{ stroke: url(#div-grad); stroke-width: 1; }}
    .ring-track {{ fill: none; stroke: {palette.track}; stroke-width: {RING_STROKE_WIDTH}; stroke-linecap: round; }}
    .cpu-base {{ fill: none; stroke: {palette.baseline}; stroke-width: {RING_STROKE_WIDTH}; stroke-linecap: round; }}
    .cpu-delta {{ fill: none; stroke: url(#cpu-grad); stroke-width: {RING_STROKE_WIDTH}; stroke-linecap: round; }}
    .gpu-base {{ fill: none; stroke: {palette.baseline}; stroke-width: {RING_STROKE_WIDTH}; stroke-linecap: round; }}
    .gpu-delta {{ fill: none; stroke: url(#gpu-grad); stroke-width: {RING_STROKE_WIDTH}; stroke-linecap: round; }}
    .dot-cpu {{ fill: {palette.cpu_accent}; }}
    .dot-gpu {{ fill: {palette.gpu_accent}; }}
    .center-res {{ font-size: 13.5px; font-weight: 600; letter-spacing: -0.01em; fill: {palette.text_primary}; }}
    .center-hz {{ font-size: 10.5px; font-weight: 500; fill: {palette.text_muted}; }}
    .label-cpu {{ font-size: 10px; font-weight: 600; letter-spacing: 0.06em; fill: {palette.cpu_accent}; }}
    .label-gpu {{ font-size: 10px; font-weight: 600; letter-spacing: 0.06em; fill: {palette.gpu_accent}; }}
    .label-mem {{ font-size: 10px; font-weight: 600; letter-spacing: 0.06em; fill: {palette.text_muted}; }}
    .metric-pct {{ font-size: 20px; font-weight: 700; letter-spacing: -0.02em; font-variant-numeric: tabular-nums; }}
    .cpu-text {{ fill: {palette.cpu_accent}; }}
    .gpu-text {{ fill: {palette.gpu_accent}; }}
    .metric-mem {{ font-size: 14.5px; font-weight: 600; fill: {palette.text_primary}; font-variant-numeric: tabular-nums; }}
    .desc-text {{ font-size: 11.5px; font-weight: 400; fill: {palette.text_secondary}; }}
    .pill-bg {{ fill: {palette.pill_bg}; stroke: {palette.pill_border}; stroke-width: 1; }}
    .pill-text {{ font-size: 10.5px; font-weight: 500; fill: {palette.pill_text}; }}
    .val-final {{ opacity: 1; }}
    .val-step {{ opacity: 0; }}
{chr(10).join(keyframes_blocks)}
    @media (prefers-reduced-motion: no-preference) {{
{chr(10).join(anim_rules)}
    }}"""

    svg_parts = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {SVG_WIDTH} {SVG_HEIGHT}" width="{SVG_WIDTH}" height="{SVG_HEIGHT}" role="img" aria-labelledby="title desc">',
        f"  <title id=\"title\">{escape(title_text)}</title>",
        f"  <desc id=\"desc\">{escape(desc_aria)}</desc>",
        "  <defs>",
        f'    <linearGradient id="cpu-grad" gradientUnits="userSpaceOnUse" x1="{GAUGE_CX - CPU_RADIUS:.1f}" y1="{GAUGE_CY + CPU_RADIUS:.1f}" x2="{GAUGE_CX + CPU_RADIUS:.1f}" y2="{GAUGE_CY - CPU_RADIUS:.1f}">',
        f'      <stop offset="0%" stop-color="{palette.cpu_grad_start}"/>',
        f'      <stop offset="100%" stop-color="{palette.cpu_grad_end}"/>',
        "    </linearGradient>",
        f'    <linearGradient id="gpu-grad" gradientUnits="userSpaceOnUse" x1="{GAUGE_CX - GPU_RADIUS:.1f}" y1="{GAUGE_CY + GPU_RADIUS:.1f}" x2="{GAUGE_CX + GPU_RADIUS:.1f}" y2="{GAUGE_CY - GPU_RADIUS:.1f}">',
        f'      <stop offset="0%" stop-color="{palette.gpu_grad_start}"/>',
        f'      <stop offset="100%" stop-color="{palette.gpu_grad_end}"/>',
        "    </linearGradient>",
        '    <linearGradient id="div-grad" gradientUnits="userSpaceOnUse" x1="20" y1="149" x2="340" y2="149">',
        f'      <stop offset="0%" stop-color="{palette.divider}" stop-opacity="0.2"/>',
        f'      <stop offset="15%" stop-color="{palette.divider}" stop-opacity="1"/>',
        f'      <stop offset="85%" stop-color="{palette.divider}" stop-opacity="1"/>',
        f'      <stop offset="100%" stop-color="{palette.divider}" stop-opacity="0.2"/>',
        "    </linearGradient>",
        "  </defs>",
        "  <style>",
        css,
        "  </style>",
        f'  <rect x="0.5" y="0.5" width="{SVG_WIDTH - 1}" height="{SVG_HEIGHT - 1}" rx="14" class="card"/>',
        '  <g id="gauges">',
        f'    <path d="{cpu_path}" class="ring-track"/>',
        f'    <path d="{cpu_path}" class="cpu-delta" stroke-dasharray="{cpu_len:.3f} {cpu_len + 4.0:.3f}" stroke-dashoffset="{cpu_tot_off:.3f}" opacity="{1 if show_cpu_delta else 0}"/>',
        f'    <path d="{cpu_path}" class="cpu-base" stroke-dasharray="{cpu_len:.3f} {cpu_len + 4.0:.3f}" stroke-dashoffset="{cpu_base_off:.3f}" opacity="{1 if show_cpu_base else 0}"/>',
        f'    <path d="{gpu_path}" class="ring-track"/>',
        f'    <path d="{gpu_path}" class="gpu-delta" stroke-dasharray="{gpu_len:.3f} {gpu_len + 4.0:.3f}" stroke-dashoffset="{gpu_tot_off:.3f}" opacity="{1 if show_gpu_delta else 0}"/>',
        f'    <path d="{gpu_path}" class="gpu-base" stroke-dasharray="{gpu_len:.3f} {gpu_len + 4.0:.3f}" stroke-dashoffset="{gpu_base_off:.3f}" opacity="{1 if show_gpu_base else 0}"/>',
        *center_res_elements,
        f'    <text x="{GAUGE_CX:.1f}" y="{GAUGE_CY + 13.0:.1f}" text-anchor="middle" class="center-hz">{escape(hz_text)}</text>',
        "  </g>",
        '  <g id="metrics">',
        '    <circle cx="163" cy="38.5" r="2.7" class="dot-cpu"/>',
        '    <text x="170" y="42" class="label-cpu">CPU</text>',
        '    <text x="340" y="42" text-anchor="end" class="label-mem">RAM</text>',
        *metric_elements["cpu-pct"],
        *metric_elements["ram-mb"],
        '    <line x1="160" y1="81" x2="340" y2="81" class="divider"/>',
        '    <circle cx="163" cy="95.5" r="2.7" class="dot-gpu"/>',
        '    <text x="170" y="99" class="label-gpu">GPU</text>',
        '    <text x="340" y="99" text-anchor="end" class="label-mem">VRAM</text>',
        *metric_elements["gpu-pct"],
        *metric_elements["vram-mb"],
        "  </g>",
        '  <line x1="20" y1="149" x2="340" y2="149" class="divider-fade"/>',
        '  <g id="description" class="desc-group">',
        *desc_nodes,
        "  </g>",
    ]
    if pill_nodes:
        svg_parts.extend([
            '  <g id="conditions" class="pills-group">',
            *pill_nodes,
            "  </g>",
        ])
    svg_parts.append("</svg>\n")
    return "\n".join(svg_parts)


def accessible_idle_alt_text(idle: IdleMeasurement) -> str:
    return (
        f"Hyprimate at rest: CPU {format_pct(idle.delta_cpu_pct)} frame budget ({format_mb(idle.delta_ram_mb)} RAM), "
        f"GPU {format_pct(idle.delta_gpu_pct)} frame budget ({format_mb(idle.delta_vram_mb)} VRAM)."
    )


def render_idle_svg(idle: IdleMeasurement, theme: str = "dark") -> str:
    """Render an ultra-short, wide animated README banner showing overhead at rest."""
    if theme not in THEMES:
        raise ValueError(f"unsupported theme {theme!r}; expected one of {sorted(THEMES)}")
    palette = THEMES[theme]
    duration = STANDARD_DURATION_S

    cx, cy = 32.0, 29.5
    cpu_r, gpu_r, stroke_w = 16.5, 10.5, 4.0
    cpu_path = _arc_path(cx, cy, cpu_r)
    gpu_path = _arc_path(cx, cy, gpu_r)
    cpu_len = _arc_length(cpu_r)
    gpu_len = _arc_length(gpu_r)
    cpu_base_off, cpu_tot_off, show_cpu_base, show_cpu_delta = _arc_offsets(
        cpu_r, idle.stock_cpu_pct, idle.delta_cpu_pct
    )
    gpu_base_off, gpu_tot_off, show_gpu_base, show_gpu_delta = _arc_offsets(
        gpu_r, idle.stock_gpu_pct, idle.delta_gpu_pct
    )

    keyframes_blocks: list[str] = []
    anim_rules: list[str] = []

    def single_arc_kf(name: str, length: float, target_off: float, visible: bool) -> str:
        vis = 1 if visible else 0
        return "\n".join([
            f"      @keyframes {name} {{",
            f"        0.000% {{ stroke-dashoffset: {length:.3f}; opacity: 0; }}",
            f"        2.000% {{ stroke-dashoffset: {length:.3f}; opacity: {vis}; }}",
            f"        74.000% {{ stroke-dashoffset: {target_off:.3f}; opacity: {vis}; }}",
            f"        100.000% {{ stroke-dashoffset: {target_off:.3f}; opacity: {vis}; }}",
            "      }",
        ])

    keyframes_blocks.extend([
        single_arc_kf("cpu-base-anim", cpu_len, cpu_base_off, show_cpu_base),
        single_arc_kf("cpu-delta-anim", cpu_len, cpu_tot_off, show_cpu_delta),
        single_arc_kf("gpu-base-anim", gpu_len, gpu_base_off, show_gpu_base),
        single_arc_kf("gpu-delta-anim", gpu_len, gpu_tot_off, show_gpu_delta),
    ])
    arc_easing = "cubic-bezier(0.22, 1, 0.36, 1)"
    anim_rules.extend([
        f"      .cpu-base {{ animation: cpu-base-anim {duration:.2f}s {arc_easing} 1 both; }}",
        f"      .cpu-delta {{ animation: cpu-delta-anim {duration:.2f}s {arc_easing} 1 both; }}",
        f"      .gpu-base {{ animation: gpu-base-anim {duration:.2f}s {arc_easing} 1 both; }}",
        f"      .gpu-delta {{ animation: gpu-delta-anim {duration:.2f}s {arc_easing} 1 both; }}",
    ])

    metric_specs = [
        ("cpu-pct", idle.delta_cpu_pct, format_pct, 162.0, 41.0, "start", "metric-pct cpu-text"),
        ("ram-mb", idle.delta_ram_mb, format_mb, 376.0, 40.0, "end", "metric-mem"),
        ("gpu-pct", idle.delta_gpu_pct, format_pct, 422.0, 41.0, "start", "metric-pct gpu-text"),
        ("vram-mb", idle.delta_vram_mb, format_mb, 636.0, 40.0, "end", "metric-mem"),
    ]
    metric_elements: dict[str, list[str]] = {}
    for key, value, formatter, x, y, anchor, css_class in metric_specs:
        final_label = formatter(value)
        segments = [
            (0.0, 4.0, 0.0, 0.0, 1),
            (4.0, 72.0, 0.0, value, 6),
            (72.0, 100.0, value, value, 1),
        ]
        intervals_by_label, order = _build_discrete_timeline(segments, formatter, final_label)
        elements: list[str] = []
        for idx, label in enumerate(order):
            is_final = label == final_label
            base_class = "val-final" if is_final else "val-step"
            cls = f"{key}-s{idx}"
            intervals = intervals_by_label[label]
            always_on = is_final and len(intervals) == 1 and intervals[0][0] <= 0.001 and intervals[0][1] >= 99.999
            if not always_on:
                kf_name = f"kf-{cls}"
                keyframes_blocks.append(_step_opacity_keyframes(kf_name, intervals, is_final))
                anim_rules.append(f"      .{cls} {{ animation: {kf_name} {duration:.2f}s step-end 1 both; }}")
            elements.append(
                f'    <text x="{x:.1f}" y="{y:.1f}" text-anchor="{anchor}" '
                f'class="{css_class} {base_class} {cls}">{escape(label)}</text>'
            )
        metric_elements[key] = elements

    keyframes_blocks.append(
        "\n".join([
            "      @keyframes fade-in-subtle {",
            "        0% { opacity: 0; transform: translateY(3px); }",
            "        100% { opacity: 1; transform: translateY(0); }",
            "      }",
        ])
    )
    anim_rules.append(
        "      .info-group { animation: fade-in-subtle 0.38s cubic-bezier(0.22, 1, 0.36, 1) 0.15s 1 both; }"
    )

    css = f"""    svg {{
      font-family: {FONT_STACK};
      text-rendering: geometricPrecision;
    }}
    .card {{ fill: {palette.card_bg}; stroke: {palette.card_border}; stroke-width: 1; }}
    .v-divider-1 {{ stroke: url(#vdiv-1); stroke-width: 1; }}
    .v-divider-2 {{ stroke: url(#vdiv-2); stroke-width: 1; }}
    .ring-track {{ fill: none; stroke: {palette.track}; stroke-width: {stroke_w}; stroke-linecap: round; }}
    .cpu-base {{ fill: none; stroke: {palette.baseline}; stroke-width: {stroke_w}; stroke-linecap: round; }}
    .cpu-delta {{ fill: none; stroke: url(#cpu-grad); stroke-width: {stroke_w}; stroke-linecap: round; }}
    .gpu-base {{ fill: none; stroke: {palette.baseline}; stroke-width: {stroke_w}; stroke-linecap: round; }}
    .gpu-delta {{ fill: none; stroke: url(#gpu-grad); stroke-width: {stroke_w}; stroke-linecap: round; }}
    .dot-cpu {{ fill: {palette.cpu_accent}; }}
    .dot-gpu {{ fill: {palette.gpu_accent}; }}
    .info-title {{ font-size: 13px; font-weight: 600; fill: {palette.text_primary}; }}
    .label-cpu {{ font-size: 9.5px; font-weight: 600; letter-spacing: 0.06em; fill: {palette.cpu_accent}; }}
    .label-gpu {{ font-size: 9.5px; font-weight: 600; letter-spacing: 0.06em; fill: {palette.gpu_accent}; }}
    .label-mem {{ font-size: 9.5px; font-weight: 600; letter-spacing: 0.06em; fill: {palette.text_muted}; }}
    .metric-pct {{ font-size: 16.5px; font-weight: 700; letter-spacing: -0.02em; font-variant-numeric: tabular-nums; }}
    .cpu-text {{ fill: {palette.cpu_accent}; }}
    .gpu-text {{ fill: {palette.gpu_accent}; }}
    .metric-mem {{ font-size: 13px; font-weight: 600; fill: {palette.text_primary}; font-variant-numeric: tabular-nums; }}
    .val-final {{ opacity: 1; }}
    .val-step {{ opacity: 0; }}
{chr(10).join(keyframes_blocks)}
    @media (prefers-reduced-motion: no-preference) {{
{chr(10).join(anim_rules)}
    }}"""

    def vdiv_grad(gid: str, x: int) -> list[str]:
        return [
            f'    <linearGradient id="{gid}" gradientUnits="userSpaceOnUse" x1="{x}" y1="10" x2="{x}" y2="46">',
            f'      <stop offset="0%" stop-color="{palette.divider}" stop-opacity="0.15"/>',
            f'      <stop offset="25%" stop-color="{palette.divider}" stop-opacity="1"/>',
            f'      <stop offset="75%" stop-color="{palette.divider}" stop-opacity="1"/>',
            f'      <stop offset="100%" stop-color="{palette.divider}" stop-opacity="0.15"/>',
            "    </linearGradient>",
        ]

    svg_parts = [
        f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 {IDLE_SVG_WIDTH} {IDLE_SVG_HEIGHT}" width="{IDLE_SVG_WIDTH}" height="{IDLE_SVG_HEIGHT}" role="img" aria-labelledby="title desc">',
        '  <title id="title">Hyprimate Overhead at Rest</title>',
        f'  <desc id="desc">{escape(accessible_idle_alt_text(idle))}</desc>',
        "  <defs>",
        f'    <linearGradient id="cpu-grad" gradientUnits="userSpaceOnUse" x1="{cx - cpu_r:.1f}" y1="{cy + cpu_r:.1f}" x2="{cx + cpu_r:.1f}" y2="{cy - cpu_r:.1f}">',
        f'      <stop offset="0%" stop-color="{palette.cpu_grad_start}"/>',
        f'      <stop offset="100%" stop-color="{palette.cpu_grad_end}"/>',
        "    </linearGradient>",
        f'    <linearGradient id="gpu-grad" gradientUnits="userSpaceOnUse" x1="{cx - gpu_r:.1f}" y1="{cy + gpu_r:.1f}" x2="{cx + gpu_r:.1f}" y2="{cy - gpu_r:.1f}">',
        f'      <stop offset="0%" stop-color="{palette.gpu_grad_start}"/>',
        f'      <stop offset="100%" stop-color="{palette.gpu_grad_end}"/>',
        "    </linearGradient>",
        *vdiv_grad("vdiv-1", 138),
        *vdiv_grad("vdiv-2", 399),
        "  </defs>",
        "  <style>",
        css,
        "  </style>",
        f'  <rect x="0.5" y="0.5" width="{IDLE_SVG_WIDTH - 1}" height="{IDLE_SVG_HEIGHT - 1}" rx="12" class="card"/>',
        '  <g id="gauges">',
        f'    <path d="{cpu_path}" class="ring-track"/>',
        f'    <path d="{cpu_path}" class="cpu-delta" stroke-dasharray="{cpu_len:.3f} {cpu_len + 4.0:.3f}" stroke-dashoffset="{cpu_tot_off:.3f}" opacity="{1 if show_cpu_delta else 0}"/>',
        f'    <path d="{cpu_path}" class="cpu-base" stroke-dasharray="{cpu_len:.3f} {cpu_len + 4.0:.3f}" stroke-dashoffset="{cpu_base_off:.3f}" opacity="{1 if show_cpu_base else 0}"/>',
        f'    <path d="{gpu_path}" class="ring-track"/>',
        f'    <path d="{gpu_path}" class="gpu-delta" stroke-dasharray="{gpu_len:.3f} {gpu_len + 4.0:.3f}" stroke-dashoffset="{gpu_tot_off:.3f}" opacity="{1 if show_gpu_delta else 0}"/>',
        f'    <path d="{gpu_path}" class="gpu-base" stroke-dasharray="{gpu_len:.3f} {gpu_len + 4.0:.3f}" stroke-dashoffset="{gpu_base_off:.3f}" opacity="{1 if show_gpu_base else 0}"/>',
        "  </g>",
        '  <g id="info" class="info-group">',
        '    <text x="64" y="32.5" class="info-title">At Rest</text>',
        "  </g>",
        '  <line x1="138" y1="10" x2="138" y2="46" class="v-divider-1"/>',
        '  <g id="cpu-metrics">',
        '    <circle cx="165" cy="18.5" r="2.2" class="dot-cpu"/>',
        '    <text x="171.5" y="21.5" class="label-cpu">CPU</text>',
        '    <text x="376" y="21.5" text-anchor="end" class="label-mem">RAM</text>',
        *metric_elements["cpu-pct"],
        *metric_elements["ram-mb"],
        "  </g>",
        '  <line x1="399" y1="10" x2="399" y2="46" class="v-divider-2"/>',
        '  <g id="gpu-metrics">',
        '    <circle cx="425" cy="18.5" r="2.2" class="dot-gpu"/>',
        '    <text x="431.5" y="21.5" class="label-gpu">GPU</text>',
        '    <text x="636" y="21.5" text-anchor="end" class="label-mem">VRAM</text>',
        *metric_elements["gpu-pct"],
        *metric_elements["vram-mb"],
        "  </g>",
        "</svg>\n",
    ]
    return "\n".join(svg_parts)
