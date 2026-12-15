"""Wiki Markdown integration, centralized methodology doc, and local HTML preview."""

from __future__ import annotations

from html import escape
from pathlib import Path

from .schema import (
    BENCHMARK_RESOLUTIONS,
    MeasurementsDocument,
    RESOLUTION_SENSITIVE_CPU_DELTA_PCT_GROWTH,
    RESOLUTION_SENSITIVE_GPU_DELTA_PCT_GROWTH,
    RESOLUTION_SENSITIVE_GPU_MIN_GROWTH_WITH_RATIO,
    RESOLUTION_SENSITIVE_GPU_RATIO,
    StyleSummary,
    format_mb,
    format_pct,
)
from .svg import (
    IDLE_SVG_HEIGHT,
    IDLE_SVG_WIDTH,
    SVG_HEIGHT,
    SVG_WIDTH,
    accessible_alt_text,
    accessible_idle_alt_text,
    render_idle_svg,
    render_svg,
)

PERF_BEGIN = "<!-- BEGIN GENERATED PERFORMANCE -->"
PERF_END = "<!-- END GENERATED PERFORMANCE -->"
METHODOLOGY_BEGIN = "<!-- BEGIN GENERATED METHODOLOGY -->"
METHODOLOGY_END = "<!-- END GENERATED METHODOLOGY -->"

ANIMATION_DISCLAIMER = "Avg. percent increase over base compositor. Only takes effect during animations."
IDLE_DISCLAIMER = "Avg. increase over base compositor at rest. Click an effect below to see its impact when animating."

DEFAULT_PREVIEW_BASE_URL = "https://raw.githubusercontent.com/JustinBacher/hyprimate/main/"
DEFAULT_ASSETS_URL_PREFIX = "https://raw.githubusercontent.com/JustinBacher/hyprimate/main/docs/media/perf"
DEFAULT_PREVIEW_WIDTH = 420
DEFAULT_PREVIEW_HEIGHT = SVG_HEIGHT  # Exact 16:9 height match (420 / 236 = 1.78).


def replace_region(text: str, begin: str, end: str, body: str, label: str) -> str:
    if text.count(begin) != 1 or text.count(end) != 1 or text.index(begin) >= text.index(end):
        raise ValueError(f"{label} must contain exactly one ordered pair of {begin} / {end} markers")
    start = text.index(begin) + len(begin)
    return text[:start] + "\n" + body + "\n" + text[text.index(end):]


def _join_url(base: str, rel: str) -> str:
    if not base:
        return rel
    return base.rstrip("/") + "/" + rel.lstrip("/")


def render_wiki_performance_block(
    summary: StyleSummary,
    *,
    assets_prefix: str = DEFAULT_ASSETS_URL_PREFIX,
    preview_base_url: str = DEFAULT_PREVIEW_BASE_URL,
    methodology_link: str = "Performance-Methodology",
    layout: str = "inline",
    preview_width: int = DEFAULT_PREVIEW_WIDTH,
    preview_height: int = DEFAULT_PREVIEW_HEIGHT,
    include_preview: bool = True,
) -> str:
    """Render the Wiki Markdown/HTML block pairing preview (left) and SVG profile (right)."""
    dark_src = _join_url(assets_prefix, f"{summary.slug}-dark.svg")
    light_src = _join_url(assets_prefix, f"{summary.slug}-light.svg")
    preview_src = _join_url(preview_base_url, summary.preview_file)
    alt_perf = escape(accessible_alt_text(summary), quote=True)
    alt_preview = escape(f"{summary.title} animation preview", quote=True)

    picture = "\n".join([
        "<picture>",
        f'  <source media="(prefers-color-scheme: dark)" srcset="{escape(dark_src, quote=True)}">',
        f'  <source media="(prefers-color-scheme: light)" srcset="{escape(light_src, quote=True)}">',
        f'  <img src="{escape(light_src, quote=True)}" width="{SVG_WIDTH}" height="{SVG_HEIGHT}" alt="{alt_perf}">',
        "</picture>",
    ])

    caption = (
        f'<p align="center"><sub>{escape(ANIMATION_DISCLAIMER)} · '
        f'<a href="{escape(methodology_link, quote=True)}">Methodology</a></sub></p>'
    )

    if not include_preview:
        return f'<p align="center">\n{picture}\n</p>\n{caption}'

    if layout == "inline":
        hero = (
            '<p align="center">\n'
            f'  <img src="{escape(preview_src, quote=True)}" width="{preview_width}" '
            f'height="{preview_height}" alt="{alt_preview}">&nbsp;&nbsp;{picture}\n'
            "</p>"
        )
        return f"{hero}\n{caption}"

    if layout == "table":
        hero = "\n".join([
            "<table>",
            "  <tr>",
            '    <td width="56%" valign="top">',
            f'      <img src="{escape(preview_src, quote=True)}" width="{preview_width}" alt="{alt_preview}">',
            "    </td>",
            '    <td width="44%" valign="top">',
            "\n".join("      " + line for line in picture.splitlines()),
            "    </td>",
            "  </tr>",
            "</table>",
        ])
        return f"{hero}\n{caption}"

    raise ValueError(f"unsupported wiki layout {layout!r}; expected 'inline' or 'table'")


