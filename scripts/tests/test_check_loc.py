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

    def test_grandfathered_file_that_shrinks_keeps_its_baseline(self):
        # The baseline is a ceiling, not an equality: shrinking a file must
        # not force an edit to this script.
        root = make_repository(self, {"src/big.cpp": source(120)})
        (root / "src/big.cpp").write_text(source(110), encoding="utf-8")
        result = check_loc.check(
            root, threshold=100, grandfathered={"src/big.cpp": 120}
        )
        self.assertTrue(result["passed"], result)
        self.assertEqual(result["violations"], [])
        record = result["grandfathered"][0]
        self.assertEqual(record["baseline"], 120)
        self.assertEqual(record["lines"], 110)
        self.assertEqual(record["slack"], 10)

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


class CeilingTests(unittest.TestCase):
    def test_a_shrink_needs_no_edit_to_the_budget(self):
        root = make_repository(self, {"src/big.cpp": source(120)})
        (root / "src/big.cpp").write_text(source(101), encoding="utf-8")
        result = check_loc.check(
            root, threshold=100, grandfathered={"src/big.cpp": 120}
        )
        self.assertTrue(result["passed"], result)

    def test_a_file_that_grows_past_its_ceiling_still_fails(self):
        root = make_repository(self, {"src/big.cpp": source(120)})
        (root / "src/big.cpp").write_text(source(121), encoding="utf-8")
        result = check_loc.check(
            root, threshold=100, grandfathered={"src/big.cpp": 120}
        )
        self.assertFalse(result["passed"])
        self.assertEqual(result["violations"][0]["kind"], "grew-past-baseline")

    def test_swift_c_and_m_sources_are_counted(self):
        root = make_repository(
            self,
            {
                "src/app.swift": source(10),
                "src/lib.c": source(10),
                "src/legacy.m": source(10),
                "src/other.cpp": source(10),
            },
        )
        result = check_loc.check(root, threshold=100, grandfathered={})
        self.assertEqual(result["counts"]["counted_files"], 4)


class TightenTests(unittest.TestCase):
    def budget(self, root):
        """A budget script holding a grandfather list."""
        script = root / "budget.py"
        script.write_text(
            "# The ceilings each listed file may not exceed.\n"
            "# Measured from the tree on 2020-01-01.\n"
            + check_loc.render_grandfathered(
                {"src/big.cpp": 200, "src/small.cpp": 500}
            ),
            encoding="utf-8",
        )
        return script

    def test_tighten_rewrites_the_baselines_to_the_current_counts(self):
        root = make_repository(self, {"src/big.cpp": source(120)})
        script = self.budget(root)
        result = check_loc.tighten(
            root,
            threshold=100,
            listed={"src/big.cpp": 200, "src/small.cpp": 500},
            script=script,
        )
        self.assertTrue(result["passed"], result)
        written = script.read_text(encoding="utf-8")
        self.assertIn('"src/big.cpp": 120,', written)
        self.assertNotIn('"src/big.cpp": 200,', written)

    def test_tighten_drops_a_file_that_fell_to_the_threshold(self):
        root = make_repository(self, {"src/big.cpp": source(90)})
        script = self.budget(root)
        result = check_loc.tighten(
            root,
            threshold=100,
            listed={"src/big.cpp": 200, "src/small.cpp": 500},
            script=script,
        )
        self.assertTrue(result["passed"], result)
        written = script.read_text(encoding="utf-8")
        self.assertNotIn("src/big.cpp", written)
        self.assertNotIn("src/small.cpp", written)

    def test_tighten_never_adds_a_file_to_the_list(self):
        root = make_repository(self, {"src/big.cpp": source(500)})
        script = self.budget(root)
        result = check_loc.tighten(
            root,
            threshold=100,
            listed={"src/small.cpp": 500},
            script=script,
        )
        self.assertFalse(result["passed"])
        self.assertEqual(result["violations"][0]["kind"], "over-threshold")
        self.assertNotIn("src/big.cpp", script.read_text(encoding="utf-8"))

    def test_tighten_rewrites_the_measured_line(self):
        root = make_repository(self, {"src/big.cpp": source(120)})
        script = self.budget(root)
        check_loc.tighten(
            root,
            threshold=100,
            listed={"src/big.cpp": 200},
            script=script,
        )
        written = script.read_text(encoding="utf-8")
        self.assertIn("# Measured from the tree on ", written)
        self.assertNotIn("2020-01-01", written)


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

    def test_tighten_cannot_be_combined_with_a_list_file(self):
        root = make_repository(self, {"src/small.cpp": source(10)})
        listing = root / "grandfathered.json"
        listing.write_text("{}", encoding="utf-8")
        stderr = io.StringIO()
        with contextlib.redirect_stderr(stderr):
            status = check_loc.main(
                ["--root", str(root), "--tighten", "--grandfathered", str(listing)]
            )
        self.assertEqual(status, 2)
        self.assertIn("--tighten", stderr.getvalue())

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
        self.assertIn("--tighten", result.stdout)


class RepositoryTests(unittest.TestCase):
    def test_the_repository_counts_swift_and_grandfathers_the_ios_model(self):
        # The Swift sources count against the budget now, and the iOS model is
        # grandfathered at the size it has. Other files are another owner's
        # budget, so this test does not speak for them.
        result = check_loc.check(check_loc.ROOT)
        listed = {record["path"]: record for record in result["grandfathered"]}
        self.assertIn("apps/ios/Lapis/Models.swift", listed)
        record = listed["apps/ios/Lapis/Models.swift"]
        # The baseline is a ceiling, so a file may sit below it. Growth past
        # it is still caught by the violation list below.
        self.assertLessEqual(record["lines"], record["baseline"])
        self.assertNotIn(
            "apps/ios/Lapis/Models.swift",
            [violation["path"] for violation in result["violations"]],
        )

    def test_the_repository_counts_swift_sources(self):
        self.assertIn(".swift", check_loc.COUNTED_SUFFIXES)
        counted = check_loc.counted_files(check_loc.ROOT)
        swift = {name for name in counted if name.endswith(".swift")}
        self.assertTrue(swift, "the tree holds Swift sources")
        for name in swift:
            self.assertEqual(
                counted[name], check_loc.count_lines(check_loc.ROOT / name)
            )


if __name__ == "__main__":
    unittest.main()
