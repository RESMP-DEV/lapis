"""Switch and frame budget verification and receipt-shape contracts."""

import json
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest.mock import patch

from scripts import check_switch_frame_budget as checker

ROOT = Path(__file__).resolve().parents[1]
BUDGET_FILE = ROOT / "switch_frame_budget.json"
RECEIPT_FILE = ROOT.parent / "evidence/eight-session-workload-receipt.json"
HEADROOM = 1.4


def distribution(p50=1.0, p95=2.0, p99=3.0):
    """One percentile triple, shaped like the receipt's distributions."""
    return {"p50": p50, "p95": p95, "p99": p99}


def receipt(**overrides):
    """A fixture receipt with the shape the eight-session workload writes."""
    values = {
        "schema_version": 1,
        "schema": "lapis.eight-session-workload/1",
        "recorded_at": datetime.now(timezone.utc).isoformat(),
        "source_revision": "0" * 40,
        "source_dirty": False,
        "measured": {
            "distributions": {
                "agentKey": {
                    "dispatch": distribution(),
                    "frame": distribution(4.0, 5.0, 6.0),
                    "n": 300,
                    "timeouts": 0,
                },
                "categoryKey": {
                    "dispatch": distribution(7.0, 8.0, 9.0),
                    "frame": distribution(10.0, 11.0, 12.0),
                    "n": 75,
                    "timeouts": 0,
                },
            },
            "frame_timeouts": 0,
            "unavailable_history_pages": 0,
        },
    }
    values.update(overrides)
    return values


def budget(receipt_path, **overrides):
    """A fixture budget naming the fixture receipt, as the real one does."""
    values = {
        "name": "fixture",
        "reference": "fixture",
        "observed_basis": "fixture",
        "max_receipt_age_hours": 24,
        "metrics": [
            {
                "metric": "switch_dispatch.agentKey",
                "receipt": str(receipt_path),
                "distribution": "measured.distributions.agentKey.dispatch",
                "sample_count": "measured.distributions.agentKey.n",
                "min_samples": 300,
                "max_ms": {"p50_ms": 5.0, "p95_ms": 6.0, "p99_ms": 7.0},
            },
            {
                "metric": "switch_frame.agentKey",
                "receipt": str(receipt_path),
                "distribution": "measured.distributions.agentKey.frame",
                "sample_count": "measured.distributions.agentKey.n",
                "min_samples": 300,
                "max_ms": {"p50_ms": 5.0, "p95_ms": 6.0, "p99_ms": 7.0},
            },
        ],
    }
    values.update(overrides)
    return values


def measured_of(document, dotted):
    """One dotted path into a document."""
    current = document
    for part in dotted.split("."):
        current = current[part]
    return current