def render_readme_idle_block(
    doc: MeasurementsDocument,
    *,
    assets_prefix: str = "docs/media/perf",
    methodology_link: str = "https://github.com/JustinBacher/hyprimate/wiki/Performance-Methodology",
) -> str:
    """Render a standalone README-ready <picture> snippet for the idle base-engine SVG."""
    if doc.idle is None:
        raise ValueError("measurements document does not contain an 'idle' base-engine measurement")
    dark_src = _join_url(assets_prefix, "hyprimate-idle-dark.svg")
    light_src = _join_url(assets_prefix, "hyprimate-idle-light.svg")
    alt_idle = escape(accessible_idle_alt_text(doc.idle), quote=True)
    return "\n".join([
        "<picture>",
        f'  <source media="(prefers-color-scheme: dark)" srcset="{escape(dark_src, quote=True)}">',
        f'  <source media="(prefers-color-scheme: light)" srcset="{escape(light_src, quote=True)}">',
        f'  <img src="{escape(light_src, quote=True)}" width="{IDLE_SVG_WIDTH}" height="{IDLE_SVG_HEIGHT}" alt="{alt_idle}">',
        "</picture>",
        f'<p><sub>{escape(IDLE_DISCLAIMER)} <a href="{escape(methodology_link, quote=True)}">Methodology</a></sub></p>',
    ])


