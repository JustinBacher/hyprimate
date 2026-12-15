#!/usr/bin/env python3
"""Unit tests for the standalone Wiki performance profile tool (tools/perf_profiles.py)."""

from __future__ import annotations

import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))

from perf_profiles.bench import extract_idle_measurement, extract_resolution_measurement
from perf_profiles.schema import (
    BENCHMARK_RESOLUTIONS,
    IdleMeasurement,
    MeasurementsDocument,
    ResolutionMeasurement,
    SCHEMA_VERSION,
    StyleProfile,
    build_summary,
    format_mb,
    format_pct,
    is_resolution_sensitive,
    load_schema_styles,
    load_style_metadata,
    parse_measurements,
    save_measurements,
    validate_measurements,
)
from perf_profiles.svg import IDLE_SVG_HEIGHT, IDLE_SVG_WIDTH, THEMES, render_idle_svg, render_svg
from perf_profiles.wiki import (
    ANIMATION_DISCLAIMER,
    IDLE_DISCLAIMER,
    PERF_BEGIN,
    PERF_END,
    render_methodology_markdown,
    render_preview_html,
    render_readme_idle_block,
    render_wiki_performance_block,
    write_wiki_outputs,
)

SVG_NS = {"svg": "http://www.w3.org/2000/svg"}


def _sample_doc() -> MeasurementsDocument:
    styles_by_domain = load_schema_styles()
    styles: dict[str, StyleProfile] = {}
    for domain, names in styles_by_domain.items():
        for style in names:
            is_heavy = style in ("planet_hop", "lava", "smoke", "bubble")
            res: dict[str, ResolutionMeasurement] = {}
            for idx, (label, width, height) in enumerate(BENCHMARK_RESOLUTIONS):
                scale = (1.0, 1.7, 3.2)[idx] if is_heavy else (1.0, 1.05, 1.1)[idx]
                res[label] = ResolutionMeasurement(
                    resolution=label,
                    width=width,
                    height=height,
                    refresh_hz=60.0,
                    stock_cpu_ms=0.45 + 0.05 * idx,
                    stock_gpu_ms=0.65 + 0.20 * idx,
                    delta_cpu_ms=0.35 + (0.40 if style in ("paper", "cloth") else 0.10) * (1.0 + 0.1 * idx),
                    delta_gpu_ms=(1.8 if is_heavy else 0.30) * scale,
                    worker_cpu_ms=0.85 if style in ("paper", "cloth") else 0.0,
                    delta_ram_mb=12.0 if style in ("paper", "cloth", "planet_hop") else 3.0,
                    delta_vram_mb=(28.0 if is_heavy else 4.0) * scale,
                    samples=120,
                )
            styles[style] = StyleProfile(style=style, domain=domain, workload="unit-test", measurements=res)
    return MeasurementsDocument(
        schema_version=SCHEMA_VERSION,
        recorded_at="2026-12-15T00:00:00Z",
        git_commit="testsha",
        environment={
            "compositor": "Hyprland (test)",
            "cpu_model": "Test CPU",
            "gpu_model": "Test GPU",
            "gpu_driver": "Test Driver",
        },
        methodology={"refresh_hz": 60, "resolutions": ["1080p", "1440p", "4K"]},
        styles=styles,
        idle=IdleMeasurement(
            resolution="1080p",
            width=1920,
            height=1080,
            refresh_hz=60.0,
            stock_cpu_ms=0.43,
            stock_gpu_ms=0.16,
            delta_cpu_ms=0.006,
            delta_gpu_ms=0.009,
            delta_ram_mb=6.6,
            delta_vram_mb=22.0,
            samples=80,
        ),
    )