class SwitchFrameBudgetTests(unittest.TestCase):
    def write_receipt(self, directory, values):
        path = Path(directory) / "workload.json"
        path.write_text(json.dumps(values), encoding="utf-8")
        return path

    def write_budget(self, directory, source, **overrides):
        path = Path(directory) / "budget.json"
        path.write_text(json.dumps(budget(source, **overrides)), encoding="utf-8")
        return path

    def test_within_budget_passes_and_records_every_metric(self):
        with tempfile.TemporaryDirectory() as directory:
            source = self.write_receipt(directory, receipt())
            result = checker.check(source, budget(source))
        self.assertTrue(result["passed"])
        self.assertEqual(
            [item["metric"] for item in result["checks"]],
            [
                "switch_dispatch.agentKey.p50_ms",
                "switch_dispatch.agentKey.p95_ms",
                "switch_dispatch.agentKey.p99_ms",
                "switch_frame.agentKey.p50_ms",
                "switch_frame.agentKey.p95_ms",
                "switch_frame.agentKey.p99_ms",
            ],
        )
        self.assertIn("not GPU presentation", result["scope"])
        self.assertEqual(result["checks"][0]["samples"], 300)

    def test_over_budget_fails_the_exceeded_percentile(self):
        with tempfile.TemporaryDirectory() as directory:
            source = self.write_receipt(directory, receipt())
            values = budget(source)
            values["metrics"][0]["max_ms"]["p50_ms"] = 0.5
            result = checker.check(source, values)
        self.assertFalse(result["passed"])
        self.assertFalse(result["checks"][0]["passed"])
        self.assertTrue(result["checks"][1]["passed"])
        self.assertTrue(result["checks"][3]["passed"])

    def test_stale_receipt_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            source = self.write_receipt(
                directory,
                receipt(
                    recorded_at=(
                        datetime.now(timezone.utc) - timedelta(hours=25)
                    ).isoformat()
                ),
            )
            with self.assertRaises(ValueError):
                checker.check(source, budget(source))

    def test_empty_distribution_is_rejected(self):
        empty = receipt()
        empty["measured"]["distributions"]["agentKey"]["dispatch"] = {}
        missing = receipt()
        del missing["measured"]["distributions"]["agentKey"]["frame"]
        for values in (empty, missing):
            with tempfile.TemporaryDirectory() as directory:
                source = self.write_receipt(directory, values)
                with self.assertRaises(ValueError):
                    checker.check(source, budget(source))

    def test_timeout_receipt_is_rejected(self):
        frames = receipt()
        frames["measured"]["frame_timeouts"] = 1
        pages = receipt()
        pages["measured"]["unavailable_history_pages"] = 2
        lost = receipt()
        lost["measured"]["distributions"]["agentKey"]["timeouts"] = 3
        for values in (frames, pages, lost):
            with tempfile.TemporaryDirectory() as directory:
                source = self.write_receipt(directory, values)
                with self.assertRaises(ValueError):
                    checker.check(source, budget(source))

    def test_dirty_or_unversioned_receipt_is_rejected(self):
        dirty = receipt(source_dirty=True)
        unversioned = receipt()
        del unversioned["source_revision"]
        for values in (dirty, unversioned):
            with tempfile.TemporaryDirectory() as directory:
                source = self.write_receipt(directory, values)
                with self.assertRaises(ValueError):
                    checker.check(source, budget(source))

    def test_unordered_percentiles_and_short_samples_are_rejected(self):
        unordered = receipt()
        unordered["measured"]["distributions"]["agentKey"]["dispatch"] = {
            "p50": 9.0,
            "p95": 2.0,
            "p99": 3.0,
        }
        short = receipt()
        short["measured"]["distributions"]["agentKey"]["n"] = 299
        for values in (unordered, short):
            with tempfile.TemporaryDirectory() as directory:
                source = self.write_receipt(directory, values)
                with self.assertRaises(ValueError):
                    checker.check(source, budget(source))

    def test_a_receipt_the_budget_does_not_name_is_rejected(self):
        with tempfile.TemporaryDirectory() as directory:
            source = self.write_receipt(directory, receipt())
            other = Path(directory) / "other.json"
            other.write_text(json.dumps(receipt()), encoding="utf-8")
            values = budget(source)
            values["metrics"][0]["receipt"] = str(other)
            with self.assertRaises(ValueError):
                checker.check(source, values)

    def test_the_checker_refuses_to_overwrite_the_measured_receipt(self):
        with tempfile.TemporaryDirectory() as directory:
            source = self.write_receipt(directory, receipt())
            budget_path = self.write_budget(directory, source)
            before = source.read_text(encoding="utf-8")
            with (
                patch(
                    "sys.argv",
                    [
                        "check_switch_frame_budget.py",
                        str(source),
                        "--budget",
                        str(budget_path),
                        "--output",
                        str(source),
                    ],
                ),
                patch("builtins.print"),
            ):
                status = checker.main()
            self.assertEqual(status, 1)
            self.assertEqual(source.read_text(encoding="utf-8"), before)

    def test_a_stale_pass_receipt_is_removed_before_a_failed_run(self):
        with tempfile.TemporaryDirectory() as directory:
            source = self.write_receipt(
                directory,
                receipt(
                    recorded_at=(
                        datetime.now(timezone.utc) - timedelta(hours=25)
                    ).isoformat()
                ),
            )
            budget_path = self.write_budget(directory, source)
            output = Path(directory) / "receipt.json"
            output.write_text(json.dumps({"passed": True, "stale": True}))
            with (
                patch(
                    "sys.argv",
                    [
                        "check_switch_frame_budget.py",
                        str(source),
                        "--budget",
                        str(budget_path),
                        "--output",
                        str(output),
                    ],
                ),
                patch("builtins.print"),
            ):
                status = checker.main()
            self.assertEqual(status, 1)
            written = json.loads(output.read_text(encoding="utf-8"))
            self.assertFalse(written["passed"])
            self.assertNotIn("stale", written)

    def test_a_passing_run_writes_its_own_receipt(self):
        with tempfile.TemporaryDirectory() as directory:
            source = self.write_receipt(directory, receipt())
            budget_path = self.write_budget(directory, source)
            output = Path(directory) / "receipt.json"
            with (
                patch(
                    "sys.argv",
                    [
                        "check_switch_frame_budget.py",
                        str(source),
                        "--budget",
                        str(budget_path),
                        "--output",
                        str(output),
                    ],
                ),
                patch("builtins.print"),
            ):
                status = checker.main()
            self.assertEqual(status, 0)
            written = json.loads(output.read_text(encoding="utf-8"))
            self.assertTrue(written["passed"])
            self.assertEqual(written["source_receipt"], str(source))

    def test_an_over_budget_run_exits_nonzero_and_records_the_failure(self):
        with tempfile.TemporaryDirectory() as directory:
            source = self.write_receipt(directory, receipt())
            values = budget(source)
            values["metrics"][0]["max_ms"] = {
                "p50_ms": 1.5,
                "p95_ms": 1.8,
                "p99_ms": 3.5,
            }
            budget_path = Path(directory) / "budget.json"
            budget_path.write_text(json.dumps(values), encoding="utf-8")
            output = Path(directory) / "receipt.json"
            with (
                patch(
                    "sys.argv",
                    [
                        "check_switch_frame_budget.py",
                        str(source),
                        "--budget",
                        str(budget_path),
                        "--output",
                        str(output),
                    ],
                ),
                patch("builtins.print"),
            ):
                status = checker.main()
            self.assertEqual(status, 1)
            written = json.loads(output.read_text(encoding="utf-8"))
            self.assertFalse(written["passed"])
            failed = [item for item in written["checks"] if not item["passed"]]
            self.assertEqual(
                [item["metric"] for item in failed],
                ["switch_dispatch.agentKey.p95_ms"],
            )