def render_methodology_markdown(
    doc: MeasurementsDocument,
    summaries: dict[str, StyleSummary],
) -> str:
    """Render centralized Performance Methodology documentation from benchmark metadata & data."""
    env = doc.environment
    gpu_model = env.get("gpu_model", "Reference GPU (recorded in benchmark snapshot)")
    cpu_model = env.get("cpu_model", "Reference CPU (recorded in benchmark snapshot)")
    compositor = env.get("compositor", "Hyprland (isolated headless GPU session)")
    driver = env.get("gpu_driver", "Recorded per benchmark run")
    res_list = ", ".join(f"{label} (`{w}×{h}`)" for label, w, h in BENCHMARK_RESOLUTIONS)

    lines = [
        "# Performance Methodology",
        "",
        "Each animation Wiki page pairs its visual preview with an automatically generated performance profile derived from standardized benchmarks against the stock Hyprland compositor.",
        "",
        "## Frame-Budget Consumption vs. Hardware Utilization",
        "",
        "Hyprimate profiles report **frame-budget consumption**, not CPU or GPU utilization percentages:",
        "",
        "- **Frame-budget consumption (`%`)** is the measured execution time divided by one refresh period at the reference refresh rate (`16.67 ms` at `60 Hz`, `8.33 ms` at `120 Hz`):",
        "",
        "  ```text",
        "  frame_budget_% = (execution_time_ms / (1000 / refresh_hz)) * 100",
        "  ```",
        "",
        "- **Hardware utilization (`%`)** (such as `nvidia-smi` or CPU load monitors) fluctuates with dynamic clock scaling, power states, and unrelated background processes. A GPU idling at 300 MHz can report 40% utilization for a sub-millisecond shader, while a boosted GPU reports 4% for the exact same frame work.",
        "- Because frame-budget consumption is based on execution time, it directly represents how much of each display interval is spent preparing and rendering a frame. On faster hardware the percentage is smaller; on slower or integrated hardware it is proportionally larger, and higher refresh rates narrow the frame period proportionally.",
        "",
        "## Reading the Concentric Gauges",
        "",
        "Each profile shows two concentric open circular gauges with the reference resolution and refresh rate centered inside:",
        "",
        "- **Outer ring (blue):** CPU frame-budget consumption.",
        "- **Inner ring (purple):** GPU frame-budget consumption.",
        "- **Gray segment:** Stock compositor baseline performing the identical window or workspace workload with Hyprimate disabled.",
        "- **Colored segment:** Additional frame-budget consumption added by the Hyprimate animation at default settings.",
        "- **Right-hand metrics:** Additional CPU/GPU frame-budget percentage paired with right-aligned estimated additional **RAM** and **VRAM** consumption in MB.",
        "",
        "Animations that meet the objective resolution-sensitivity criteria animate smoothly through `1080p → 1440p → 4K` measurements before settling back at `1080p`. Users with `prefers-reduced-motion: reduce` enabled (or static SVG viewers) see the settled `1080p` state immediately with no animation.",
        "",
        "## Standardized Benchmark Protocol",
        "",
        "All measurements are collected automatically via `python3 tools/perf_profiles.py bench` inside an isolated, hardware-backed headless Hyprland session (`tests/nested/smoke_gpu_session.py`) with `HYPRIMATE_OUTPUT_TIMING=1` and Hyprimate's built-in profiler (`hyprctl hyprimate:profile`):",
        "",
        f"- **Resolutions tested:** {res_list} at `60 Hz`.",
        "- **Stock baseline pairing:** At every resolution, an identical scripted workload runs with Hyprimate animations disabled (`window.enabled = false`, `workspace.enabled = false`) and then with the target animation enabled at default settings.",
        "- **Window animation workload:** Standardized single-window open, drag/move trajectory, and close sequence using a floating window occupying `50% × 55%` of the output at each resolution, with compositor blur and shadows disabled so measurements isolate the animation itself.",
        "- **Workspace transition workload:** Standardized two-workspace round-trip transitions with consistent window layouts on both workspaces.",
        "- **Base engine (idle) measurement:** Measures compositor RSS and VRAM before vs. after loading `hyprimate.so` (with animations enabled but none running), plus `output_timing` frame CPU/GPU deltas during steady non-animating compositor frames.",
        "- **CPU measurement:** Calling-thread frame CPU delta over stock (`output_timing.thread_cpu` p50) plus any background worker-thread simulation CPU time per active frame (`Paper`, `Cloth`).",
        "- **GPU measurement:** Hardware GPU execution time measured via asynchronous `GL_EXT_disjoint_timer_query` (`frame_gpu_query_sum` / `gpu` p50) cross-checked against whole-frame output drain deltas (`output_timing.wall` vs. stock).",
        "- **RAM & VRAM measurement:** Additional memory combines Hyprimate's tracked per-animation peak resource accounting (`known_cpu_resource_peak_bytes`, `known_gpu_resource_peak_bytes`) with observed compositor RSS / DRM VRAM deltas over the stock baseline. Tracked resource peaks are honest lower bounds and exclude opaque driver caches.",
        "",
        "## Resolution Sensitivity & Cost-Driver Conditions",
        "",
        "Cost-driver conditions beneath each profile are derived objectively from measurements and configuration schema metadata—never subjective ratings:",
        "",
        f"- **Resolution-sensitive:** Triggered automatically when moving from `1080p` to `4K` increases additional GPU frame-budget consumption by at least `{RESOLUTION_SENSITIVE_GPU_DELTA_PCT_GROWTH:.1f}` percentage points, increases additional CPU frame-budget consumption by at least `{RESOLUTION_SENSITIVE_CPU_DELTA_PCT_GROWTH:.1f}` percentage points, or increases GPU frame-budget consumption by at least `{RESOLUTION_SENSITIVE_GPU_MIN_GROWTH_WITH_RATIO:.1f}` percentage points with a `{RESOLUTION_SENSITIVE_GPU_RATIO:.1f}×` or greater relative increase.",
        "- **Quality-sensitive:** The animation exposes user settings (such as `sampling_quality`, `simulation_quality`, `count`, `density`, or `gap_fill_blur`) that increase shader or simulation work above defaults.",
        "- **Worker-threaded:** Simulation work runs asynchronously on a dedicated background CPU worker thread.",
        "- **Window-size-sensitive:** Fragment shading area scales directly with the animating window's screen footprint.",
        "- **Capture pass:** Workspace transitions perform offscreen workspace or layer capture passes.",
        "",
        "## Reference Snapshot Environment",
        "",
        "| Field | Value |",
        "|---|---|",
        f"| Recorded at | `{doc.recorded_at or 'unrecorded'}` |",
        f"| Git commit | `{doc.git_commit or 'unrecorded'}` |",
        f"| Compositor | `{compositor}` |",
        f"| CPU | `{cpu_model}` |",
        f"| GPU | `{gpu_model}` |",
        f"| Driver | `{driver}` |",
        "",
        "## Summary Table (`1080p` / `1440p` / `4K` @ `60 Hz`)",
        "",
        "| Animation | Domain | CPU (+1080p / +4K) | GPU (+1080p / +4K) | RAM (+1080p) | VRAM (+1080p / +4K) | Conditions |",
        "|---|---|---|---|---|---|---|",
    ]

    for summary in summaries.values():
        m1080 = summary.resolutions["1080p"]
        m4k = summary.resolutions["4K"]
        cond_text = ", ".join(summary.conditions) if summary.conditions else "—"
        lines.append(
            f"| [{summary.title}]({summary.wiki_page[:-3]}) "
            f"| {summary.domain} "
            f"| {format_pct(m1080.delta_cpu_pct)} / {format_pct(m4k.delta_cpu_pct)} "
            f"| {format_pct(m1080.delta_gpu_pct)} / {format_pct(m4k.delta_gpu_pct)} "
            f"| {format_mb(m1080.delta_ram_mb)} "
            f"| {format_mb(m1080.delta_vram_mb)} / {format_mb(m4k.delta_vram_mb)} "
            f"| {cond_text} |"
        )

    if doc.idle is not None:
        lines.extend([
            "",
            "## Base Engine (Idle) Snapshot",
            "",
            f"Measured at `{doc.idle.resolution} · {int(round(doc.idle.refresh_hz))} Hz` with `hyprimate.so` loaded and animations enabled, while no animation is active:",
            "",
            "| Metric | Additional overhead over stock compositor |",
            "|---|---|",
            f"| CPU frame budget | `{format_pct(doc.idle.delta_cpu_pct)}` (`+{doc.idle.delta_cpu_ms:.3f} ms`) |",
            f"| GPU frame budget | `{format_pct(doc.idle.delta_gpu_pct)}` (`+{doc.idle.delta_gpu_ms:.3f} ms`) |",
            f"| Resident RAM | `{format_mb(doc.idle.delta_ram_mb)}` |",
            f"| Resident VRAM | `{format_mb(doc.idle.delta_vram_mb)}` |",
        ])

    lines.append("")
    return "\n".join(lines)


