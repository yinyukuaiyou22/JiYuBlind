"""Exercise the runner without starting any native programs."""
import sys
import unittest

# Importing run_tests must not leave tests/__pycache__ in the repository when
# this file is launched directly from a normal terminal.
sys.dont_write_bytecode = True

from run_tests import classify_result  # noqa: E402


class ResultTests(unittest.TestCase):
    def test_requires_matching_complete_success(self):
        good = "test_ui: 160 checks, 0 failed\n"
        self.assertEqual(classify_result("ui", 0, "INFO\n" + good), ("PASS", 160, 0, ""))
        for rc, result in [(1, good), (0, ""), (0, good + good),
                           (0, good.replace("ui", "diag")), (0, good.replace("160", "0")),
                           (0, good.replace(", 0", ", 3"))]:
            with self.subTest(rc=rc, result=result):
                self.assertEqual(classify_result("ui", rc, result)[0], "FAILED")

    def test_crlf_summary_and_crash_exit_code(self):
        # Native binaries print CRLF on Windows; a crash code must never pass.
        good_crlf = "test_ui: 160 checks, 0 failed\r\n"
        self.assertEqual(classify_result("ui", 0, good_crlf)[0], "PASS")
        self.assertEqual(classify_result("ui", -1073741510, good_crlf)[0], "FAILED")
        self.assertEqual(classify_result("ui", 3221225477, good_crlf)[0], "FAILED")


if __name__ == "__main__":
    unittest.main()