class CheckedInBudgetTests(unittest.TestCase):
    """The tracked budget must stay derived from the tracked receipt."""

    def setUp(self):
        self.budget = json.loads(BUDGET_FILE.read_text(encoding="utf-8"))
        self.receipt = json.loads(RECEIPT_FILE.read_text(encoding="utf-8"))

    def test_every_metric_names_its_receipt_path_and_sample_minimum(self):
        for metric in self.budget["metrics"]:
            self.assertTrue(metric["receipt"])
            self.assertGreaterEqual(metric["min_samples"], 1)
            self.assertEqual(
                (ROOT.parent / metric["receipt"]).resolve(),
                RECEIPT_FILE.resolve(),
            )

    def test_thresholds_keep_the_measured_headroom(self):
        for metric in self.budget["metrics"]:
            values = measured_of(self.receipt, metric["distribution"])
            for percentile, maximum in metric["max_ms"].items():
                key = percentile.removesuffix("_ms")
                self.assertGreaterEqual(
                    maximum,
                    HEADROOM * values[key],
                    f"{metric['metric']} {percentile} is below the headroom",
                )
                self.assertAlmostEqual(
                    (maximum * 2) % 1,
                    0.0,
                    msg=f"{metric['metric']} {percentile} is not a 0.5 ms step",
                )
            samples = measured_of(self.receipt, metric["sample_count"])
            self.assertGreaterEqual(samples, metric["min_samples"])

    def test_the_tracked_receipt_passes_the_tracked_budget(self):
        budget = json.loads(BUDGET_FILE.read_text(encoding="utf-8"))
        age = datetime.now(timezone.utc) - datetime.fromisoformat(
            self.receipt["recorded_at"]
        )
        if age > timedelta(hours=budget["max_receipt_age_hours"]):
            self.skipTest(
                "the tracked receipt has aged past the budget window; re-run the "
                "eight-session workload"
            )
        result = checker.check(RECEIPT_FILE, budget)
        self.assertTrue(result["passed"], result["checks"])


if __name__ == "__main__":
    unittest.main()