def write_wiki_outputs(
    doc: MeasurementsDocument,
    summaries: dict[str, StyleSummary],
    *,
    wiki_dir: Path | None = None,
    assets_dir: Path | None = None,
    methodology_doc: Path | None = None,
    assets_prefix: str = DEFAULT_ASSETS_URL_PREFIX,
    preview_base_url: str = DEFAULT_PREVIEW_BASE_URL,
    layout: str = "inline",
    check: bool = False,
) -> list[Path]:
    """Generate SVG assets, Wiki page blocks, and methodology docs; return stale paths if check=True."""
    planned: list[tuple[Path, str]] = []
    repo_root = Path(__file__).resolve().parents[2]

    target_assets_dirs: list[Path] = []
    if assets_dir is not None:
        target_assets_dirs.append(assets_dir)
    if wiki_dir is not None and not assets_prefix.startswith(("http://", "https://")):
        wiki_assets = wiki_dir / assets_prefix
        if wiki_assets not in target_assets_dirs:
            target_assets_dirs.append(wiki_assets)

    for summary in summaries.values():
        dark_svg = render_svg(summary, "dark")
        light_svg = render_svg(summary, "light")
        for out_dir in target_assets_dirs:
            planned.append((out_dir / f"{summary.slug}-dark.svg", dark_svg))
            planned.append((out_dir / f"{summary.slug}-light.svg", light_svg))

    if doc.idle is not None:
        idle_dark = render_idle_svg(doc.idle, "dark")
        idle_light = render_idle_svg(doc.idle, "light")
        for out_dir in target_assets_dirs:
            planned.append((out_dir / "hyprimate-idle-dark.svg", idle_dark))
            planned.append((out_dir / "hyprimate-idle-light.svg", idle_light))

    methodology_md = render_methodology_markdown(doc, summaries)
    if methodology_doc is not None:
        if methodology_doc.exists():
            existing = methodology_doc.read_text(encoding="utf-8")
            if METHODOLOGY_BEGIN in existing and METHODOLOGY_END in existing:
                content = replace_region(existing, METHODOLOGY_BEGIN, METHODOLOGY_END, methodology_md, str(methodology_doc))
            else:
                content = methodology_md
        else:
            content = methodology_md
        planned.append((methodology_doc, content))

    if wiki_dir is not None:
        wiki_meth = wiki_dir / "Performance-Methodology.md"
        if wiki_meth.exists():
            existing = wiki_meth.read_text(encoding="utf-8")
            if METHODOLOGY_BEGIN in existing and METHODOLOGY_END in existing:
                meth_content = replace_region(existing, METHODOLOGY_BEGIN, METHODOLOGY_END, methodology_md, str(wiki_meth))
            else:
                meth_content = methodology_md
        else:
            meth_content = methodology_md
        planned.append((wiki_meth, meth_content))

        for summary in summaries.values():
            page_path = wiki_dir / summary.wiki_page
            if not page_path.exists():
                raise FileNotFoundError(f"expected Wiki page not found: {page_path}")
            has_preview = (repo_root / summary.preview_file).is_file()
            block = render_wiki_performance_block(
                summary,
                assets_prefix=assets_prefix,
                preview_base_url=preview_base_url,
                layout=layout,
                include_preview=has_preview,
            )
            updated = replace_region(
                page_path.read_text(encoding="utf-8"),
                PERF_BEGIN,
                PERF_END,
                block,
                str(page_path),
            )
            planned.append((page_path, updated))

    stale: list[Path] = []
    for path, content in planned:
        if not path.exists() or path.read_text(encoding="utf-8") != content:
            stale.append(path)
            if not check:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(content, encoding="utf-8")
    return stale


