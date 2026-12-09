#!/usr/bin/env python3
"""Run the eight-session switch and frame workload and record one receipt.

Drives the existing ``lapis_switch_benchmark`` with eight stand-in agent
sessions that keep writing bursts, pages back through kept history after every
agent switch, and records the switch and frame tails this machine produced in
Qt's offscreen/software mode. The receipt is a dated observation of this
machine's run; it promotes no budget.

Example:
    python3 scripts/eight_session_workload.py

Anti-pattern:
    Asserting a switch or frame budget from a README. The receipt exists so a
    budget decision starts from one named workload and its tails, never ahead
    of it.
"""

from __future__ import annotations

import argparse
import json
import platform
import subprocess
import sys
import tempfile
from datetime import datetime, timezone
from pathlib import Path
from typing import Any

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_BENCHMARK = ROOT / "build/desktop/apps/desktop/lapis_switch_benchmark"
SCHEMA = "lapis.eight-session-workload/1"
WORKLOAD = {
    "sessions": 8,
    "categories": 2,
    "switches": 300,
    "gap_ms": 60,
    "warmup": 40,
    "burst_lines": 30,
    "burst_interval_ms": 150,
    "history_pages": 2,
}
DISTRIBUTIONS = ("agentKey", "categoryKey", "historyPage", "historyReturn")
STATS = ("dispatch", "synced", "frame")
PERCENTILES = ("p50", "p95", "p99")
MODE = (
    "Qt offscreen/software; GUI-thread delivery, scene-graph sync and next "
    "frameSwapped, not GPU presentation"
)


class WorkloadError(RuntimeError):
    """The workload could not run, or its result cannot make a receipt."""


def machine_cpu() -> str:
    """This machine's CPU model, or an empty string when unreadable."""
    if sys.platform != "darwin":
        return ""
    try:
        result = subprocess.run(
            ["sysctl", "-n", "machdep.cpu.brand_string"],
            capture_output=True,
            text=True,
            timeout=5,
            check=True,
        )
    except (OSError, subprocess.SubprocessError):
        return ""
    return result.stdout.strip()


def source_state(exclude: Path | None = None) -> tuple[str | None, bool | None]:
    """The checked-out revision and whether the tree has local changes."""
    try:
        revision = subprocess.run(
            ["git", "rev-parse", "HEAD"],
            cwd=ROOT,
            capture_output=True,
            text=True,
            timeout=10,
            check=True,
        ).stdout.strip()
        status = subprocess.run(
            ["git", "status", "--porcelain"],
            cwd=ROOT,
            capture_output=True,
            text=True,
            timeout=10,
            check=True,
        ).stdout
        try:
            excluded = (
                "" if exclude is None else str(exclude.resolve().relative_to(ROOT))
            )
        except ValueError:
            excluded = ""
        dirty = any(line[3:] != excluded for line in status.splitlines())
    except (OSError, subprocess.SubprocessError) as error:
        raise WorkloadError(f"Unable to read the source state: {error}") from error
    return (revision or None, dirty)


def display_path(value: str) -> str:
    """A path safe to record: repo-relative, or an external basename."""
    path = Path(value)
    try:
        relative = path.resolve().relative_to(ROOT)
    except (OSError, ValueError):
        return f"<external>/{path.name}"
    return f"./{relative.as_posix()}"


def display_command(command: list[str]) -> list[str]:
    """The benchmark command without machine-specific absolute paths."""
    shown = list(command)
    if shown:
        shown[0] = display_path(shown[0])
    if "--output" in shown:
        index = shown.index("--output")
        if index + 1 < len(shown):
            shown[index + 1] = display_path(shown[index + 1])
    return shown


def tail(value: Any) -> dict[str, float]:
    """The switch and frame percentiles one distribution carries."""
    if not isinstance(value, dict):
        raise WorkloadError("benchmark distribution is not an object")
    result: dict[str, float] = {}
    for key in PERCENTILES:
        raw = value.get(key)
        if not isinstance(raw, (int, float)) or isinstance(raw, bool) or raw <= 0:
            raise WorkloadError(f"benchmark distribution is missing {key}")
        result[key] = float(raw)
    return result


_MISSING = object()


def counter(result: dict[str, Any], key: str, default: Any = _MISSING) -> int:
    """A nonnegative integer the benchmark reports at the top level."""
    value = result.get(key, default)
    if value is _MISSING:
        raise WorkloadError(f"benchmark result has invalid {key}")
    return count(value, key)


