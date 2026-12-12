"""The next-prompt budgets in C++ and Python must agree at the source level.

The desktop's watchdog and the helper that runs the plan each hold their own
copy of the CLI kinds, the effort set and the timeout and pool budgets. Nothing
else compares them, so a change to one side silently desynchronises the
desktop's deadline from the helper's.
"""

import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "apps" / "desktop" / "src"))

import next_prompt  # noqa: E402

CPP_FILE = "apps/desktop/src/next_prompt.cpp"
CPP_NUMBER = re.compile(r"constexpr\s+(?:int|qsizetype)\s+(k\w+)\s*=\s*(\d+)\s*;")
CPP_LIST = re.compile(r"static const QStringList\s+(\w+)\{([^}]*)\}")
CPP_STRINGS = re.compile(r'"((?:\\.|[^"\\])*)"')

# A C++ constant and the Python name it mirrors.
NUMBERS = {
    "kEndpointSeconds": "PROVIDER_TIMEOUT_DEFAULT",
    "kEndpointSecondsMax": "PROVIDER_TIMEOUT_SECONDS",
    "kCliSeconds": "CLI_TIMEOUT_DEFAULT",
    "kCliSecondsMax": "CLI_TIMEOUT_SECONDS",
    "kDeadlineSeconds": "PROVIDER_CONNECT_TIMEOUT_DEFAULT",
    "kPredictCapSeconds": "PROVIDER_BUDGET_SECONDS",
    "kPoolAttempts": "POOL_ATTEMPTS",
}
# A C++ string list and the Python tuple it mirrors.
LISTS = {"kinds": "CLI_KINDS", "efforts": "EFFORTS"}


class NextPromptParityTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = (ROOT / CPP_FILE).read_text(encoding="utf-8")
        cls.numbers = {
            name: int(value) for name, value in CPP_NUMBER.findall(cls.source)
        }
        cls.lists = {
            name: tuple(CPP_STRINGS.findall(body))
            for name, body in CPP_LIST.findall(cls.source)
        }

    def test_the_source_still_holds_the_expected_tables(self):
        # A rename on either side must fail here rather than silently pass.
        for cpp, python in NUMBERS.items():
            with self.subTest(constant=cpp):
                self.assertIn(cpp, self.numbers)
                self.assertTrue(hasattr(next_prompt, python), python)
        for cpp, python in LISTS.items():
            with self.subTest(list=cpp):
                self.assertIn(cpp, self.lists)
                self.assertTrue(hasattr(next_prompt, python), python)

    def test_the_shared_budgets_agree(self):
        for cpp, python in NUMBERS.items():
            with self.subTest(constant=cpp):
                self.assertEqual(self.numbers[cpp], getattr(next_prompt, python))

    def test_the_cli_kinds_and_efforts_agree(self):
        for cpp, python in LISTS.items():
            with self.subTest(list=cpp):
                self.assertEqual(self.lists[cpp], tuple(getattr(next_prompt, python)))

    def test_the_first_byte_deadline_matches_the_connect_one(self):
        # One C++ deadline serves both, so the two Python defaults must agree
        # with each other before they can agree with it.
        self.assertEqual(
            next_prompt.PROVIDER_FIRST_BYTE_TIMEOUT_DEFAULT,
            next_prompt.PROVIDER_CONNECT_TIMEOUT_DEFAULT,
        )


if __name__ == "__main__":
    unittest.main()