class PerfProfilesSchemaTests(unittest.TestCase):
    def test_metadata_matches_settings_json_styles_and_knobs(self):
        metadata = load_style_metadata()
        schema_styles = load_schema_styles()
        expected = set(schema_styles["window"]) | set(schema_styles["workspace"])
        self.assertEqual(set(metadata), expected)
        self.assertEqual(len(metadata), 12)

    def test_frame_budget_percentage_math(self):
        m = ResolutionMeasurement(
            resolution="1080p",
            width=1920,
            height=1080,
            refresh_hz=60.0,
            stock_cpu_ms=0.8333333,
            stock_gpu_ms=1.6666667,
            delta_cpu_ms=0.3333333,
            delta_gpu_ms=2.3333333,
            delta_ram_mb=12.0,
            delta_vram_mb=48.0,
            samples=100,
        )
        self.assertAlmostEqual(m.frame_budget_ms, 16.6667, places=3)
        self.assertAlmostEqual(m.stock_cpu_pct, 5.0, places=2)
        self.assertAlmostEqual(m.stock_gpu_pct, 10.0, places=2)
        self.assertAlmostEqual(m.delta_cpu_pct, 2.0, places=2)
        self.assertAlmostEqual(m.delta_gpu_pct, 14.0, places=2)
        self.assertEqual(format_pct(m.delta_cpu_pct), "+2%")
        self.assertEqual(format_pct(0.2), "<1%")
        self.assertEqual(format_mb(0.4), "<1 MB")
        self.assertEqual(format_mb(48.0), "+48 MB")

    def test_resolution_sensitivity_objective_detection(self):
        doc = _sample_doc()
        self.assertTrue(is_resolution_sensitive(doc.styles["planet_hop"]))
        self.assertTrue(is_resolution_sensitive(doc.styles["smoke"]))
        self.assertFalse(is_resolution_sensitive(doc.styles["construction"]))
        self.assertFalse(is_resolution_sensitive(doc.styles["rotation"]))

    def test_roundtrip_serialization_and_validation(self):
        doc = _sample_doc()
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "measurements.json"
            save_measurements(doc, path)
            reloaded = parse_measurements(json.loads(path.read_text(encoding="utf-8")))
            summaries = validate_measurements(reloaded)
            self.assertEqual(len(summaries), 12)
            self.assertIn("Resolution-sensitive", summaries["planet_hop"].conditions)
            self.assertIn("Worker-threaded", summaries["paper"].conditions)


class PerfProfilesSvgTests(unittest.TestCase):
    def test_svg_is_deterministic_valid_xml_and_follows_visual_contract(self):
        doc = _sample_doc()
        summaries = validate_measurements(doc)
        for style_name, summary in summaries.items():
            for theme in THEMES:
                svg_a = render_svg(summary, theme)
                svg_b = render_svg(summary, theme)
                self.assertEqual(svg_a, svg_b, "SVG generation must be byte-for-byte deterministic")

                root = ET.fromstring(svg_a)
                self.assertEqual(root.tag, "{http://www.w3.org/2000/svg}svg")
                # No JavaScript or foreignObject for GitHub Wiki <img> compatibility.
                self.assertNotIn("<script", svg_a)
                self.assertNotIn("<foreignObject", svg_a)
                # No continuous looping.
                self.assertNotIn("infinite", svg_a)
                # No subjective ratings or redundant legends.
                for forbidden in ("Light", "Moderate", "Heavy", "Extreme", "Stock baseline"):
                    self.assertNotIn(f">{forbidden}<", svg_a)
                # Descriptions must fit cleanly without ellipsis truncation.
                self.assertNotIn("…", svg_a)
                # Reduced-motion & final-state-first contract.
                self.assertIn("@media (prefers-reduced-motion: no-preference)", svg_a)
                self.assertIn(".val-final { opacity: 1; }", svg_a)
                self.assertIn(".val-step { opacity: 0; }", svg_a)
                # Right-aligned RAM & VRAM labels.
                self.assertIn('text-anchor="end" class="label-mem">RAM</text>', svg_a)
                self.assertIn('text-anchor="end" class="label-mem">VRAM</text>', svg_a)
                # Concentric gauges: track + delta + baseline for both CPU and GPU.
                self.assertIn('class="cpu-delta"', svg_a)
                self.assertIn('class="cpu-base"', svg_a)
                self.assertIn('class="gpu-delta"', svg_a)
                self.assertIn('class="gpu-base"', svg_a)

    def test_resolution_sweep_only_emitted_for_resolution_sensitive_styles(self):
        doc = _sample_doc()
        summaries = validate_measurements(doc)
        sweep_svg = render_svg(summaries["planet_hop"], "dark")
        static_res_svg = render_svg(summaries["construction"], "dark")

        self.assertIn(">1080p<", sweep_svg)
        self.assertIn(">1440p<", sweep_svg)
        self.assertIn(">4K<", sweep_svg)
        # 1080p is the final settled state (val-final); 1440p and 4K are val-step (hidden in static/reduced-motion).
        self.assertIn('class="center-res val-final res-s0">1080p</text>', sweep_svg)
        self.assertIn('class="center-res val-step res-s1">1440p</text>', sweep_svg)
        self.assertIn('class="center-res val-step res-s2">4K</text>', sweep_svg)

        self.assertIn(">1080p<", static_res_svg)
        self.assertNotIn(">1440p<", static_res_svg)
        self.assertNotIn(">4K<", static_res_svg)

    def test_idle_banner_svg_is_short_wide_deterministic_and_accessible(self):
        doc = _sample_doc()
        assert doc.idle is not None
        for theme in THEMES:
            svg_a = render_idle_svg(doc.idle, theme)
            svg_b = render_idle_svg(doc.idle, theme)
            self.assertEqual(svg_a, svg_b)
            root = ET.fromstring(svg_a)
            self.assertEqual(root.attrib["width"], str(IDLE_SVG_WIDTH))
            self.assertEqual(root.attrib["height"], str(IDLE_SVG_HEIGHT))
            self.assertNotIn("<script", svg_a)
            self.assertNotIn("infinite", svg_a)
            self.assertIn("@media (prefers-reduced-motion: no-preference)", svg_a)
            self.assertIn(">At Rest<", svg_a)
            self.assertNotIn("Zero active passes", svg_a)
            self.assertNotIn(">1080p<", svg_a)