def count(value: Any, label: str) -> int:
    """A nonnegative integer, or a clean failure."""
    if not isinstance(value, int) or isinstance(value, bool) or value < 0:
        raise WorkloadError(f"benchmark result has invalid {label}")
    return value


def measurements(result: dict[str, Any]) -> dict[str, Any]:
    """The tails the receipt reports, checked so a partial run fails loudly."""
    distributions: dict[str, Any] = {}
    for name in DISTRIBUTIONS:
        report = result.get(name)
        if not isinstance(report, dict):
            raise WorkloadError(f"benchmark result has no {name} report")
        dispatch = report.get("dispatch", {})
        n = dispatch.get("n", 0) if isinstance(dispatch, dict) else 0
        distributions[name] = {
            **{stat: tail(report.get(stat, {})) for stat in STATS if stat in report},
            "n": count(n, f"{name}.dispatch.n"),
            "timeouts": count(report.get("timeouts", 0), f"{name}.timeouts"),
        }
    return {
        "mode": MODE,
        "history_page_mode": (
            "historyPage: request, the page's arrival from the service and the "
            "presenting frame swapped; historyReturn: the synchronous return "
            "and the presenting frame swapped"
        ),
        "switch_dispatch": {
            "agentKey": tail(distributions["agentKey"].get("dispatch", {})),
            "categoryKey": tail(distributions["categoryKey"].get("dispatch", {})),
        },
        "switch_frame": {
            "agentKey": tail(distributions["agentKey"].get("frame", {})),
            "categoryKey": tail(distributions["categoryKey"].get("frame", {})),
        },
        "history": {
            "page_frame": tail(distributions["historyPage"].get("frame", {})),
            "return_frame": tail(distributions["historyReturn"].get("frame", {})),
        },
        "distributions": distributions,
        "frame_timeouts": counter(result, "frameTimeouts"),
        "unchanged_switches": counter(result, "unchangedKeys"),
        "unavailable_history_pages": counter(result, "unavailableHistoryPages", 0),
    }


def receipt(
    result: dict[str, Any],
    arguments: argparse.Namespace,
    command: list[str],
    source: tuple[str | None, bool | None] | None = None,
) -> dict[str, Any]:
    """One dated receipt: this machine's tails, and no budget claim."""
    revision, dirty = source if source is not None else source_state()
    measured = measurements(result)
    modes = []
    if arguments.burst_lines:
        modes.append("bursty output")
    if arguments.history_pages:
        modes.append("history paging")
    scope = (
        f"{arguments.sessions} stand-in agent sessions under "
        + (" and ".join(modes) if modes else "a quiet screen")
        + ", with the switch and frame tails this machine produced in Qt's "
        "offscreen/software mode. A dated observation, not a budget."
    )
    return {
        "schema_version": 1,
        "recorded_at": datetime.now(timezone.utc).isoformat(),
        "schema": SCHEMA,
        "scope": scope,
        "source_revision": revision,
        "source_dirty": dirty,
        "environment": {
            "platform": sys.platform,
            "architecture": platform.machine(),
            "cpu": machine_cpu(),
            "python": platform.python_version(),
            "renderer": "offscreen/software; not GPU presentation",
        },
        "workload": {
            "sessions": arguments.sessions,
            "categories": arguments.categories,
            "switches": arguments.switches,
            "gap_ms": arguments.gap_ms,
            "warmup": arguments.warmup,
            "burst_lines": arguments.burst_lines,
            "burst_interval_ms": arguments.burst_interval_ms,
            "history_pages": arguments.history_pages,
            "interaction_log": arguments.interaction_log,
            "benchmark_command": display_command(command),
        },
        "measured": measured,
        "budget": {
            "promoted": False,
            "note": (
                "No switch, frame, history or sustained-output budget is "
                "promoted here; scripts/performance_budget.json keeps only the "
                "input-to-frame gate this run does not measure."
            ),
        },
        "non_claims": [
            "Offscreen/software timing is a GUI-thread delivery, sync and "
            "frameSwapped proxy, not GPU presentation or key-to-pixel latency.",
            "The sessions are synthetic stand-in CLIs, not real Codex, Claude "
            "or other agent sessions.",
            "The numbers are one run on this machine on the recorded date; they "
            "are not a bound on other hardware, displays or days.",
            "No budget is promoted. scripts/performance_budget.json keeps only "
            "the input-to-frame gate this workload does not measure.",
        ],
    }


