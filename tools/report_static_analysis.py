#!/usr/bin/env python3
"""Publish advisory findings from a static-analysis JSON report to GitHub Actions."""

from __future__ import annotations

import json
import os
import re
import sys
from pathlib import Path

ANNOTATION_LIMIT = 10


def command_escape(value: str) -> str:
    return value.replace("%", "%25").replace("\r", "%0D").replace("\n", "%0A")


def property_escape(value: str) -> str:
    return command_escape(value).replace(":", "%3A").replace(",", "%2C")


def safe_markup(value: object) -> str:
    # Use plain text, not user-controlled Markdown: neutralize syntax and newlines.
    text = str(value).replace("\r", " ").replace("\n", " ")
    return re.sub(r"([\\`*_{}\[\]()#+.!|<>~&])", r"\\\1", text)


def main(argv: list[str] | None = None) -> int:
    args = sys.argv[1:] if argv is None else argv
    if len(args) != 1:
        print("usage: report_static_analysis.py ANALYZE_JSON", file=sys.stderr)
        return 2
    path = Path(args[0])
    summary_file = os.environ.get("GITHUB_STEP_SUMMARY")
    annotations = os.environ.get("GITHUB_ACTIONS") == "true"

    def unavailable(message: str) -> int:
        if annotations:
            print(f"::warning title=Static analysis report unavailable::{command_escape(message)}")
        if summary_file:
            with open(summary_file, "a", encoding="utf-8") as out:
                out.write("## Static analysis\n\nReport unavailable or invalid; analyzer outcome is not inferred to be a pass.\n")
        return 0

    if not path.is_file():
        return unavailable(f"Static analysis report unavailable: {path} (analysis may have failed before writing it).")
    try:
        report = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        return unavailable(f"Could not read static analysis report {path}: {error}")
    if not isinstance(report, dict) or report.get("command") != "analyze" or not isinstance(report.get("sections"), list):
        return unavailable(f"Not an analysis report: {path}")

    sections = report["sections"]
    findings = []
    for section in sections:
        if isinstance(section, dict) and isinstance(section.get("new"), list):
            findings.extend(item for item in section["new"] if isinstance(item, dict))
    errors = [item for item in findings if str(item.get("severity", "")).lower() == "error"]
    advisory = [item for item in findings if str(item.get("severity", "")).lower() != "error"]
    lines = ["## Static analysis", "", f"Report status: **exit {safe_markup(report.get('exit_code', 'unknown'))}**",
             f"New findings: {len(advisory)} advisory, {len(errors)} error/blocking.", "", "### Analyzer status and counts"]
    for section in sections:
        if not isinstance(section, dict):
            continue
        name, status = section.get("name", "analyzer"), section.get("status", "unknown")
        detail = section.get("summary", "")
        count = len(section.get("new", [])) if isinstance(section.get("new"), list) else 0
        lines.append(f"- {safe_markup(name)}: {safe_markup(status)}; {count} new findings" + (f" — {safe_markup(detail)}" if detail else ""))
    lines += ["", f"At most {ANNOTATION_LIMIT} advisory annotations are emitted; {max(0, len(advisory) - ANNOTATION_LIMIT)} additional advisory findings remain in JSON.",
              "Full reports and analyzer logs are retained in the dev-analysis artifact (build/dev/reports/ and build/dev/logs/)."]
    if summary_file:
        with open(summary_file, "a", encoding="utf-8") as out:
            out.write("\n".join(lines) + "\n")

    if annotations:
        for item in advisory[:ANNOTATION_LIMIT]:
            match = re.fullmatch(r"(.+):(\d+):(\d+)", str(item.get("at", "")))
            props = []
            if match:
                file, line, col = match.groups()
                props.extend((f"file={property_escape(file)}", f"line={line}", f"col={col}"))
            check = str(item.get("check", ""))
            if check:
                props.append(f"title={property_escape(check)}")
            message = f"[{item.get('severity', 'advisory')}] {item.get('message', '')}"
            command = "::warning" + (" " + ",".join(props) if props else "")
            print(f"{command}::{command_escape(message)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