class PerfProfilesBenchExtractorTests(unittest.TestCase):
    def test_extract_resolution_measurement_subtracts_stock_baseline(self):
        stock_report = {
            "output_timing": {
                "enabled": True,
                "monitors": [
                    {
                        "id": 1,
                        "wall": {"samples": 90, "p50_ms": 1.5},
                        "thread_cpu": {"samples": 90, "p50_ms": 0.5},
                        "terminal_finish_wall": {"samples": 90, "p50_ms": 0.8},
                    }
                ],
            },
            "memory": {"peak_sampled_rss_bytes": 100 * 1024 * 1024},
            "styles": [],
        }
        style_report = {
            "output_timing": {
                "enabled": True,
                "monitors": [
                    {
                        "id": 1,
                        "wall": {"samples": 95, "p50_ms": 4.2},
                        "thread_cpu": {"samples": 95, "p50_ms": 0.9},
                        "terminal_finish_wall": {"samples": 95, "p50_ms": 2.9},
                    }
                ],
            },
            "memory": {"peak_sampled_rss_bytes": 112 * 1024 * 1024},
            "styles": [
                {
                    "domain": "workspace",
                    "style": "planet_hop",
                    "operation": "transition",
                    "drawn_frames": 95,
                    "cpu": {"worker": {"thread_cpu": {"samples": 0}}},
                    "gpu": {"samples": 90, "p50_ms": 2.4},
                    "frame_gpu_query_sum": {"samples": 90, "p50_ms": 2.5},
                    "memory": {
                        "known_cpu_resource_peak_bytes": 4 * 1024 * 1024,
                        "known_gpu_resource_peak_bytes": 48 * 1024 * 1024,
                    },
                }
            ],
        }
        m = extract_resolution_measurement(
            resolution="1080p",
            width=1920,
            height=1080,
            refresh_hz=60.0,
            domain="workspace",
            style="planet_hop",
            stock_report=stock_report,
            style_report=style_report,
        )
        self.assertAlmostEqual(m.stock_cpu_ms, 0.5)
        self.assertAlmostEqual(m.stock_gpu_ms, 1.0)
        self.assertAlmostEqual(m.delta_cpu_ms, 0.4)
        self.assertAlmostEqual(m.delta_gpu_ms, 2.5)
        self.assertAlmostEqual(m.delta_ram_mb, 12.0)
        self.assertAlmostEqual(m.delta_vram_mb, 48.0)


