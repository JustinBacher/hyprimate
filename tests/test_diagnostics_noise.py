import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tools" / "dev"))

from lib import diagnostics  # noqa: E402


class TestCppcheckNoise(unittest.TestCase):
    def test_check_level_notices_are_filtered_but_real_findings_kept(self):
        text = (
            "src/x.cpp:0:0: information: Limiting analysis of branches. "
            "Use --check-level=exhaustive to analyze all branches. "
            "[normalCheckLevelMaxBranches]\n"
            "src/x.cpp:0:0: information: Normal check level. [checkLevelNormal]\n"
            "src/x.cpp:1:1: style: The function 'f' is never used. [unusedFunction]\n"
        )
        findings = diagnostics.parse_cppcheck(text)
        self.assertEqual([(f.file, f.check) for f in findings], [("src/x.cpp", "unusedFunction")])

    def test_tidy_findings_outside_src_and_tests_are_kept(self):
        # Findings by inclusion in owned sdk/effects/generated code are valid
        # diagnostics and must not be filtered by path.
        text = (
            f"{diagnostics.ROOT}/sdk/include/x.h:1:1: warning: bad "
            "[readability-identifier-naming]\n"
        )
        self.assertEqual([f.file for f in diagnostics.parse_tidy(text)], ["sdk/include/x.h"])


if __name__ == "__main__":
    unittest.main()
