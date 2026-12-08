"""Check tracked source files against a ratcheted line-count budget.

Replaces the hand-rolled `wc -l` sweep over tracked sources, which reports
sizes without a budget and so lets a file grow unnoticed: this counts every
tracked source, compares it against the default threshold or its recorded
baseline, and fails when a file outgrows the budget it was given.

The grandfather list is a ceiling, not an equality. A listed file may not grow
past its recorded baseline; a listed file that shrinks keeps the baseline it
had until the list is ratcheted down on purpose; a listed file that reaches
the threshold must leave the list, and an unlisted file may not exceed the
threshold. Shrinking a file therefore never forces an edit here, which keeps
this file from becoming a merge-conflict hotspot between branches.

`python3 scripts/check_loc.py --tighten` rewrites the recorded baselines to
the counts the tree has today. It lowers them and drops the files that fell
to or below the threshold or that are gone. It never adds a file to the list.

Exit codes: 0 when every file is within budget, 1 when a file violates its
budget, 2 on a usage error.
"""

import argparse
import datetime
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CONTRACT = (
    "Check tracked source files against a ratcheted line-count budget, "
    "replacing the hand-rolled `wc -l` sweep that reports sizes without a "
    "budget."
)
# The budget every file outside the grandfather list has to meet.
THRESHOLD = 1000
# The source extensions the budget covers.
COUNTED_SUFFIXES = frozenset(
    {
        ".c",
        ".cc",
        ".cpp",
        ".cxx",
        ".h",
        ".hpp",
        ".hh",
        ".hxx",
        ".ipp",
        ".m",
        ".mm",
        ".py",
        ".qml",
        ".swift",
    }
)
# The files that were above the threshold when the budget was introduced, with
# the ceiling each one may not exceed. `python3 scripts/check_loc.py --tighten`
# rewrites the list to the counts the tree has today.
# Measured from the tree on 2026-12-07.
GRANDFATHERED: dict[str, int] = {
    "apps/desktop/qml/Main.qml": 4600,
    "apps/desktop/qml/Settings.qml": 1364,
    "apps/desktop/qml/Transcript.qml": 4376,
    "apps/desktop/src/config.cpp": 1519,
    "apps/desktop/src/live_connection.cpp": 1201,
    "apps/desktop/src/next_prompt.cpp": 1723,
    "apps/desktop/src/next_prompt.py": 2281,
    "apps/desktop/src/terminal_surface.cpp": 2627,
    "apps/desktop/src/transcript.cpp": 4327,
    "apps/desktop/src/transcript.hpp": 1394,
    "apps/desktop/src/transcript_math.cpp": 1350,
    "apps/desktop/src/workspace.cpp": 4490,
    "apps/desktop/src/workspace.hpp": 1136,
    "apps/desktop/tests/config_test.cpp": 1534,
    "apps/desktop/tests/next_prompt_test.cpp": 1881,
    "apps/desktop/tests/remote_thread_test.cpp": 1094,
    "apps/desktop/tests/terminal_input_test.cpp": 2208,
    "apps/desktop/tests/transcript_capture.cpp": 3517,
    "apps/desktop/tests/transcript_test.cpp": 3361,
    "apps/desktop/tests/ui_preview_test.cpp": 4274,
    "apps/desktop/tests/visual_ui_test.cpp": 1264,
    "apps/desktop/tests/workspace_test.cpp": 8401,
    "apps/ios/Lapis/Models.swift": 1040,
    "apps/remote/lapis_remote.py": 3348,
    "scripts/check_cli_launch.py": 2030,
    "scripts/check_ios_remote.py": 1057,
    "scripts/grok_review.py": 1059,
    "scripts/next_prompt_eval.py": 1096,
    "scripts/package_macos.py": 1932,
    "scripts/release_manifest.py": 1139,
    "scripts/runtime_diagnostics.py": 1173,
    "scripts/tests/test_lapis.py": 1199,
    "scripts/tests/test_lapis_remote.py": 2413,
    "scripts/tests/test_next_prompt.py": 3086,
    "scripts/tests/test_release_manifest.py": 1719,
    "services/session/src/session_service.cpp": 2375,
    "services/session/tests/attention_service_test.cpp": 1098,
}
# The text of the list in this file, so `--tighten` can rewrite it.
GRANDFATHERED_START = "GRANDFATHERED: dict[str, int] = {"
GRANDFATHERED_END = "\n}\n"
MEASURED_PATTERN = re.compile(r"^# Measured from the tree on .*\n", re.MULTILINE)


class LocError(RuntimeError):
    """Raised when the tree or the grandfather list cannot be read."""


