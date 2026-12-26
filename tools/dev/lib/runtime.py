"""sanitize, memcheck and coverage: isolated instrumented runs of the standalone test executables.

These cover the Hyprland-independent core (animation models, tracker, material/EGL tests). The plugin itself is never
instrumented or loaded into a compositor here: a sanitizer runtime must be the first library in a process, which the
host Hyprland binary is not, and an unstable plugin must not run in the user's session.
"""

from __future__ import annotations

import json
import re
import shlex
import shutil
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

from .common import (BUILD_ROOT, REPORT_ROOT, Report, ToolError, build, configure, run, tail,
                     test_targets, tool_path)

SANITIZER_MARKERS = ("ERROR: AddressSanitizer", "ERROR: LeakSanitizer", "runtime error:", "ERROR: UndefinedBehaviorSanitizer")

# Executable-defined operator new/delete must not be paired with libc malloc
# hooks; nouserintercepts keeps libc/libstdc++ interception intact.
ALLOCATOR_INJECTION_TESTS = frozenset({"cloth-solver-tests", "cloth-lease-failure-tests", "cloth-style-tests",
                                        "paper-render-mesh-failure-tests", "paper-workers-tests"})

# These tests exec the same binary for ES3 reference pixels; leaving exec untraced
# creates an unfinished fork-child XML document.
GLES_REFERENCE_EXEC_TESTS = frozenset({"gles2-feature-lowering-tests", "gles2-uint-lowering-tests",
                                        "gles2-mrt-split-tests", "gles2-volume-lowering-tests"})


def _testfile_commands(directory: Path) -> dict[str, list[str]]:
    """Commands from the generated CTestTestfile.cmake tree, keyed by test name.

    CMake >= 4 omits "command" from --show-only=json-v1 for single-executable
    tests, but the generated testfiles always carry the expanded command line.
    """
    commands = {}
    for testfile in sorted(directory.rglob("CTestTestfile.cmake")):
        for line in testfile.read_text().splitlines():
            line = line.strip()
            if not line.startswith("add_test(") or not line.endswith(")"):
                continue
            try:
                parts = shlex.split(line[len("add_test("):-1])
            except ValueError:
                continue
            if len(parts) >= 2:
                commands[parts[0]] = parts[1:]
    return commands


def native_tests(directory: Path, targets: list[str]) -> list[dict]:
    # Filter in CTest so it includes fixture setup (e.g. the ES 3.1 reference)
    # even when that command's test name differs from its executable target.
    pattern = "^(" + "|".join(map(re.escape, targets)) + ")$"
    result = run(["ctest", "--test-dir", directory, "--show-only=json-v1", "-R", pattern], quiet=True)
    data = json.loads(result.stdout)
    fallback = _testfile_commands(directory)
    tests = []
    for test in data["tests"]:
        env = {}
        cwd = None
        for prop in test.get("properties", []):
            if prop["name"] == "ENVIRONMENT":
                for item in prop["value"]:
                    key, _, value = item.partition("=")
                    env[key] = value
            elif prop["name"] == "WORKING_DIRECTORY":
                cwd = Path(prop["value"])
        command = test.get("command") or fallback.get(test["name"])
        if not command:
            raise ToolError(f"ctest gave no command for test {test['name']!r}")
        tests.append({"name": test["name"], "command": command, "env": env, "cwd": cwd})
    return tests


def prepare(profile: str, label: str | None = None) -> tuple[Path, list[str]]:
    directory = configure(profile, label=label)
    targets = test_targets(directory)
    built = build(directory, targets)
    if built.returncode:
        raise ToolError(f"{profile} build failed:\n" + tail(built.stdout, 40))
    return directory, targets


