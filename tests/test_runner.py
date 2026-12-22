"""Exercise the runner without starting any native programs."""
import unittest
from run_tests import classify_result


class ResultTests(unittest.TestCase):
    def test_requires_matching_complete_success(self):
        good = "test_ui: 160 checks, 0 failed\n"
        self.assertEqual(classify_result("ui", 0, "INFO\n" + good), ("PASS", 160, 0, ""))
        for rc, result in [(1, good), (0, ""), (0, good + good),
                           (0, good.replace("ui", "diag")), (0, good.replace("160", "0")),
                           (0, good.replace(", 0", ", 3"))]:
            with self.subTest(rc=rc, result=result):
                self.assertEqual(classify_result("ui", rc, result)[0], "FAILED")


if __name__ == "__main__":
    unittest.main()
