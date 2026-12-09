#!/usr/bin/env python3
"""Check the eight-session switch and frame tails against the reviewed budget.

The budget in ``scripts/switch_frame_budget.json`` is derived from one
measured receipt, ``evidence/eight-session-workload-receipt.json``, produced
by ``scripts/eight_session_workload.py``. It gates the switch dispatch
latency, the switch frame latency and the history frame latency of that
workload. It is not the input-to-frame gate, which
``scripts/performance_budget.json`` keeps, and the receipt's numbers are Qt
offscreen/software frame-swapped proxies rather than GPU presentation.

Example:
    python3 scripts/check_switch_frame_budget.py evidence/eight-session-workload-receipt.json

Anti-pattern:
    Reading a switch or frame threshold from a README, a model card or a
    worker summary. Every threshold comes from the measured receipt, and the
    gate refuses a receipt it cannot date, count or order.
"""

from __future__ import annotations

import argparse
import json
import sys
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
SCHEMA_VERSION = 1
RECEIPT_SCHEMA = "lapis.eight-session-workload/1"
RECEIPT_SCHEMA_VERSION = 1
BUDGET_PATH = ROOT / "scripts/switch_frame_budget.json"
PERCENTILES = ("p50_ms", "p95_ms", "p99_ms")
RECEIPT_PERCENTILES = {"p50_ms": "p50", "p95_ms": "p95", "p99_ms": "p99"}
ZERO_COUNTERS = ("frame_timeouts", "unavailable_history_pages")
SCOPE = (
    "Eight-session switch dispatch, switch frame and history frame budget "
    "gate; Qt offscreen/software frame-swapped proxy, not GPU presentation "
    "and not an input-to-frame claim"
)


def fail(message: str) -> None:
    raise ValueError(message)


def load_receipt(path: Path) -> dict[str, Any]:
    """The measured receipt, or a clean failure."""
    try:
        receipt = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        fail(f"cannot read switch and frame receipt {path}: {error}")
    if not isinstance(receipt, dict):
        fail(f"switch and frame receipt {path} is not a JSON object")
    return receipt


def load_budget(path: Path) -> dict[str, Any]:
    """The reviewed budget, checked for the shape the gate depends on."""
    try:
        budget = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as error:
        fail(f"cannot read switch and frame budget {path}: {error}")
    if not isinstance(budget, dict):
        fail(f"switch and frame budget {path} is not a JSON object")
    for key in ("name", "reference", "observed_basis"):
        if not isinstance(budget.get(key), str) or not budget[key]:
            fail(f"switch and frame budget is missing {key}")
    max_age = budget.get("max_receipt_age_hours")
    if (
        not isinstance(max_age, (int, float))
        or isinstance(max_age, bool)
        or max_age <= 0
    ):
        fail("switch and frame budget max_receipt_age_hours must be positive")
    metrics = budget.get("metrics")
    if not isinstance(metrics, list) or not metrics:
        fail("switch and frame budget has no metrics")
    names: set[str] = set()
    for metric in metrics:
        if not isinstance(metric, dict):
            fail("switch and frame budget metric is not an object")
        for key in ("metric", "receipt", "distribution", "sample_count"):
            if not isinstance(metric.get(key), str) or not metric[key]:
                fail(f"switch and frame budget metric is missing {key}")
        if metric["metric"] in names:
            fail(f"switch and frame budget names {metric['metric']} twice")
        names.add(metric["metric"])
        minimum = metric.get("min_samples")
        if not isinstance(minimum, int) or isinstance(minimum, bool) or minimum < 1:
            fail(f"{metric['metric']} min_samples must be a positive integer")
        thresholds = metric.get("max_ms")
        if not isinstance(thresholds, dict) or set(thresholds) != set(PERCENTILES):
            fail(f"{metric['metric']} max_ms must name {', '.join(PERCENTILES)}")
        for percentile, maximum in thresholds.items():
            if (
                not isinstance(maximum, (int, float))
                or isinstance(maximum, bool)
                or maximum <= 0
            ):
                fail(f"{metric['metric']} max_ms.{percentile} is not a positive number")
        if not (thresholds["p50_ms"] <= thresholds["p95_ms"] <= thresholds["p99_ms"]):
            fail(f"{metric['metric']} max_ms percentiles are not ordered")
    return budget