def render_preview_html(
    summaries: dict[str, StyleSummary],
    assets_dir: Path,
    repo_root: Path,
    out_html: Path,
    doc: MeasurementsDocument | None = None,
) -> str:
    """Render an interactive local HTML QA page inspecting dark/light SVGs beside real previews."""
    cards: list[str] = []
    out_parent = out_html.resolve().parent

    def asset_uri(filename: str) -> str:
        target = assets_dir.resolve() / filename
        if target.is_relative_to(out_parent):
            return target.relative_to(out_parent).as_posix()
        return target.as_uri()

    if doc is not None and doc.idle is not None:
        idle_dark_uri = asset_uri("hyprimate-idle-dark.svg")
        idle_light_uri = asset_uri("hyprimate-idle-light.svg")
        cards.append(f"""
      <section class="style-row">
        <header>
          <h2>README Banner · At Rest</h2>
          <span class="meta">single horizontal SVG · 660 × 56</span>
          <button class="replay-one" type="button">↻ Replay</button>
        </header>
        <div class="hero">
          <div class="perf-col">
            <img class="perf-svg" data-dark="{escape(idle_dark_uri, quote=True)}" data-light="{escape(idle_light_uri, quote=True)}"
                 src="{escape(idle_dark_uri, quote=True)}" width="{IDLE_SVG_WIDTH}" height="{IDLE_SVG_HEIGHT}"
                 alt="{escape(accessible_idle_alt_text(doc.idle), quote=True)}">
            <p class="disclaimer">{escape(IDLE_DISCLAIMER)}</p>
          </div>
        </div>
      </section>""")

    for summary in summaries.values():
        dark_uri = asset_uri(f"{summary.slug}-dark.svg")
        light_uri = asset_uri(f"{summary.slug}-light.svg")
        preview_abs = (repo_root / summary.preview_file).resolve()
        preview_src = preview_abs.as_uri() if preview_abs.exists() else ""
        preview_img = (
            f'<img class="preview-img" src="{escape(preview_src, quote=True)}" '
            f'width="{DEFAULT_PREVIEW_WIDTH}" height="{DEFAULT_PREVIEW_HEIGHT}" alt="{escape(summary.title)} preview">'
            if preview_src
            else f'<div class="preview-placeholder">{escape(summary.title)} preview (missing {escape(summary.preview_file)})</div>'
        )
        badge = "1080p → 1440p → 4K → 1080p sweep" if summary.resolution_sensitive else "1080p entrance"
        cards.append(f"""
      <section class="style-row">
        <header>
          <h2>{escape(summary.title)}</h2>
          <span class="meta">{escape(summary.domain)} · {escape(badge)}</span>
          <button class="replay-one" type="button">↻ Replay</button>
        </header>
        <div class="hero">
          {preview_img}
          <div class="perf-col">
            <img class="perf-svg" data-dark="{escape(dark_uri, quote=True)}" data-light="{escape(light_uri, quote=True)}"
                 src="{escape(dark_uri, quote=True)}" width="{SVG_WIDTH}" height="{SVG_HEIGHT}"
                 alt="{escape(accessible_alt_text(summary), quote=True)}">
            <p class="disclaimer">{escape(ANIMATION_DISCLAIMER)}</p>
          </div>
        </div>
      </section>""")

    return f"""<!doctype html>
<html lang="en" data-theme="dark" data-viewport="desktop">
<head>
  <meta charset="utf-8">
  <meta name="viewport" content="width=device-width, initial-scale=1">
  <title>Hyprimate Wiki Performance Profile Preview</title>
  <style>
    :root {{
      --bg: #0d1117;
      --fg: #e6edf3;
      --muted: #8b949e;
      --border: #30363d;
      --surface: #161b22;
    }}
    html[data-theme="light"] {{
      --bg: #ffffff;
      --fg: #1f2328;
      --muted: #656d76;
      --border: #d0d7de;
      --surface: #f6f8fa;
    }}
    body {{
      margin: 0;
      padding: 24px;
      background: var(--bg);
      color: var(--fg);
      font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Helvetica, Arial, sans-serif;
    }}
    .toolbar {{
      display: flex;
      gap: 10px;
      align-items: center;
      margin-bottom: 24px;
      padding-bottom: 14px;
      border-bottom: 1px solid var(--border);
      flex-wrap: wrap;
    }}
    button {{
      background: var(--surface);
      color: var(--fg);
      border: 1px solid var(--border);
      border-radius: 6px;
      padding: 6px 12px;
      font-size: 13px;
      cursor: pointer;
    }}
    .wiki-canvas {{
      max-width: 890px;
      margin: 0 auto;
      transition: max-width 0.2s ease;
    }}
    html[data-viewport="mobile"] .wiki-canvas {{
      max-width: 440px;
    }}
    .style-row {{
      margin-bottom: 28px;
      padding-bottom: 24px;
      border-bottom: 1px solid var(--border);
    }}
    .style-row header {{
      display: flex;
      align-items: baseline;
      gap: 12px;
      margin-bottom: 10px;
    }}
    .style-row h2 {{
      margin: 0;
      font-size: 18px;
    }}
    .meta {{
      font-size: 12px;
      color: var(--muted);
    }}
    .hero {{
      display: flex;
      flex-wrap: wrap;
      gap: 12px;
      align-items: flex-start;
    }}
    .preview-img {{
      border-radius: 10px;
      max-width: 100%;
      height: auto;
      display: block;
    }}
    .preview-placeholder {{
      width: {DEFAULT_PREVIEW_WIDTH}px;
      height: {DEFAULT_PREVIEW_HEIGHT}px;
      border-radius: 10px;
      border: 1px dashed var(--border);
      display: grid;
      place-items: center;
      color: var(--muted);
      font-size: 13px;
    }}
    .perf-col {{
      display: flex;
      flex-direction: column;
      max-width: 100%;
    }}
    .disclaimer {{
      margin: 6px 2px 0;
      font-size: 11px;
      color: var(--muted);
    }}
    .perf-svg {{
      max-width: 100%;
      height: auto;
      display: block;
    }}
  </style>
</head>
<body>
  <div class="wiki-canvas">
    <div class="toolbar">
      <strong>GitHub Wiki Preview</strong>
      <button id="toggle-theme">Switch to Light</button>
      <button id="toggle-viewport">Switch to Mobile (440px)</button>
      <button id="replay">↻ Replay SVGs</button>
    </div>
{"".join(cards)}
  </div>
  <script>
    const root = document.documentElement;
    const svgs = () => Array.from(document.querySelectorAll('.perf-svg'));
    let seq = 0;
    function reloadOne(img) {{
      const theme = root.dataset.theme;
      const base = img.dataset[theme];
      const clone = img.cloneNode(true);
      clone.src = base + '#r=' + (++seq) + '-' + Date.now();
      img.replaceWith(clone);
    }}
    function reloadSvgs() {{
      for (const img of svgs()) {{
        reloadOne(img);
      }}
    }}
    const seen = new WeakSet();
    const observer = new IntersectionObserver((entries) => {{
      for (const entry of entries) {{
        if (entry.isIntersecting && !seen.has(entry.target)) {{
          seen.add(entry.target);
          reloadOne(entry.target);
        }}
      }}
    }}, {{ threshold: 0.35 }});
    for (const img of svgs()) {{
      observer.observe(img);
    }}
    document.addEventListener('click', (e) => {{
      if (e.target.matches('.replay-one')) {{
        const img = e.target.closest('.style-row').querySelector('.perf-svg');
        if (img) reloadOne(img);
      }}
    }});
    document.getElementById('toggle-theme').addEventListener('click', (e) => {{
      const next = root.dataset.theme === 'dark' ? 'light' : 'dark';
      root.dataset.theme = next;
      e.target.textContent = next === 'dark' ? 'Switch to Light' : 'Switch to Dark';
      reloadSvgs();
    }});
    document.getElementById('toggle-viewport').addEventListener('click', (e) => {{
      const next = root.dataset.viewport === 'desktop' ? 'mobile' : 'desktop';
      root.dataset.viewport = next;
      e.target.textContent = next === 'desktop' ? 'Switch to Mobile (440px)' : 'Switch to Desktop (890px)';
    }});
    document.getElementById('replay').addEventListener('click', reloadSvgs);
  </script>
</body>
</html>
"""