def count_lines(path: Path) -> int:
    """The number of lines in a file, the measure `wc -l` reports."""
    try:
        data = path.read_text(encoding="utf-8", errors="replace")
    except OSError as error:
        raise LocError(f"Unable to read {path}: {error}") from error
    if not data:
        return 0
    lines = data.count("\n")
    if not data.endswith("\n"):
        lines += 1
    return lines


def tracked_files(root: Path, git_executable: str = "git") -> list[str]:
    """The tracked and the not-ignored files in the tree, as git sees them."""
    try:
        result = subprocess.run(
            [
                git_executable,
                "ls-files",
                "--cached",
                "--others",
                "--exclude-standard",
                "-z",
            ],
            cwd=root,
            capture_output=True,
            text=True,
            timeout=60,
            check=False,
        )
    except (OSError, subprocess.SubprocessError) as error:
        raise LocError(f"Unable to list the tracked files: {error}") from error
    if result.returncode != 0:
        raise LocError(
            f"git ls-files failed with exit code {result.returncode}: "
            f"{result.stderr.strip()}"
        )
    return [name for name in result.stdout.split("\0") if name]


def counted_files(root: Path, git_executable: str = "git") -> dict[str, int]:
    """The line count of every tracked source the budget covers."""
    counted: dict[str, int] = {}
    for name in tracked_files(root, git_executable):
        if Path(name).suffix not in COUNTED_SUFFIXES:
            continue
        path = root / name
        if path.is_file():
            counted[name] = count_lines(path)
    return counted


def check(
    root: Path,
    threshold: int = THRESHOLD,
    grandfathered: dict[str, int] | None = None,
    git_executable: str = "git",
) -> dict:
    """Compare every tracked source with the budget it was given."""
    baselines = GRANDFATHERED if grandfathered is None else grandfathered
    names = tracked_files(root, git_executable)
    counted = counted_files(root, git_executable)
    violations: list[dict] = []
    records: list[dict] = []
    for name, baseline in sorted(baselines.items()):
        if name not in counted:
            violations.append(
                {
                    "path": name,
                    "lines": None,
                    "limit": baseline,
                    "kind": "missing-grandfather-entry",
                    "message": (
                        f"{name} is on the grandfather list but is not in the "
                        "tree; remove the entry"
                    ),
                }
            )
            continue
        lines = counted[name]
        records.append(
            {
                "path": name,
                "baseline": baseline,
                "lines": lines,
                "slack": baseline - lines,
            }
        )
        if lines > baseline:
            violations.append(
                {
                    "path": name,
                    "lines": lines,
                    "limit": baseline,
                    "kind": "grew-past-baseline",
                    "message": (
                        f"{name} has {lines} lines, above its recorded baseline "
                        f"of {baseline}"
                    ),
                }
            )
        elif lines <= threshold:
            violations.append(
                {
                    "path": name,
                    "lines": lines,
                    "limit": threshold,
                    "kind": "stale-grandfather-entry",
                    "message": (
                        f"{name} has {lines} lines, at or below the "
                        f"{threshold}-line limit; remove it from the "
                        "grandfather list"
                    ),
                }
            )
    for name, lines in sorted(counted.items()):
        if name in baselines:
            continue
        if lines > threshold:
            violations.append(
                {
                    "path": name,
                    "lines": lines,
                    "limit": threshold,
                    "kind": "over-threshold",
                    "message": (
                        f"{name} has {lines} lines, above the {threshold}-line "
                        "limit for a file outside the grandfather list"
                    ),
                }
            )
    return {
        "schema": "lapis.loc/1",
        "threshold": threshold,
        "passed": not violations,
        "counts": {
            "tracked_files": len(names),
            "counted_files": len(counted),
            "grandfathered": len(records),
            "violations": len(violations),
        },
        "violations": violations,
        "grandfathered": records,
    }


def tightened_baselines(
    root: Path,
    threshold: int = THRESHOLD,
    git_executable: str = "git",
    listed: dict[str, int] | None = None,
) -> dict[str, int]:
    """The baselines the tree supports today: the listed files that are still
    above the threshold, at the size they have now."""
    counted = counted_files(root, git_executable)
    entries = GRANDFATHERED if listed is None else listed
    baselines: dict[str, int] = {}
    for name in entries:
        lines = counted.get(name)
        if lines is None or lines <= threshold:
            continue
        # Tightening only ever lowers a ceiling. A file that grew past its
        # ceiling must fail the check, not be forgiven by a rewrite.
        baselines[name] = min(entries[name], lines)
    return baselines


