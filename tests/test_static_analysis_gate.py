import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "dev"))
from lib import diagnostics, static  # noqa: E402
from lib.common import Report  # noqa: E402


class StaticGateClassificationTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.baselines = self.root / "baselines"
        self.baselines.mkdir()
        self.policy_path = self.root / "policy.json"
        self.policy_path.write_text(json.dumps({"deferred": [], "approved": []}))
        self.log = self.root / "analysis.log"
        self.args = SimpleNamespace(update_baseline=None)

    def classify(self, findings, name="clang-tidy"):
        with patch.object(static, "ROOT", self.root), \
             patch.object(static.diagnostics, "BASELINE_DIR", self.baselines), \
             patch.object(static.diagnostics, "POLICY_FILE", self.policy_path):
            report = Report("test")
            static.classify_into(report, name, findings, self.args, log=self.log, version="test")
            return report

    def finding(self, severity, check="sample", file="src/example.cpp"):
        return diagnostics.Finding(file, 7, 3, severity, check, "diagnostic")

    def test_warning_and_lower_severity_are_advisory_but_error_blocks(self):
        for severity in ("warning", "note", "style"):
            with self.subTest(severity=severity):
                report = self.classify([self.finding(severity)])
                self.assertEqual(report.sections[0].status, "advisory")
                self.assertEqual(report.exit_code(), 0)
        self.assertEqual(self.classify([self.finding("error")]).exit_code(), 1)
        mixed = self.classify([self.finding("warning"), self.finding("error", "other")])
        self.assertEqual(mixed.sections[0].status, "fail")
        self.assertEqual(mixed.exit_code(), 1)

    def test_missing_baseline_keeps_errors_new_and_blocking(self):
        report = self.classify([self.finding("error")])
        self.assertEqual(report.sections[0].status, "fail")
        self.assertFalse(report.sections[0].data["baseline_present"])
        self.assertEqual(report.sections[0].data["new"][0]["severity"], "error")

    def test_baselined_and_exempt_errors_do_not_count_as_new(self):
        existing = self.finding("error", "existing")
        exempt = self.finding("error", "approved-check", "src/approved.cpp")
        (self.baselines / "clang-tidy.json").write_text(json.dumps({"counts": {existing.key: 1}}))
        self.policy_path.write_text(json.dumps({"deferred": [], "approved": [{"check": "approved-check"}]}))
        report = self.classify([existing, exempt])
        section = report.sections[0]
        self.assertEqual(section.status, "advisory")
        self.assertEqual(section.data["existing_errors"][0]["check"], existing.check)
        self.assertEqual(section.data["new"], [])
        self.assertEqual(section.data["new_exempt"][0]["check"], exempt.check)
        self.assertEqual(report.exit_code(), 0)

    def test_format_ratchet_can_still_block_non_error_findings(self):
        finding = self.finding("warning", "format")
        (self.baselines / "format.json").write_text(json.dumps({"counts": {}}))
        with patch.object(static, "ROOT", self.root), \
             patch.object(static.diagnostics, "BASELINE_DIR", self.baselines), \
             patch.object(static.diagnostics, "POLICY_FILE", self.policy_path):
            report = Report("test")
            static.classify_into(report, "format-check", [finding], self.args, blocking_new=True,
                                 log=self.log, version="test", baseline_name="format")
        self.assertEqual(report.sections[0].status, "fail")
        self.assertEqual(report.exit_code(), 1)

    def test_promoted_tidy_diagnostic_remains_error(self):
        text = f"{ROOT / 'src/example.cpp'}:11:2: error: promoted [bugprone-crash,-warnings-as-errors]"
        self.assertEqual(diagnostics.parse_tidy(text)[0].severity, "error")

    def test_report_only_preserves_promoted_diagnostics_and_compiler_failures(self):
        if shutil.which("clang-tidy") is None:
            self.skipTest("clang-tidy is not installed")
        probe_source = "int probe() { int value = 4; return value; }\n"
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            (root / "tools").mkdir()
            (root / "src").mkdir()
            build = root / "build"
            build.mkdir()
            shutil.copy(ROOT / "tools" / "check_clang_tidy.py", root / "tools" / "check_clang_tidy.py")
            (root / ".clang-tidy").write_text(
                "Checks: '-*,misc-const-correctness'\nWarningsAsErrors: 'misc-const-correctness'\n"
            )
            compile_db = [
                {"directory": str(root),
                 "command": f"clang++ -std=c++17 -c {root / 'src' / 'probe.cpp'} -o probe.o",
                 "file": str(root / "src" / "probe.cpp")},
            ]
            (build / "compile_commands.json").write_text(json.dumps(compile_db))
            args = [sys.executable, str(root / "tools" / "check_clang_tidy.py"),
                    "--build-dir", str(build), "--jobs", "1", "--report-only"]

            (root / "src" / "probe.cpp").write_text(probe_source)
            first = subprocess.run(args, text=True, capture_output=True, check=False)
            self.assertEqual(first.returncode, 0)
            self.assertIn("misc-const-correctness", first.stdout)
            self.assertIn("warning treated as error", first.stdout)

            (root / "src" / "probe.cpp").write_text(f"#error compile_probe\n{probe_source}")
            second = subprocess.run(args, text=True, capture_output=True, check=False)
            self.assertNotEqual(second.returncode, 0)
            self.assertIn("compile_probe", second.stdout)
            self.assertIn("clang-diagnostic-error", second.stdout)
            self.assertIn("misc-const-correctness", second.stdout)


