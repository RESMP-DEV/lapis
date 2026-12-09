"""Receipt-shape and argument contracts for the eight-session workload."""

import argparse
import json
import stat
import sys
import tempfile
import unittest
from pathlib import Path

from scripts import eight_session_workload as workload


def arguments(**overrides):
    values = {
        "categories": 2,
        "sessions": 8,
        "switches": 300,
        "gap_ms": 60,
        "warmup": 40,
        "burst_lines": 30,
        "burst_interval_ms": 150,
        "history_pages": 2,
        "interaction_log": False,
    }
    values.update(overrides)
    return argparse.Namespace(**values)


def benchmark_result(**overrides):
    def summary(value):
        return {"n": 1, "p50": value, "p95": value, "p99": value}

    values = {
        "agentKey": {
            "dispatch": summary(1.0),
            "synced": summary(2.0),
            "frame": summary(3.0),
            "unchanged": 0,
            "timeouts": 0,
        },
        "categoryKey": {
            "dispatch": summary(4.0),
            "synced": summary(5.0),
            "frame": summary(6.0),
            "unchanged": 0,
            "timeouts": 0,
        },
        "historyPage": {
            "dispatch": summary(0.1),
            "synced": summary(0.2),
            "frame": summary(0.3),
            "unchanged": 0,
            "timeouts": 0,
            "unavailable": 0,
        },
        "historyReturn": {
            "dispatch": summary(0.4),
            "synced": summary(0.4),
            "frame": summary(0.5),
            "unchanged": 0,
            "timeouts": 0,
        },
        "frameTimeouts": 0,
        "unchangedKeys": 0,
        "unavailableHistoryPages": 0,
    }
    values.update(overrides)
    return values


class ReceiptTests(unittest.TestCase):
    def test_receipt_names_the_workload_and_reports_switch_and_frame_tails(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            benchmark = root / "fake_benchmark.py"
            output = root / "receipt.json"
            output.write_text("stale")
            benchmark.write_text(
                f"#!{sys.executable}\n"
                "import json, sys\n"
                "out = sys.argv[sys.argv.index('--output') + 1]\n"
                f"open(out, 'w').write({json.dumps(json.dumps(benchmark_result()))})\n",
                encoding="utf-8",
            )
            benchmark.chmod(benchmark.stat().st_mode | stat.S_IXUSR)
            result, command = workload.run_benchmark(
                arguments(output=output, benchmark=benchmark)
            )
            self.assertEqual(command[0], str(benchmark))
            receipt = workload.receipt(result, arguments(), command)
            self.assertEqual(receipt["schema"], workload.SCHEMA)
            self.assertFalse(receipt["budget"]["promoted"])
            self.assertIn("8 stand-in agent sessions", receipt["scope"])
            self.assertIn("bursty output and history paging", receipt["scope"])
            self.assertEqual(
                receipt["measured"]["switch_frame"]["agentKey"],
                {"p50": 3.0, "p95": 3.0, "p99": 3.0},
            )
            self.assertEqual(
                receipt["measured"]["switch_dispatch"]["categoryKey"],
                {"p50": 4.0, "p95": 4.0, "p99": 4.0},
            )
            self.assertEqual(
                receipt["measured"]["history"]["page_frame"],
                {"p50": 0.3, "p95": 0.3, "p99": 0.3},
            )
            self.assertEqual(receipt["workload"]["sessions"], 8)
            self.assertEqual(receipt["workload"]["categories"], 2)
            self.assertEqual(receipt["workload"]["burst_lines"], 30)
            self.assertEqual(receipt["workload"]["history_pages"], 2)
            self.assertEqual(
                receipt["measured"]["distributions"]["historyPage"]["n"], 1
            )
            self.assertEqual(
                receipt["measured"]["distributions"]["historyPage"]["timeouts"], 0
            )
            shown = json.dumps(receipt["workload"]["benchmark_command"])
            self.assertNotIn(str(root), shown)
            self.assertTrue(
                receipt["workload"]["benchmark_command"][0].startswith("<external>/")
            )

    def test_partial_benchmark_result_fails_instead_of_writing_a_receipt(self):
        result = benchmark_result()
        del result["historyPage"]
        with self.assertRaises(workload.WorkloadError):
            workload.measurements(result)

    def test_malformed_distribution_fails_loudly(self):
        result = benchmark_result()
        result["agentKey"]["dispatch"] = {"p50": "not-a-number"}
        with self.assertRaises(workload.WorkloadError):
            workload.measurements(result)

    def test_missing_top_level_counter_fails_loudly(self):
        result = benchmark_result()
        del result["frameTimeouts"]
        with self.assertRaises(workload.WorkloadError):
            workload.measurements(result)

    def test_scope_follows_the_actual_workload(self):
        result = benchmark_result()
        receipt = workload.receipt(
            result,
            arguments(sessions=4, burst_lines=0, history_pages=0),
            [],
            ("revision", False),
        )
        self.assertIn(
            "4 stand-in agent sessions under a quiet screen", receipt["scope"]
        )

    def test_failed_benchmark_unlinks_prior_output_and_raises(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            benchmark = root / "fail_benchmark.py"
            output = root / "receipt.json"
            output.write_text("stale")
            benchmark.write_text(
                f"#!{sys.executable}\nimport sys; sys.exit(1)\n", encoding="utf-8"
            )
            benchmark.chmod(benchmark.stat().st_mode | stat.S_IXUSR)
            with self.assertRaises(workload.WorkloadError):
                workload.run_benchmark(arguments(output=output, benchmark=benchmark))
            self.assertFalse(output.exists())


class RunBenchmarkTests(unittest.TestCase):
    def test_missing_benchmark_names_the_build_command(self):
        with tempfile.TemporaryDirectory() as directory:
            missing = Path(directory) / "lapis_switch_benchmark"
            with self.assertRaises(workload.WorkloadError) as raised:
                workload.run_benchmark(arguments(benchmark=missing))
        self.assertIn("lapis_switch_benchmark", str(raised.exception))


if __name__ == "__main__":
    unittest.main()
