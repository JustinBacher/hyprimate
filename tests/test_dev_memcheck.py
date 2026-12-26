import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import MagicMock, patch

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools" / "dev"))
from lib import runtime  # noqa: E402
from lib.runtime import _memcheck_report_state  # noqa: E402


class MemcheckReportStateTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)

    def _write(self, name, text):
        path = self.root / name
        path.write_text(text)
        return path

    def test_missing_xml_is_unknown(self):
        self.assertEqual(_memcheck_report_state(self.root / "absent.xml"), (None, None))

    def test_killed_before_finish_is_not_finished(self):
        xml = self._write("killed.xml", "<valgrindoutput>\n<status>\n  <state>RUNNING</state>\n</status>\n</valgrindoutput>\n")
        self.assertEqual(_memcheck_report_state(xml), ("RUNNING", 0))

    def test_finished_report_counts_errors(self):
        xml = self._write("done.xml", "<valgrindoutput>\n<error><kind>A</kind></error>\n<error><kind>B</kind></error>\n"
                                      "<status><state>FINISHED</state></status>\n</valgrindoutput>\n")
        self.assertEqual(_memcheck_report_state(xml), ("FINISHED", 2))

    def test_truncated_xml_is_unknown(self):
        xml = self._write("truncated.xml", "<valgrindoutput>\n<status><state>FINISHED</state></status>\n")
        self.assertEqual(_memcheck_report_state(xml), (None, None))


class _FakeReport:
    recorded = []

    def __init__(self, name):
        self.name = name

    def add(self, name, status, **fields):
        _FakeReport.recorded.append((name, status, fields))

    def write(self, *args, **kwargs):
        return 0


def _valid(state="FINISHED", errors=0):
    body = "".join("<error><kind>X</kind></error>\n" for _ in range(errors))
    return f"<valgrindoutput>\n{body}<status><state>{state}</state></status>\n</valgrindoutput>\n"