# --------------------------------------------------------------------------------------- sanitize
# Do not set fast_unwind_on_malloc=0 here -- the slow unwinder makes
# shader-wasm-runtime-tests effectively hang (>240s vs ~5s locally) because
# wasmtime/JIT frames lack frame pointers, so ASan unwinds painfully on
# every allocation; the fast unwinder sacrifices some stack quality on
# leak reports for a test suite that finishes.
SANITIZER_ENV = {
    "ASAN_OPTIONS": "detect_leaks=1:halt_on_error=1:abort_on_error=0:symbolize=1:strict_string_checks=1:"
                    "detect_stack_use_after_return=1:check_initialization_order=1:print_summary=1",
    "LSAN_OPTIONS": f"suppressions={Path(__file__).resolve().parents[1] / 'lsan.supp'}:print_suppressions=0",
    "UBSAN_OPTIONS": "print_stacktrace=1:halt_on_error=1:abort_on_error=0:symbolize=1",
}


def run_sanitizer(args) -> Report:
    report = Report("sanitize")
    try:
        directory, targets = prepare("sanitize")
    except ToolError as error:
        report.add("sanitize", "tool_failed", summary=str(error))
        return report
    symbolizer = tool_path("llvm-symbolizer")
    env = dict(SANITIZER_ENV)
    if symbolizer:
        env["ASAN_SYMBOLIZER_PATH"] = env["UBSAN_SYMBOLIZER_PATH"] = symbolizer
    exclude = re.compile(args.exclude) if args.exclude else None
    failures, notes, ran = [], [], 0
    for test in native_tests(directory, targets):
        if exclude and exclude.search(test["name"]):
            notes.append(f"{test['name']}: excluded")
            continue
        ran += 1
        log = BUILD_ROOT / "logs" / f"sanitize-{test['name']}.log"
        result = run(test["command"], cwd=test["cwd"], env={**env, **test["env"]}, log=log, quiet=True, timeout=args.timeout)
        flagged = [m for m in SANITIZER_MARKERS if m in result.stdout]
        if flagged:
            failures.append({"test": test["name"], "kind": "sanitizer-report", "markers": flagged,
                             "excerpt": first_report(result.stdout), "log": str(log.relative_to(BUILD_ROOT.parent.parent))})
        elif result.returncode:
            failures.append({"test": test["name"], "kind": "test-failure", "exit": result.returncode,
                             "excerpt": tail(result.stdout, 15), "log": str(log.relative_to(BUILD_ROOT.parent.parent))})
        print(f"  {test['name']}: {'FAIL' if flagged or result.returncode else 'ok'}", file=sys.stderr)
    scope = "standalone core test executables only; not the plugin, not a live compositor"
    report.add("sanitize", "fail" if failures else "pass", tests_run=ran, failures=failures, notes=notes, scope=scope,
               summary=f"{ran} test executables, {len(failures)} failing ({scope})")
    return report


def first_report(text: str) -> str:
    lines = text.splitlines()
    for index, line in enumerate(lines):
        if any(m in line for m in SANITIZER_MARKERS):
            return "\n".join(lines[index:index + 20])
    return tail(text, 15)


def cmd_sanitize(args) -> int:
    return run_sanitizer(args).write()


# --------------------------------------------------------------------------------------- memcheck
def _memcheck_report_state(xml: Path) -> tuple[str | None, int | None]:
    try:
        root = ET.parse(xml).getroot()
    except (ET.ParseError, OSError):
        return None, None
    if root.tag != "valgrindoutput":
        return None, None
    state = root.findtext("status[last()]/state")
    errors = len(root.findall("error"))
    return (state.strip() if state else state), errors


