#!/usr/bin/env python3
"""Standalone CLI for benchmarking, generating, checking, and previewing Wiki performance profiles."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys

ROOT = Path(__file__).resolve().parents[1]
if str(Path(__file__).resolve().parent) not in sys.path:
    sys.path.insert(0, str(Path(__file__).resolve().parent))

from perf_profiles.bench import DEFAULT_GPU_PCI, DEFAULT_PRIVATE_LIB, run_benchmarks
from perf_profiles.schema import (
    DEFAULT_MEASUREMENTS_PATH,
    DEFAULT_METADATA_PATH,
    DEFAULT_REFRESH_HZ,
    DEFAULT_SCHEMA_PATH,
    MeasurementsDocument,
    load_measurements,
    save_measurements,
    validate_measurements,
)
from perf_profiles.wiki import (
    DEFAULT_ASSETS_URL_PREFIX,
    DEFAULT_PREVIEW_BASE_URL,
    render_preview_html,
    render_readme_idle_block,
    write_wiki_outputs,
)


def cmd_bench(args: argparse.Namespace) -> int:
    doc = run_benchmarks(
        plugin=args.plugin,
        bundle_root=args.bundle_root,
        private_lib=args.private_lib,
        gpu_pci=args.gpu_pci,
        schema_path=args.schema,
        only_styles=args.only,
        include_idle=not args.no_idle,
        idle_only=args.idle_only,
        window_cycles=args.window_cycles,
        workspace_turns=args.workspace_turns,
        refresh_hz=args.refresh_hz,
    )
    if args.merge and args.output.is_file():
        existing = load_measurements(args.output)
        merged_styles = dict(existing.styles)
        merged_styles.update(doc.styles)
        doc = MeasurementsDocument(
            schema_version=doc.schema_version,
            recorded_at=doc.recorded_at,
            git_commit=doc.git_commit,
            environment=doc.environment or existing.environment,
            methodology={**existing.methodology, **doc.methodology},
            styles=merged_styles,
            idle=doc.idle if doc.idle is not None else existing.idle,
        )
    save_measurements(doc, args.output)
    idle_note = " + idle base engine" if doc.idle is not None else ""
    print(f"Wrote benchmark measurements for {len(doc.styles)} style(s){idle_note} to {args.output}")
    return 0


def cmd_generate(args: argparse.Namespace) -> int:
    doc = load_measurements(args.measurements)
    summaries = validate_measurements(doc, args.schema, args.metadata)
    if args.wiki is None and args.assets_dir is None and args.methodology_doc is None:
        raise ValueError("specify at least one of --wiki, --assets-dir, or --methodology-doc")
    stale = write_wiki_outputs(
        doc,
        summaries,
        wiki_dir=args.wiki,
        assets_dir=args.assets_dir,
        methodology_doc=args.methodology_doc,
        assets_prefix=args.assets_prefix,
        preview_base_url=args.preview_base_url,
        layout=args.layout,
        check=args.check,
    )
    if args.check:
        for path in stale:
            print(f"{path} is stale; run tools/perf_profiles.py generate", file=sys.stderr)
        return 1 if stale else 0
    print(f"Updated {len(stale)} file(s) across {len(summaries)} animation profiles.")
    return 0


def cmd_check(args: argparse.Namespace) -> int:
    doc = load_measurements(args.measurements)
    summaries = validate_measurements(doc, args.schema, args.metadata)
    if args.wiki is not None or args.assets_dir is not None or args.methodology_doc is not None:
        stale = write_wiki_outputs(
            doc,
            summaries,
            wiki_dir=args.wiki,
            assets_dir=args.assets_dir,
            methodology_doc=args.methodology_doc,
            assets_prefix=args.assets_prefix,
            preview_base_url=args.preview_base_url,
            layout=args.layout,
            check=True,
        )
        if stale:
            for path in stale:
                print(f"{path} is stale; run tools/perf_profiles.py generate", file=sys.stderr)
            return 1
    print(f"Verified {len(summaries)} animation performance profiles.")
    return 0


def cmd_preview(args: argparse.Namespace) -> int:
    doc = load_measurements(args.measurements)
    summaries = validate_measurements(doc, args.schema, args.metadata)
    assets_dir = args.assets_dir or (args.out.parent / "assets/perf")
    write_wiki_outputs(doc, summaries, assets_dir=assets_dir, check=False)
    html = render_preview_html(summaries, assets_dir, ROOT, args.out, doc=doc)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(html, encoding="utf-8")
    print(f"Wrote interactive preview to {args.out} (SVGs in {assets_dir})")
    return 0


def cmd_readme_snippet(args: argparse.Namespace) -> int:
    doc = load_measurements(args.measurements)
    print(
        render_readme_idle_block(
            doc,
            assets_prefix=args.assets_prefix,
            methodology_link=args.methodology_link,
        )
    )
    return 0


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="tools/perf_profiles.py",
        description=__doc__,
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_bench = sub.add_parser("bench", help="run standardized benchmarks against stock Hyprland")
    p_bench.add_argument("--output", type=Path, default=DEFAULT_MEASUREMENTS_PATH, help="output measurements JSON path")
    p_bench.add_argument("--schema", type=Path, default=DEFAULT_SCHEMA_PATH)
    p_bench.add_argument("--plugin", type=Path, help="path to built hyprimate.so")
    p_bench.add_argument("--bundle-root", type=Path, help="path to installed shader bundles directory")
    p_bench.add_argument("--private-lib", type=Path, default=DEFAULT_PRIVATE_LIB)
    p_bench.add_argument("--gpu-pci", default=DEFAULT_GPU_PCI)
    p_bench.add_argument("--only", nargs="+", help="restrict benchmark run to specific style names")
    p_bench.add_argument("--idle-only", action="store_true", help="benchmark only the idle base engine")
    p_bench.add_argument("--no-idle", action="store_true", help="skip the idle base-engine benchmark")
    p_bench.add_argument("--merge", action="store_true", help="merge new measurements into an existing --output JSON")
    p_bench.add_argument("--window-cycles", type=int, default=2)
    p_bench.add_argument("--workspace-turns", type=int, default=4)
    p_bench.add_argument("--refresh-hz", type=int, default=DEFAULT_REFRESH_HZ)
    p_bench.set_defaults(func=cmd_bench)

    for name, help_text, handler in (
        ("generate", "generate animated SVG profiles, Wiki blocks, and methodology docs", cmd_generate),
        ("check", "validate measurements and verify generated SVGs/Wiki pages are up to date", cmd_check),
    ):
        p = sub.add_parser(name, help=help_text)
        p.add_argument("--measurements", type=Path, default=DEFAULT_MEASUREMENTS_PATH)
        p.add_argument("--schema", type=Path, default=DEFAULT_SCHEMA_PATH)
        p.add_argument("--metadata", type=Path, default=DEFAULT_METADATA_PATH)
        p.add_argument("--wiki", type=Path, help="local GitHub Wiki checkout directory")
        p.add_argument("--assets-dir", type=Path, help="directory to write generated dark/light SVG files")
        p.add_argument("--methodology-doc", type=Path, help="path to write centralized methodology Markdown")
        p.add_argument("--assets-prefix", default=DEFAULT_ASSETS_URL_PREFIX, help="SVG URL or relative path prefix in Wiki pages")
        p.add_argument("--preview-base-url", default=DEFAULT_PREVIEW_BASE_URL)
        p.add_argument("--layout", choices=("inline", "table"), default="inline")
        if name == "generate":
            p.add_argument("--check", action="store_true", help="check freshness without modifying files")
        p.set_defaults(func=handler)

    p_prev = sub.add_parser("preview", help="generate a local HTML visual QA preview page")
    p_prev.add_argument("--measurements", type=Path, default=DEFAULT_MEASUREMENTS_PATH)
    p_prev.add_argument("--schema", type=Path, default=DEFAULT_SCHEMA_PATH)
    p_prev.add_argument("--metadata", type=Path, default=DEFAULT_METADATA_PATH)
    p_prev.add_argument("--assets-dir", type=Path, help="directory for generated SVGs")
    p_prev.add_argument("--out", type=Path, default=ROOT / "build/perf-profiles-preview/index.html")
    p_prev.set_defaults(func=cmd_preview)

    p_readme = sub.add_parser("readme-snippet", help="print a README-ready <picture> block for the idle base-engine SVG")
    p_readme.add_argument("--measurements", type=Path, default=DEFAULT_MEASUREMENTS_PATH)
    p_readme.add_argument("--assets-prefix", default="docs/media/perf")
    p_readme.add_argument(
        "--methodology-link",
        default="https://github.com/JustinBacher/hyprimate/wiki/Performance-Methodology",
    )
    p_readme.set_defaults(func=cmd_readme_snippet)

    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, KeyError, RuntimeError) as error:
        print(f"perf_profiles failed: {error}", file=sys.stderr)
        sys.exit(1)