class PerfProfilesWikiAndCliTests(unittest.TestCase):
    def test_wiki_generation_check_and_preview_preserve_existing_options(self):
        doc = _sample_doc()
        summaries = validate_measurements(doc)
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            meas_path = tmp_path / "measurements.json"
            save_measurements(doc, meas_path)

            wiki_dir = tmp_path / "wiki"
            wiki_dir.mkdir()
            for summary in summaries.values():
                (wiki_dir / summary.wiki_page).write_text(
                    f"# {summary.title}\n\n"
                    f"{PERF_BEGIN}\nplaceholder\n{PERF_END}\n\n"
                    "<!-- BEGIN GENERATED OPTIONS -->\nuntouched options\n<!-- END GENERATED OPTIONS -->\n",
                    encoding="utf-8",
                )

            meth_doc = tmp_path / "methodology.md"
            stale = write_wiki_outputs(doc, summaries, wiki_dir=wiki_dir, methodology_doc=meth_doc, check=False)
            self.assertGreater(len(stale), 0)

            # Second pass in check mode must report zero stale files.
            self.assertEqual(
                write_wiki_outputs(doc, summaries, wiki_dir=wiki_dir, methodology_doc=meth_doc, check=True),
                [],
            )

            # Verify Wiki markup contains preview + <picture> dark/light SVGs + methodology link
            # and left BEGIN GENERATED OPTIONS untouched.
            planet_page = (wiki_dir / "Planet-Hop.md").read_text(encoding="utf-8")
            self.assertIn("prefers-color-scheme: dark", planet_page)
            self.assertIn("docs/media/perf/planet-hop-dark.svg", planet_page)
            self.assertIn("docs/media/perf/planet-hop-light.svg", planet_page)
            self.assertIn("docs/media/previews/planet-hop.webp", planet_page)
            self.assertIn("Performance-Methodology", planet_page)
            self.assertIn(ANIMATION_DISCLAIMER, planet_page)
            self.assertIn("untouched options", planet_page)

            # WIP pages without a preview webp omit the missing preview image rather than emitting a broken <img>.
            burn_page = (wiki_dir / "Burn.md").read_text(encoding="utf-8")
            self.assertIn("docs/media/perf/burn-dark.svg", burn_page)
            self.assertNotIn("burn.webp", burn_page)

            readme_block = render_readme_idle_block(doc)
            self.assertIn("hyprimate-idle-dark.svg", readme_block)
            self.assertIn("hyprimate-idle-light.svg", readme_block)
            self.assertIn(IDLE_DISCLAIMER, readme_block)

            # Methodology doc clearly explains frame-budget consumption vs. hardware utilization.
            meth_text = meth_doc.read_text(encoding="utf-8")
            self.assertIn("Frame-Budget Consumption vs. Hardware Utilization", meth_text)
            self.assertIn("Planet Hop", meth_text)

            # CLI check and preview work end-to-end.
            preview_html = tmp_path / "preview/index.html"
            subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "tools/perf_profiles.py"),
                    "check",
                    "--measurements",
                    str(meas_path),
                    "--wiki",
                    str(wiki_dir),
                    "--methodology-doc",
                    str(meth_doc),
                ],
                check=True,
            )
            subprocess.run(
                [
                    sys.executable,
                    str(ROOT / "tools/perf_profiles.py"),
                    "preview",
                    "--measurements",
                    str(meas_path),
                    "--out",
                    str(preview_html),
                ],
                check=True,
            )
            self.assertTrue(preview_html.is_file())
            self.assertIn("Planet Hop", preview_html.read_text(encoding="utf-8"))

    def test_table_layout_option_renders_two_column_table(self):
        doc = _sample_doc()
        summary = validate_measurements(doc)["planet_hop"]
        block = render_wiki_performance_block(summary, layout="table")
        self.assertIn("<table>", block)
        self.assertIn("<picture>", block)

    def test_committed_measurements_and_methodology_are_in_sync(self):
        subprocess.run(
            [
                sys.executable,
                str(ROOT / "tools/perf_profiles.py"),
                "check",
                "--methodology-doc",
                str(ROOT / "docs/performance-methodology.md"),
            ],
            check=True,
        )


if __name__ == "__main__":
    unittest.main()