def cmd_memcheck(args) -> int:
    report = Report("memcheck")
    if tool_path("valgrind") is None:
        report.add("valgrind", "unavailable", summary="valgrind not installed")
        return report.write(require_tools=True)
    try:
        directory, targets = prepare("default")
    except ToolError as error:
        report.add("valgrind", "tool_failed", summary=str(error))
        return report.write()
    exclude = re.compile(args.exclude) if args.exclude else None
    failures, excluded, ran = [], [], 0
    out_dir = REPORT_ROOT / "memcheck"
    out_dir.mkdir(parents=True, exist_ok=True)
    for test in native_tests(directory, targets):
        if args.only and not re.search(args.only, test["name"]):
            continue
        if exclude and exclude.search(test["name"]):
            excluded.append(test["name"])
            continue
        ran += 1
        # Forked tests need different report files or their closing XML tags collide.
        test_dir = out_dir / test["name"]
        test_dir.mkdir(exist_ok=True)
        for stale_xml in test_dir.glob("*.xml"):
            stale_xml.unlink()
        xml_pattern = test_dir / "%p.xml"
        cmd = ["valgrind", "--tool=memcheck", "--error-exitcode=99", "--leak-check=full",
               "--show-leak-kinds=definite,possible", "--track-origins=yes", "--num-callers=30",
               *(["--soname-synonyms=somalloc=nouserintercepts"] if test["name"] in ALLOCATOR_INJECTION_TESTS else []),
               *(["--trace-children=yes"] if test["name"] in GLES_REFERENCE_EXEC_TESTS else []),
               "--xml=yes", f"--xml-file={xml_pattern}", *test["command"]]
        log = BUILD_ROOT / "logs" / f"memcheck-{test['name']}.log"
        try:
            result = run(cmd, cwd=test["cwd"], env=test["env"], log=log, quiet=True, timeout=args.timeout)
        except ToolError as error:
            print(f"  {test['name']}: tool failed: {error}", file=sys.stderr)
            failures.append({"test": test["name"], "kind": "tool-failed", "excerpt": str(error),
                             "xml_dir": str(test_dir.relative_to(BUILD_ROOT.parent.parent))})
            continue
        xml_paths = sorted(test_dir.glob("*.xml"))
        reports = [(xml_path, _memcheck_report_state(xml_path)) for xml_path in xml_paths]
        incomplete = [xml_path.name
                      for xml_path, (status, errors) in reports
                      if status != "FINISHED" or errors is None]
        failed = False
        if not xml_paths or incomplete:
            failures.append({"test": test["name"], "kind": "incomplete-report", "incomplete": incomplete,
                             "xml_dir": str(test_dir.relative_to(BUILD_ROOT.parent.parent)),
                             "exit": result.returncode, "excerpt": tail(result.stdout, 15)})
            failed = True
        else:
            errors = sum(report_errors or 0 for _, (_, report_errors) in reports)
            if errors > 0 or result.returncode == 99:
                failures.append({"test": test["name"], "kind": "valgrind-error", "valgrind_errors": errors,
                                 "xml_dir": str(test_dir.relative_to(BUILD_ROOT.parent.parent))})
                failed = True
            elif result.returncode != 0:
                failures.append({"test": test["name"], "kind": "test-failure", "exit": result.returncode,
                                 "excerpt": tail(result.stdout, 15)})
                failed = True
        print(f"  {test['name']}: {'FAIL' if failed else 'ok'}", file=sys.stderr)
    if ran == 0:
        report.add("valgrind-memcheck", "tool_failed", summary="No native tests matched the Memcheck selection", excluded=excluded)
        return report.write()
    if any(f["kind"] in ("valgrind-error", "test-failure") for f in failures):
        status = "fail"
    elif failures:
        status = "tool_failed"
    else:
        status = "pass"
    report.add("valgrind-memcheck", status, tests_run=ran, failures=failures, excluded=excluded,
               scope="standalone core test executables on the RelWithDebInfo default build",
               summary=f"{ran} test executables under memcheck, {len(failures)} with errors")
    return report.write()


# --------------------------------------------------------------------------------------- coverage
COVERAGE_IGNORE = r"(/_deps/|/usr/|/generated/|/tests/|/build/|/src/window/[a-z]+/tests/|Tests?\.cpp$)"