def resolve(reference: str) -> Path:
    """A receipt path named by the budget, resolved against the repository."""
    candidate = Path(reference)
    if not candidate.is_absolute():
        candidate = ROOT / candidate
    return candidate.resolve()


def read_path(document: dict[str, Any], dotted: str) -> Any:
    """One dotted path into the receipt, or a clean failure."""
    current: Any = document
    for part in dotted.split("."):
        if not isinstance(current, dict) or part not in current:
            fail(f"receipt has no {dotted}")
        current = current[part]
    return current


def sibling(dotted: str, key: str) -> str:
    """The path of a value beside another one, such as the timeouts counter."""
    parent, _, _ = dotted.rpartition(".")
    if not parent:
        fail(f"{dotted} has no parent path")
    return f"{parent}.{key}"


def positive_number(value: Any, label: str) -> float:
    """A number above zero, or a clean failure."""
    if not isinstance(value, (int, float)) or isinstance(value, bool) or value <= 0:
        fail(f"{label} is missing or invalid")
    return float(value)


def counter(value: Any, label: str) -> int:
    """A nonnegative whole number, or a clean failure."""
    if not isinstance(value, int) or isinstance(value, bool) or value < 0:
        fail(f"{label} is missing or invalid")
    return value


def verified_receipt(receipt: dict[str, Any], budget: dict[str, Any]) -> None:
    """The receipt must be the right schema, current and free of losses."""
    if receipt.get("schema") != RECEIPT_SCHEMA:
        fail(f"unexpected receipt schema: {receipt.get('schema')!r}")
    version = receipt.get("schema_version", RECEIPT_SCHEMA_VERSION)
    if version != RECEIPT_SCHEMA_VERSION:
        fail(f"unexpected receipt schema_version: {version!r}")
    if receipt.get("source_dirty") is not False:
        fail("receipt source_dirty must be false; the budget needs a reproducible run")
    revision = receipt.get("source_revision")
    if not isinstance(revision, str) or not revision:
        fail("receipt source_revision is missing")
    try:
        recorded = datetime.fromisoformat(str(receipt["recorded_at"]))
    except (KeyError, ValueError) as error:
        fail(f"receipt recorded_at is missing or not ISO-8601: {error}")
    if recorded.tzinfo is None:
        fail("receipt recorded_at must include a timezone")
    age = datetime.now(timezone.utc) - recorded.astimezone(timezone.utc)
    if age < timedelta(0):
        fail("receipt recorded_at is in the future")
    max_age = budget["max_receipt_age_hours"]
    if age > timedelta(hours=max_age):
        fail(
            f"receipt is {age.total_seconds() / 3600:.1f} hours old; the budget "
            f"accepts at most {max_age} hours. Re-run the eight-session workload."
        )
    measured = receipt.get("measured")
    if not isinstance(measured, dict):
        fail("receipt has no measured section")
    for name in ZERO_COUNTERS:
        value = counter(measured.get(name), f"measured.{name}")
        if value:
            fail(f"receipt reports {name}={value}; the budget needs a run with none")


def measured_metric(receipt: dict[str, Any], metric: dict[str, Any]) -> dict[str, Any]:
    """One metric's percentiles and sample count, checked for meaning."""
    distribution = read_path(receipt, metric["distribution"])
    if not isinstance(distribution, dict):
        fail(f"{metric['distribution']} is not an object")
    values: dict[str, float] = {}
    for percentile in PERCENTILES:
        key = RECEIPT_PERCENTILES[percentile]
        values[percentile] = positive_number(
            distribution.get(key), f"{metric['distribution']}.{key}"
        )
    if not (values["p50_ms"] <= values["p95_ms"] <= values["p99_ms"]):
        fail(f"{metric['distribution']} percentiles are not ordered")
    samples = counter(
        read_path(receipt, metric["sample_count"]), metric["sample_count"]
    )
    if samples < metric["min_samples"]:
        fail(
            f"{metric['metric']} has {samples} samples; the budget needs at least "
            f"{metric['min_samples']} for its percentiles to mean anything"
        )
    timeouts_path = sibling(metric["sample_count"], "timeouts")
    timeouts = counter(read_path(receipt, timeouts_path), timeouts_path)
    if timeouts:
        fail(f"{metric['metric']} reports {timeouts} timeouts; the budget needs none")
    return {"values": values, "samples": samples}