def run_benchmark(arguments: argparse.Namespace) -> tuple[dict[str, Any], list[str]]:
    """Run the benchmark once and return its JSON result and command."""
    if not arguments.benchmark.is_file():
        raise WorkloadError(
            f"benchmark {arguments.benchmark} is missing; build it first with "
            "cmake --build --preset desktop --target lapis_switch_benchmark"
        )
    arguments.output.parent.mkdir(parents=True, exist_ok=True)
    # A failed or interrupted run must not leave an earlier receipt looking
    # current, so the target is unlinked before the benchmark starts.
    arguments.output.unlink(missing_ok=True)
    command = [
        str(arguments.benchmark),
        "--agents",
        str(arguments.sessions),
        "--categories",
        str(arguments.categories),
        "--switches",
        str(arguments.switches),
        "--gap-ms",
        str(arguments.gap_ms),
        "--warmup",
        str(arguments.warmup),
        "--burst-lines",
        str(arguments.burst_lines),
        "--burst-interval-ms",
        str(arguments.burst_interval_ms),
        "--history-pages",
        str(arguments.history_pages),
    ]
    if arguments.interaction_log:
        command.append("--interaction-log")
    try:
        # The benchmark writes its raw result to a scratch path so a failure
        # after it ran cannot leave a non-receipt file at the receipt path.
        with tempfile.TemporaryDirectory(prefix="lapis-eight-session-") as scratch:
            raw = Path(scratch) / "benchmark.json"
            command += ["--output", str(raw)]
            completed = subprocess.run(
                command, capture_output=True, text=True, check=False
            )
            if completed.returncode != 0:
                raise WorkloadError(
                    f"benchmark exited {completed.returncode}\n"
                    f"{completed.stdout}\n{completed.stderr}"
                )
            try:
                result = json.loads(raw.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError) as error:
                raise WorkloadError(f"cannot read benchmark result: {error}") from error
    except OSError as error:
        raise WorkloadError(f"Unable to run the benchmark: {error}") from error
    if not isinstance(result, dict):
        raise WorkloadError("benchmark result is not a JSON object")
    return result, command


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--benchmark", type=Path, default=DEFAULT_BENCHMARK)
    parser.add_argument("--sessions", type=int, default=WORKLOAD["sessions"])
    parser.add_argument("--categories", type=int, default=WORKLOAD["categories"])
    parser.add_argument("--switches", type=int, default=WORKLOAD["switches"])
    parser.add_argument("--gap-ms", type=int, default=WORKLOAD["gap_ms"])
    parser.add_argument("--warmup", type=int, default=WORKLOAD["warmup"])
    parser.add_argument("--burst-lines", type=int, default=WORKLOAD["burst_lines"])
    parser.add_argument(
        "--burst-interval-ms", type=int, default=WORKLOAD["burst_interval_ms"]
    )
    parser.add_argument("--history-pages", type=int, default=WORKLOAD["history_pages"])
    parser.add_argument(
        "--interaction-log", action="store_true", help="record with the interaction log"
    )
    parser.add_argument(
        "--output",
        type=Path,
        default=ROOT / "build/reports/eight-session-workload/receipt.json",
    )
    arguments = parser.parse_args()
    if arguments.categories < 2 or arguments.sessions < arguments.categories * 2:
        parser.error("at least two categories and two sessions per category")
    if arguments.switches < 1 or arguments.warmup < 0 or arguments.gap_ms < 0:
        parser.error("positive switches with nonnegative warmup and gap")
    if (
        min(arguments.burst_lines, arguments.burst_interval_ms, arguments.history_pages)
        < 0
    ):
        parser.error("nonnegative burst lines, burst interval and history pages")
    if arguments.output.is_file():
        parser.error(f"{arguments.output} exists; receipts are never overwritten")
    try:
        source = source_state(arguments.output)
        result, command = run_benchmark(arguments)
        measured = receipt(result, arguments, command, source)
        arguments.output.parent.mkdir(parents=True, exist_ok=True)
        arguments.output.write_text(
            json.dumps(measured, indent=2) + "\n", encoding="utf-8"
        )
    except (WorkloadError, KeyError, TypeError) as error:
        print(f"FAIL eight-session workload: {error}", file=sys.stderr)
        return 1
    print(f"recorded eight-session workload receipt: {arguments.output}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