class MemcheckCmdTest(unittest.TestCase):
    """Drives cmd_memcheck at its boundary; the fake valgrind run decides what XML exists afterwards."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.build_root = self.root / "build"
        self.build_root.mkdir()
        self.xml_path = self.root / "memcheck" / "native_test" / "100.xml"
        self.xml_path.parent.mkdir(parents=True, exist_ok=True)
        _FakeReport.recorded = []

    def _run_writes(self, xml_text=None, returncode=0, raises=None, child_xml=None):
        def side_effect(cmd, **kwargs):
            if raises is not None:
                raise raises
            xml_arg = next(a.split("=", 1)[1] for a in cmd if a.startswith("--xml-file="))
            parent_xml = Path(xml_arg.replace("%p", "100"))
            if xml_text is not None:
                parent_xml.write_text(xml_text)
            if child_xml is not None:
                Path(xml_arg.replace("%p", "101")).write_text(child_xml)
            return SimpleNamespace(returncode=returncode, stdout="")

        return MagicMock(side_effect=side_effect)

    def _invoke(self, run, only=None, exclude=None, test_name="native_test"):
        native = [{"name": test_name, "command": [f"./{test_name}"], "cwd": self.root, "env": None}]
        patcher = patch.multiple(
            runtime,
            REPORT_ROOT=self.root,
            BUILD_ROOT=self.build_root,
            prepare=MagicMock(return_value=(self.root, None)),
            native_tests=MagicMock(return_value=native),
            run=run,
            tool_path=MagicMock(return_value="/usr/bin/valgrind"),
            Report=_FakeReport,
        )
        patcher.start()
        self.addCleanup(patcher.stop)
        runtime.cmd_memcheck(SimpleNamespace(only=only, exclude=exclude, timeout=None))
        name, status, fields = _FakeReport.recorded[-1]
        self.assertEqual(name, "valgrind-memcheck")
        return status, fields.get("failures", [])

    def test_success_passes(self):
        status, failures = self._invoke(self._run_writes(_valid(), returncode=0))
        self.assertEqual((status, failures), ("pass", []))

    def test_clean_parent_and_child_reports_pass(self):
        status, failures = self._invoke(self._run_writes(_valid(), child_xml=_valid()))
        self.assertEqual((status, failures), ("pass", []))

    def test_child_errors_block_even_when_parent_passes(self):
        status, failures = self._invoke(self._run_writes(_valid(), child_xml=_valid(errors=1)))
        self.assertEqual(status, "fail")
        self.assertEqual(failures[0]["kind"], "valgrind-error")
        self.assertEqual(failures[0]["valgrind_errors"], 1)

    def test_truncated_child_report_blocks_even_when_parent_passes(self):
        status, failures = self._invoke(self._run_writes(_valid(), child_xml="<valgrindoutput>"))
        self.assertEqual(status, "tool_failed")
        self.assertEqual(failures[0]["kind"], "incomplete-report")
        self.assertEqual(failures[0]["incomplete"], ["101.xml"])

    def test_no_selected_tests_cannot_pass(self):
        run = self._run_writes(_valid(), returncode=0)
        status, failures = self._invoke(run, only="unknown-test")
        self.assertEqual(status, "tool_failed")
        self.assertEqual(failures, [])
        run.assert_not_called()

    def test_exclude_only_selected_test_cannot_pass(self):
        run = self._run_writes(_valid(), returncode=0)
        status, failures = self._invoke(run, exclude="^native_test$")
        self.assertEqual(status, "tool_failed")
        self.assertEqual(failures, [])
        run.assert_not_called()
        self.assertEqual(_FakeReport.recorded[-1][2]["excluded"], ["native_test"])

    def test_no_xml_after_run_is_incomplete_report(self):
        status, failures = self._invoke(self._run_writes(None, returncode=0))
        self.assertEqual(status, "tool_failed")
        self.assertEqual([f["kind"] for f in failures], ["incomplete-report"])

    def test_stale_finished_xml_is_unlinked_before_run(self):
        self.xml_path.write_text(_valid())
        status, failures = self._invoke(self._run_writes(None, returncode=0))
        self.assertEqual(status, "tool_failed")
        self.assertEqual([f["kind"] for f in failures], ["incomplete-report"])
        self.assertFalse(self.xml_path.exists())

    def test_truncated_xml_is_incomplete_report(self):
        status, failures = self._invoke(self._run_writes("<valgrindoutput>\n<status><state>FINISHED</state></status>\n",
                                                         returncode=0))
        self.assertEqual(status, "tool_failed")
        self.assertEqual([f["kind"] for f in failures], ["incomplete-report"])

    def test_nonzero_test_exit_with_clean_xml_is_test_failure(self):
        status, failures = self._invoke(self._run_writes(_valid(), returncode=1))
        self.assertEqual(status, "fail")
        self.assertEqual([f["kind"] for f in failures], ["test-failure"])

    def test_tool_error_is_tool_failed(self):
        status, failures = self._invoke(self._run_writes(raises=runtime.ToolError("boom")))
        self.assertEqual(status, "tool_failed")
        self.assertEqual([f["kind"] for f in failures], ["tool-failed"])

    def test_valgrind_error_count_is_valgrind_failure(self):
        status, failures = self._invoke(self._run_writes(_valid(errors=2), returncode=99))
        self.assertEqual(status, "fail")
        self.assertEqual([f["kind"] for f in failures], ["valgrind-error"])

    def test_reference_exec_runs_keep_child_reports_in_scope(self):
        run = self._run_writes(_valid(), child_xml=_valid(errors=1))
        status, failures = self._invoke(run, test_name="gles2-mrt-split-tests")
        self.assertEqual(status, "fail")
        self.assertEqual(failures[0]["kind"], "valgrind-error")
        self.assertEqual(failures[0]["valgrind_errors"], 1)
        self.assertIn("--trace-children=yes", run.call_args.args[0])


if __name__ == "__main__":
    unittest.main()