def render_grandfathered(baselines: dict[str, int]) -> str:
    """The source text of the grandfather list."""
    lines = [f'    "{name}": {count},' for name, count in sorted(baselines.items())]
    return GRANDFATHERED_START + "\n" + "\n".join(lines) + "\n}\n"


def write_grandfathered(script: Path, baselines: dict[str, int]) -> None:
    """Rewrite the grandfather list in this script."""
    try:
        text = script.read_text(encoding="utf-8")
    except OSError as error:
        raise LocError(f"Unable to read {script}: {error}") from error
    if GRANDFATHERED_START not in text:
        raise LocError(f"{script} does not hold the grandfather list")
    start = text.index(GRANDFATHERED_START)
    end = text.index(GRANDFATHERED_END, start) + len(GRANDFATHERED_END)
    today = datetime.date.today().isoformat()
    text = MEASURED_PATTERN.sub(f"# Measured from the tree on {today}.\n", text)
    block = render_grandfathered(baselines)
    try:
        script.write_text(text[:start] + block + text[end:], encoding="utf-8")
    except OSError as error:
        raise LocError(f"Unable to write {script}: {error}") from error


def tighten(
    root: Path,
    threshold: int = THRESHOLD,
    git_executable: str = "git",
    script: Path | None = None,
    listed: dict[str, int] | None = None,
) -> dict:
    """Rewrite the recorded baselines to the counts the tree has today."""
    baselines = tightened_baselines(root, threshold, git_executable, listed)
    write_grandfathered(script or Path(__file__).resolve(), baselines)
    return check(root, threshold=threshold, grandfathered=baselines)


def report(result: dict) -> None:
    """Print the files that outgrew the budget they were given."""
    for violation in result["violations"]:
        print(f"FAIL {violation['message']}", flush=True)
    if result["passed"]:
        counts = result["counts"]
        print(
            f"PASS line count: {counts['counted_files']} tracked sources within "
            f"the {result['threshold']}-line budget "
            f"({counts['grandfathered']} grandfathered)",
            flush=True,
        )


def load_grandfathered(path: Path) -> dict[str, int]:
    """Read a grandfather list from a JSON file of path to line count."""
    try:
        payload = json.loads(path.read_text(encoding="utf-8"))
    except OSError as error:
        raise LocError(
            f"Unable to read the grandfather list {path}: {error}"
        ) from error
    except (UnicodeError, json.JSONDecodeError) as error:
        raise LocError(
            f"Grandfather list {path} is not readable JSON: {error}"
        ) from error
    if not isinstance(payload, dict):
        raise LocError(f"Grandfather list {path} must be a JSON object")
    baselines: dict[str, int] = {}
    for name, baseline in payload.items():
        if not isinstance(name, str) or not isinstance(baseline, int):
            raise LocError(
                f"Grandfather list {path} must map file paths to line counts"
            )
        baselines[name] = baseline
    return baselines


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description=CONTRACT,
        epilog=(
            "Example:\n"
            "  python3 scripts/check_loc.py --json\n"
            "  python3 scripts/check_loc.py --tighten\n"
            "\n"
            "Anti-pattern:\n"
            "  fd -e cpp -e qml -e py . | xargs wc -l | sort -n\n"
            "  a size report with no budget, so growth stays invisible\n"
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "--root",
        type=Path,
        default=ROOT,
        help="repository root to read (default: this checkout)",
    )
    parser.add_argument(
        "--grandfathered",
        type=Path,
        default=None,
        help="JSON file holding the grandfather list (default: the list in this script)",
    )
    parser.add_argument(
        "--tighten",
        action="store_true",
        help=(
            "rewrite the recorded baselines to the counts the tree has today; "
            "it lowers them and drops files that fell to or below the "
            "threshold or that are gone, and never adds a file"
        ),
    )
    parser.add_argument("--json", action="store_true", help="machine-readable output")
    return parser.parse_args(argv)


def main(argv=None) -> int:
    arguments = parse_args(argv)
    root = arguments.root.resolve()
    if arguments.tighten and arguments.grandfathered is not None:
        print(
            "error: --tighten rewrites the list in this script and cannot be "
            "combined with --grandfathered",
            file=sys.stderr,
            flush=True,
        )
        return 2
    try:
        if arguments.tighten:
            result = tighten(root)
        elif arguments.grandfathered is None:
            result = check(root)
        else:
            result = check(
                root,
                grandfathered=load_grandfathered(arguments.grandfathered.resolve()),
            )
    except LocError as error:
        print(f"error: {error}", file=sys.stderr, flush=True)
        return 2
    if arguments.json:
        print(json.dumps(result, indent=2))
    else:
        report(result)
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