def cmd_coverage(args) -> int:
    report = Report("coverage")
    if tool_path("llvm-cov") is None or tool_path("llvm-profdata") is None:
        report.add("llvm-cov", "unavailable", summary="llvm-cov/llvm-profdata not installed (pacman -S llvm)")
        return report.write(require_tools=True)
    try:
        directory, targets = prepare("coverage")
    except ToolError as error:
        report.add("coverage", "tool_failed", summary=str(error))
        return report.write()
    out = REPORT_ROOT / "coverage"
    shutil.rmtree(out, ignore_errors=True)
    raw = out / "raw"
    raw.mkdir(parents=True)
    env = {"LLVM_PROFILE_FILE": str(raw / "%p-%m.profraw")}
    failures = []
    for test in native_tests(directory, targets):
        result = run(test["command"], cwd=test["cwd"], env={**env, **test["env"]}, quiet=True, timeout=args.timeout,
                     log=BUILD_ROOT / "logs" / f"coverage-{test['name']}.log")
        if result.returncode:
            failures.append(test["name"])
    if failures:
        report.add("tests", "fail", failures=failures, summary=f"{len(failures)} test executables failed under coverage")
    raws = sorted(raw.glob("*.profraw"))
    if not raws:
        report.add("llvm-cov", "tool_failed", summary="no profile data produced")
        return report.write()
    profdata = out / "coverage.profdata"
    merged = run(["llvm-profdata", "merge", "-sparse", *raws, "-o", profdata], quiet=True)
    if merged.returncode:
        report.add("llvm-profdata", "tool_failed", output=tail(merged.stdout), summary="merge failed")
        return report.write()
    binaries = [directory / "hyprimate" / t for t in targets if (directory / "hyprimate" / t).exists()]
    objects = [arg for b in binaries[1:] for arg in ("-object", str(b))]
    common = [f"-instr-profile={profdata}", f"-ignore-filename-regex={COVERAGE_IGNORE}"]
    sources = [str(Path(__file__).resolve().parents[3] / "src")]
    run(["llvm-cov", "report", str(binaries[0]), *objects, *common, "-show-branch-summary", *sources],
               log=out / "summary.txt", quiet=True)
    export = run(["llvm-cov", "export", str(binaries[0]), *objects, *common, "-summary-only", *sources],
                 quiet=True, split_stderr=True)
    lcov = run(["llvm-cov", "export", str(binaries[0]), *objects, *common, "-format=lcov", *sources],
               quiet=True, split_stderr=True)
    (out / "coverage.lcov").write_text(lcov.stdout)
    run(["llvm-cov", "show", str(binaries[0]), *objects, *common, "-format=html", "-show-branches=count",
         "-show-line-counts-or-regions", f"-output-dir={out / 'html'}", *sources], quiet=True)
    totals = {}
    try:
        totals = json.loads(export.stdout)["data"][0]["totals"]
        (out / "summary.json").write_text(json.dumps(totals, indent=1))
    except (ValueError, KeyError, IndexError):
        report.add("llvm-cov", "tool_failed", summary="could not parse llvm-cov export", output=tail(export.stdout))
        return report.write()
    short = {k: f"{totals[k]['percent']:.1f}% ({totals[k]['covered']}/{totals[k]['count']})"
             for k in ("lines", "regions", "branches", "functions") if k in totals}
    baseline_path = Path(__file__).resolve().parents[1] / "baselines" / "coverage.json"
    if args.update_baseline:
        baseline_path.write_text(json.dumps({k: {"percent": totals[k]["percent"], "covered": totals[k]["covered"],
                                                 "count": totals[k]["count"]} for k in short}, indent=1) + "\n")
    delta = {}
    if baseline_path.exists():
        base = json.loads(baseline_path.read_text())
        delta = {k: round(totals[k]["percent"] - base[k]["percent"], 2) for k in short if k in base}
    report.add("llvm-cov", "pass", totals=short, delta_vs_baseline_percent_points=delta,
               text_report=str((out / "summary.txt").relative_to(BUILD_ROOT.parent.parent)),
               html=str((out / "html" / "index.html").relative_to(BUILD_ROOT.parent.parent)),
               lcov=str((out / "coverage.lcov").relative_to(BUILD_ROOT.parent.parent)),
               scope="src/ only, covered by the standalone test executables; plugin glue (main, renderers, "
                     "live styles) is not linked into any test and does not appear",
               summary=", ".join(f"{k} {v}" for k, v in short.items()))
    return report.write()
