import importlib.util
import sys
import unittest
from pathlib import Path
from unittest.mock import patch

_spec = importlib.util.spec_from_file_location(
    "common", Path(__file__).resolve().parents[1] / "tools" / "dev" / "lib" / "common.py"
)
common = importlib.util.module_from_spec(_spec)
sys.modules["common"] = common
_spec.loader.exec_module(common)


def _captured_configure_args(profile):
    captured = {}

    def fake_run(cmd, **kwargs):
        captured["cmd"] = cmd
        class Result:
            returncode = 0
        return Result()

    with patch.object(common, "require", return_value="tool"), patch.object(common, "run", fake_run):
        common.configure(profile)
    return captured["cmd"]


class CoverageCompilerSelectionTest(unittest.TestCase):
    def test_coverage_uses_clang_for_c_as_well_as_cxx(self):
        args = _captured_configure_args("coverage")
        self.assertIn("-DCMAKE_CXX_COMPILER=clang++", args)
        self.assertIn("-DCMAKE_C_COMPILER=clang", args)
        self.assertIn("-DCMAKE_C_FLAGS=-fprofile-instr-generate -fcoverage-mapping", args)
        self.assertIn("-DCMAKE_CXX_FLAGS=-fprofile-instr-generate -fcoverage-mapping", args)

    def test_sanitize_keeps_clang_c_compiler_and_flags(self):
        args = _captured_configure_args("sanitize")
        self.assertIn("-DCMAKE_C_COMPILER=clang", args)
        self.assertIn("-DCMAKE_C_FLAGS=-fsanitize=address,undefined -fno-omit-frame-pointer "
                      "-fno-sanitize-recover=address -fno-sanitize-recover=undefined", args)

    def test_plain_clang_profile_does_not_force_a_c_compiler(self):
        args = _captured_configure_args("clang")
        self.assertIn("-DCMAKE_CXX_COMPILER=clang++", args)
        self.assertFalse(any(str(a).startswith("-DCMAKE_C_COMPILER") for a in args))


if __name__ == "__main__":
    unittest.main()