def check(receipt_path: Path, budget: dict[str, Any]) -> dict[str, Any]:
    """Compare one measured receipt with the budget, and describe the result."""
    receipt = load_receipt(receipt_path)
    verified_receipt(receipt, budget)
    checked = receipt_path.resolve()
    checks: list[dict[str, Any]] = []
    passed = True
    for metric in budget["metrics"]:
        named = resolve(metric["receipt"])
        if named != checked:
            fail(
                f"{metric['metric']} names receipt {named}, but the checked "
                f"receipt is {checked}"
            )
        measured = measured_metric(receipt, metric)
        for percentile in PERCENTILES:
            value = measured["values"][percentile]
            maximum = metric["max_ms"][percentile]
            check_passed = value <= maximum
            passed = passed and check_passed
            checks.append(
                {
                    "metric": f"{metric['metric']}.{percentile}",
                    "measured_ms": value,
                    "max_ms": maximum,
                    "samples": measured["samples"],
                    "passed": check_passed,
                }
            )
    return {
        "schema_version": SCHEMA_VERSION,
        "recorded_at": datetime.now(timezone.utc).isoformat(),
        "scope": SCOPE,
        "source_receipt": str(receipt_path),
        "source_schema": receipt.get("schema"),
        "source_recorded_at": receipt.get("recorded_at"),
        "source_revision": receipt.get("source_revision"),
        "source_dirty": receipt.get("source_dirty"),
        "budget_name": budget["name"],
        "reference": budget["reference"],
        "max_receipt_age_hours": budget["max_receipt_age_hours"],
        "checks": checks,
        "passed": passed,
    }


def protected_paths(receipt: Path, budget_path: Path) -> set[Path]:
    """The paths this gate must never write over."""
    return {receipt.resolve(), budget_path.resolve()}


def write_receipt(path: Path, payload: dict[str, Any]) -> None:
    """One JSON receipt under the ignored build tree."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "receipt", type=Path, help="measured eight-session workload receipt"
    )
    parser.add_argument(
        "--budget", type=Path, default=BUDGET_PATH, help="reviewed budget file"
    )
    parser.add_argument(
        "--output",
        type=Path,
        default=ROOT / "build/reports/switch-frame-budget/receipt.json",
        help="ignored-build receipt path",
    )
    arguments = parser.parse_args()
    protected = protected_paths(arguments.receipt, arguments.budget)
    try:
        budget = load_budget(arguments.budget)
        protected |= {resolve(metric["receipt"]) for metric in budget["metrics"]}
        if arguments.output.resolve() in protected:
            fail("the output receipt must not overwrite the measured receipt")
        # Never leave a prior PASS receipt behind an interrupted or failed run.
        arguments.output.unlink(missing_ok=True)
        result = check(arguments.receipt, budget)
        write_receipt(arguments.output, result)
        print(
            f"{'PASS' if result['passed'] else 'FAIL'} switch frame budget: "
            f"{arguments.output}"
        )
        return 0 if result["passed"] else 1
    except (OSError, ValueError) as error:
        print(f"FAIL switch frame budget: {error}", file=sys.stderr)
        if arguments.output.resolve() in protected:
            print(
                f"FAIL switch frame budget: no receipt written to the protected "
                f"path {arguments.output}",
                file=sys.stderr,
            )
        else:
            try:
                write_receipt(
                    arguments.output,
                    {
                        "schema_version": SCHEMA_VERSION,
                        "recorded_at": datetime.now(timezone.utc).isoformat(),
                        "scope": (
                            "Switch and frame budget gate startup or verification "
                            "failure."
                        ),
                        "passed": False,
                        "error": str(error),
                    },
                )
            except OSError:
                pass
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
