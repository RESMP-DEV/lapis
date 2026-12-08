"""Behavioral regressions for the tracked line-count ratchet."""

import contextlib
import io
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

from scripts import check_loc


def source(lines):
    """A source file body of the requested number of lines."""
    return "".join(f"line {index}\n" for index in range(lines))


def make_repository(test_case, files):
    """A git repository whose files are tracked."""
    root = Path(tempfile.mkdtemp())
    test_case.addCleanup(shutil.rmtree, root, ignore_errors=True)
    subprocess.run(
        ["git", "init", "--quiet", str(root)],
        check=True,
        capture_output=True,
    )
    for name, text in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
    subprocess.run(
        ["git", "-C", str(root), "add", "--all"],
        check=True,
        capture_output=True,
    )
    subprocess.run(
        [
            "git",
            "-C",
            str(root),
            "-c",
            "user.name=lapis test",
            "-c",
            "user.email=lapis@example.invalid",
            "-c",
            "commit.gpgsign=false",
            "commit",
            "--quiet",
            "--message",
            "fixture",
        ],
        check=True,
        capture_output=True,
    )
    return root


def run_check(root, *arguments):
    """Run the check over a fixture repository."""
    return subprocess.run(
        [sys.executable, check_loc.__file__, "--root", str(root), *arguments],
        capture_output=True,
        text=True,
        timeout=60,
    )


class LineBudgetTests(unittest.TestCase):
    def test_files_within_the_threshold_pass(self):
        root = make_repository(
            self, {"src/small.cpp": source(10), "src/app.qml": source(3)}
        )
        result = check_loc.check(root, threshold=100, grandfathered={})
        self.assertTrue(result["passed"], result)
        self.assertEqual(result["violations"], [])
        self.assertEqual(result["counts"]["counted_files"], 2)

    def test_new_file_above_the_threshold_fails(self):
        root = make_repository(self, {"src/big.cpp": source(101)})
        result = check_loc.check(root, threshold=100, grandfathered={})
        self.assertFalse(result["passed"])
        violation = result["violations"][0]
        self.assertEqual(violation["kind"], "over-threshold")
        self.assertEqual(violation["path"], "src/big.cpp")
        self.assertEqual(violation["limit"], 100)
        self.assertIn("src/big.cpp", violation["message"])
        self.assertIn("100", violation["message"])

    def test_grandfathered_file_at_its_baseline_passes(self):
        root = make_repository(self, {"src/big.cpp": source(120)})
        result = check_loc.check(
            root, threshold=100, grandfathered={"src/big.cpp": 120}
        )
        self.assertTrue(result["passed"], result)
        self.assertEqual(result["grandfathered"][0]["baseline"], 120)

    def test_grandfathered_file_that_grows_fails(self):
        root = make_repository(self, {"src/big.cpp": source(120)})
        (root / "src/big.cpp").write_text(source(121), encoding="utf-8")
        result = check_loc.check(
            root, threshold=100, grandfathered={"src/big.cpp": 120}
        )
        self.assertFalse(result["passed"])
        violation = result["violations"][0]
        self.assertEqual(violation["kind"], "grew-past-baseline")
        self.assertEqual(violation["limit"], 120)
        self.assertIn("src/big.cpp", violation["message"])

    def test_grandfathered_file_that_shrinks_must_leave_the_list(self):
        root = make_repository(self, {"src/big.cpp": source(120)})
        (root / "src/big.cpp").write_text(source(80), encoding="utf-8")
        result = check_loc.check(
            root, threshold=100, grandfathered={"src/big.cpp": 120}
        )
        self.assertFalse(result["passed"])
        violation = result["violations"][0]
        self.assertEqual(violation["kind"], "stale-grandfather-entry")
        self.assertIn("remove it from the grandfather list", violation["message"])

    def test_grandfathered_file_that_shrinks_keeps_a_lowered_baseline(self):
        root = make_repository(self, {"src/big.cpp": source(120)})
        (root / "src/big.cpp").write_text(source(110), encoding="utf-8")
        result = check_loc.check(
            root, threshold=100, grandfathered={"src/big.cpp": 120}
        )
        self.assertFalse(result["passed"])
        violation = result["violations"][0]
        self.assertEqual(violation["kind"], "baseline-slack")
        self.assertIn("lower the recorded baseline to 110", violation["message"])

    def test_listed_file_missing_from_the_tree_must_leave_the_list(self):
        root = make_repository(self, {"src/small.cpp": source(10)})
        result = check_loc.check(
            root, threshold=100, grandfathered={"src/gone.cpp": 500}
        )
        self.assertFalse(result["passed"])
        violation = result["violations"][0]
        self.assertEqual(violation["kind"], "missing-grandfather-entry")
        self.assertIn("remove the entry", violation["message"])

    def test_a_new_file_is_caught_before_it_is_committed(self):
        root = make_repository(self, {"src/small.cpp": source(10)})
        (root / "src/untracked.cpp").write_text(source(500), encoding="utf-8")
        result = check_loc.check(root, threshold=100, grandfathered={})
        self.assertFalse(result["passed"])
        violation = result["violations"][0]
        self.assertEqual(violation["kind"], "over-threshold")
        self.assertEqual(violation["path"], "src/untracked.cpp")


class CommandLineTests(unittest.TestCase):
    def test_json_output_carries_the_budget_shape(self):
        root = make_repository(self, {"src/small.cpp": source(10)})
        listing = root / "grandfathered.json"
        listing.write_text(json.dumps({}), encoding="utf-8")
        result = run_check(root, "--grandfathered", str(listing), "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertEqual(payload["schema"], "lapis.loc/1")
        self.assertEqual(payload["threshold"], check_loc.THRESHOLD)
        self.assertTrue(payload["passed"])
        self.assertEqual(
            sorted(payload),
            ["counts", "grandfathered", "passed", "schema", "threshold", "violations"],
        )
        self.assertEqual(payload["counts"]["counted_files"], 1)
        self.assertEqual(payload["counts"]["violations"], 0)

    def test_violation_exits_one_and_names_the_file_and_the_threshold(self):
        root = make_repository(self, {"src/big.cpp": source(2000)})
        listing = root / "grandfathered.json"
        listing.write_text("{}", encoding="utf-8")
        result = run_check(root, "--grandfathered", str(listing))
        self.assertEqual(result.returncode, 1)
        self.assertIn("src/big.cpp", result.stdout)
        self.assertIn(str(check_loc.THRESHOLD), result.stdout)

    def test_missing_grandfather_list_is_a_usage_error(self):
        root = make_repository(self, {"src/small.cpp": source(10)})
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            status = check_loc.main(
                ["--root", str(root), "--grandfathered", str(root / "absent.json")]
            )
        self.assertEqual(status, 2)
        self.assertIn("absent.json", stderr.getvalue())

    def test_help_names_the_contract_and_the_hand_rolled_pattern(self):
        result = subprocess.run(
            [sys.executable, check_loc.__file__, "--help"],
            capture_output=True,
            text=True,
            timeout=60,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("ratcheted line-count budget", result.stdout)
        self.assertIn("wc -l", result.stdout)


if __name__ == "__main__":
    unittest.main()