class AnalyzerFailureTest(unittest.TestCase):
    def _runner(self, runner, *, output, code, baseline=None, policy=None):
        args = SimpleNamespace(update_baseline=None)
        with tempfile.TemporaryDirectory() as temp:
            root = Path(temp)
            baseline_dir = root / "baselines"
            baseline_dir.mkdir()
            if baseline is not None:
                name = "clang-tidy" if runner is static.run_tidy else "cppcheck"
                (baseline_dir / f"{name}.json").write_text(json.dumps({"counts": baseline}))
            policy_path = root / "policy.json"
            policy_path.write_text(json.dumps(policy or {"deferred": [], "approved": []}))
            cp = subprocess.CompletedProcess(["fake"], code, output)
            with patch.object(static, "ROOT", root), \
                 patch.object(static, "prepare_clang_db", return_value=root / "build"), \
                 patch.object(static, "tool_version", return_value="test"), \
                 patch.object(static, "run", return_value=cp), \
                 patch.object(static, "BUILD_ROOT", root), \
                 patch.object(static.diagnostics, "BASELINE_DIR", baseline_dir), \
                 patch.object(static.diagnostics, "POLICY_FILE", policy_path):
                return runner(args)

    def test_tidy_runner_failure_with_parseable_compiler_error_blocks(self):
        output = f"{ROOT / 'src/example.cpp'}:2:1: error: compiler failed [clang-diagnostic-error]"
        report = self._runner(static.run_tidy, output=output, code=2)
        self.assertTrue(any(section.status == "tool_failed" for section in report.sections))
        self.assertNotEqual(report.exit_code(), 0)
        self.assertTrue(any(section.data.get("new") for section in report.sections))

    def test_cppcheck_runner_failure_with_parseable_compiler_error_blocks(self):
        output = "src/example.cpp:2:1: error: compiler failed [syntaxError]"
        report = self._runner(static.run_cppcheck, output=output, code=2)
        self.assertTrue(any(section.status == "tool_failed" for section in report.sections))
        self.assertNotEqual(report.exit_code(), 0)
        self.assertTrue(any(section.data.get("new") for section in report.sections))

    def test_baselined_or_exempt_compiler_findings_do_not_override_runner_failure(self):
        tidy = diagnostics.Finding("src/example.cpp", 2, 1, "error", "clang-diagnostic-error", "compiler failed")
        output = f"{ROOT / tidy.file}:{tidy.line}:{tidy.column}: error: {tidy.message} [{tidy.check}]"
        report = self._runner(static.run_tidy, output=output, code=2, baseline={tidy.key: 1})
        self.assertNotEqual(report.exit_code(), 0)
        cppcheck_output = "src/approved.cpp:2:1: error: compiler failed [syntaxError]"
        report = self._runner(static.run_cppcheck, output=cppcheck_output, code=2,
                              policy={"deferred": [], "approved": [{"check": "syntaxError"}]})
        self.assertNotEqual(report.exit_code(), 0)

    def test_cppcheck_syntax_error_on_success_is_tool_failure(self):
        report = self._runner(static.run_cppcheck, output="src/a.cpp:1:1: error: syntax error [syntaxError]", code=0)
        self.assertTrue(any(section.status == "tool_failed" for section in report.sections))
        self.assertNotEqual(report.exit_code(), 0)

    def test_report_cli_annotates_only_advisories_and_summarizes_error(self):
        script = ROOT / "tools" / "report_static_analysis.py"
        report = {"schema": 1, "command": "analyze", "exit_code": 1, "sections": [
            {"name": "clang-tidy", "status": "fail", "summary": "1 findings", "new": [
                {"at": "src/a.cpp:1:1", "severity": "error", "message": "bad <tag> & value", "check": "bad-check"}]},
            {"name": "cppcheck", "status": "advisory", "summary": "warning <value> & more", "new": [
                {"at": "src/b,evil.cpp:2:1", "severity": "warning", "message": "warn <x> & y\nsecond", "check": "style,issue"}]}]}
        with tempfile.TemporaryDirectory() as temp:
            report_path, summary_path = Path(temp) / "analyze.json", Path(temp) / "summary.md"
            report_path.write_text(json.dumps(report))
            result = subprocess.run([sys.executable, str(script), str(report_path)], text=True, capture_output=True,
                                    env={**os.environ, "GITHUB_ACTIONS": "true",
                                         "GITHUB_STEP_SUMMARY": str(summary_path)}, check=False)
            summary = summary_path.read_text()
            self.assertEqual(result.returncode, 0)
            self.assertIn("::warning file=src/b%2Cevil.cpp,line=2,col=1,title=style%2Cissue::", result.stdout)
            self.assertIn("warn <x> & y%0Asecond", result.stdout)
            self.assertNotIn("::warning file=src/a.cpp", result.stdout)
            self.assertIn("1 advisory, 1 error/blocking", summary)
            self.assertIn(r"warning \<value\> \& more", summary)
            self.assertIn("1 error/blocking", summary)


if __name__ == "__main__":
    unittest.main()
