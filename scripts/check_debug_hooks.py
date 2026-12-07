"""Check that every debug hook in the tree is listed in docs/debugging.md.

Replaces the hand-rolled sweep over the identifier prefix that drifts from
the code: this reads the environment switches, the CMake options and cache
variables, and the Qt logging categories out of the source, then fails when
the index does not document one of them, or documents a hook the tree no
longer has.

Exit codes: 0 when the index matches the tree, 1 when a hook is undocumented
or a documented hook is gone, 2 on a usage error.
"""

import argparse
import json
import os
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DOCUMENT = Path("docs/debugging.md")
SOURCE_SUFFIXES = frozenset(
    {
        ".c",
        ".cmake",
        ".cc",
        ".cpp",
        ".cxx",
        ".h",
        ".hh",
        ".hpp",
        ".m",
        ".mm",
        ".py",
        ".qml",
    }
)
CMAKE_NAMES = frozenset({"CMakeLists.txt", "CMakePresets.json"})
# The index itself, the receipts and the vendored trees hold identifiers
# without holding hooks, so they are not part of the tree this check reads.
SKIPPED_DIRECTORIES = frozenset(
    {
        ".git",
        ".sindexer",
        ".worktrees",
        "__pycache__",
        "assets",
        "build",
        "docs",
        "evidence",
        "node_modules",
        "runtime",
        "site",
        "third_party",
    }
)
IDENTIFIER_PATTERN = re.compile(r"LAPIS_[A-Z0-9_]+")
# A name counts as an environment switch only inside a string literal: a
# compile-time constant passed to a call is not a switch.
STRING_LITERAL_PATTERN = re.compile(r'"[^"\\]*(?:\\.[^"\\]*)*"')
# A name on a line that reads or writes the environment is an environment
# switch; the call patterns below catch the ones split over several lines.
ENVIRONMENT_MARKERS = (
    "os.environ",
    "environ[",
    "qEnvironmentVariable",
    "qgetenv",
    "getenv(",
    "qputenv",
    "setenv(",
    "putenv(",
    "ENV{",
)
ENVIRONMENT_CALL_PATTERNS = (
    re.compile(r"qEnvironmentVariable(?:IsSet)?\s*\(\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"qgetenv\s*\(\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"(?:std::)?getenv\s*\(\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"qputenv\s*\(\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"setenv\s*\(\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"putenv\s*\(\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"os\.environ\s*\[\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"os\.environ\.get\s*\(\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"os\.environ\.setdefault\s*\(\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"os\.getenv\s*\(\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"environ\s*\[\s*\"([A-Z][A-Z0-9_]*)\""),
    re.compile(r"\$\{?ENV\{([A-Z][A-Z0-9_]*)\}\}?"),
)
CMAKE_OPTION_PATTERN = re.compile(
    r"^[ \t]*option\s*\(\s*(LAPIS_[A-Z0-9_]+)", re.MULTILINE
)
CMAKE_CACHE_PATTERN = re.compile(
    r"^[ \t]*set\s*\(\s*(LAPIS_[A-Z0-9_]+)[^)]*\bCACHE\b", re.MULTILINE
)
CMAKE_PROPERTY_PATTERN = re.compile(r"set_property\s*\(\s*CACHE\s+(LAPIS_[A-Z0-9_]+)")
LOGGING_CATEGORY_PATTERN = re.compile(
    r"Q_LOGGING_CATEGORY\s*\(\s*([A-Za-z_][A-Za-z0-9_.]*)"
)
KINDS = ("environment", "cmake", "logging")


class HookError(RuntimeError):
    """Raised when the tree or the index cannot be read."""


def scanned_files(root):
    """Every first-party source, CMake and preset file under the root."""
    files = []
    for directory, subdirectories, names in os.walk(root):
        subdirectories[:] = sorted(
            name for name in subdirectories if name not in SKIPPED_DIRECTORIES
        )
        for name in sorted(names):
            path = Path(directory) / name
            if path.suffix in SOURCE_SUFFIXES or name in CMAKE_NAMES:
                files.append(path)
    return files


def read_text(path):
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except OSError as error:
        raise HookError(f"Unable to read {path}: {error}") from error


def line_of(text, offset):
    """The 1-based line number of an offset in the text."""
    return text.count("\n", 0, offset) + 1


def record(found, kind, identifier, path, line, root):
    """Remember where a hook of this kind was seen."""
    if not identifier.startswith("LAPIS_") and kind != "logging":
        return
    relative = path.relative_to(root).as_posix()
    found.setdefault((kind, identifier), set()).add(f"{relative}:{line}")


def environment_switches(text, path, root, found):
    """Names read from or written to the environment as environment switches."""
    for number, line in enumerate(text.splitlines(), start=1):
        if not any(marker in line for marker in ENVIRONMENT_MARKERS):
            continue
        for literal in STRING_LITERAL_PATTERN.findall(line):
            for identifier in IDENTIFIER_PATTERN.findall(literal):
                record(found, "environment", identifier, path, number, root)
    for pattern in ENVIRONMENT_CALL_PATTERNS:
        for match in pattern.finditer(text):
            record(
                found,
                "environment",
                match.group(1),
                path,
                line_of(text, match.start()),
                root,
            )


def cmake_variables(text, path, root, found):
    """CMake options and cache variables the build reads."""
    for pattern in (CMAKE_OPTION_PATTERN, CMAKE_CACHE_PATTERN, CMAKE_PROPERTY_PATTERN):
        for match in pattern.finditer(text):
            record(
                found,
                "cmake",
                match.group(1),
                path,
                line_of(text, match.start()),
                root,
            )


def preset_variables(path, root, found):
    """Cache variables the checked-in CMake presets set."""
    try:
        payload = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError):
        return
    if not isinstance(payload, dict):
        return
    for group in ("configurePresets", "buildPresets"):
        for preset in payload.get(group, []):
            if not isinstance(preset, dict):
                continue
            for identifier in preset.get("cacheVariables", {}):
                if isinstance(identifier, str):
                    record(found, "cmake", identifier, path, 1, root)


def logging_categories(text, path, root, found):
    """Qt logging categories the source declares."""
    for match in LOGGING_CATEGORY_PATTERN.finditer(text):
        record(
            found,
            "logging",
            match.group(1),
            path,
            line_of(text, match.start()),
            root,
        )


def collect_hooks(root):
    """Read every hook in the tree, with the places it was seen."""
    found = {}
    live = set()
    for path in scanned_files(root):
        if path.name == "CMakePresets.json":
            preset_variables(path, root, found)
            live.update(IDENTIFIER_PATTERN.findall(read_text(path)))
            continue
        text = read_text(path)
        live.update(IDENTIFIER_PATTERN.findall(text))
        if path.suffix == ".cmake" or path.name == "CMakeLists.txt":
            cmake_variables(text, path, root, found)
        environment_switches(text, path, root, found)
        logging_categories(text, path, root, found)
    return found, live


def mentioned(identifier, text):
    """True when the index names the identifier as a whole word."""
    pattern = rf"(?<![A-Za-z0-9_]){re.escape(identifier)}(?![A-Za-z0-9_])"
    return re.search(pattern, text) is not None


def check(root):
    """Compare the tree with the index and report the difference."""
    document = root / DOCUMENT
    if not document.is_file():
        raise HookError(f"Missing debug hook index: {document}")
    try:
        index = document.read_text(encoding="utf-8")
    except OSError as error:
        raise HookError(f"Unable to read {document}: {error}") from error
    found, live = collect_hooks(root)
    required = []
    missing = []
    for identifier in sorted({name for _, name in found}):
        kinds = [kind for kind in KINDS if (kind, identifier) in found]
        locations = sorted(
            {
                location
                for kind, name in found
                if name == identifier
                for location in found[(kind, name)]
            }
        )
        entry = {
            "identifier": identifier,
            "kinds": kinds,
            "locations": locations,
        }
        required.append(entry)
        if not mentioned(identifier, index):
            missing.append(entry)
    documented = set(IDENTIFIER_PATTERN.findall(index))
    stale = [
        {"identifier": identifier, "kind": "documented"}
        for identifier in sorted(documented - live)
    ]
    required_names = {entry["identifier"] for entry in required}
    other = [{"identifier": identifier} for identifier in sorted(live - required_names)]
    return {
        "schema": "lapis.debug-hooks/1",
        "document": DOCUMENT.as_posix(),
        "passed": not missing and not stale,
        "counts": {
            "required": len(required),
            "environment": sum(
                1 for entry in required if "environment" in entry["kinds"]
            ),
            "cmake": sum(1 for entry in required if "cmake" in entry["kinds"]),
            "logging": sum(1 for entry in required if "logging" in entry["kinds"]),
            "missing": len(missing),
            "stale": len(stale),
            "live_names": len(live),
        },
        "required": required,
        "missing": missing,
        "stale": stale,
        "other": other,
    }


def report(result):
    """Print the difference between the tree and the index."""
    for entry in result["missing"]:
        print(
            f"FAIL undocumented hook {entry['identifier']} "
            f"({', '.join(entry['kinds'])}): "
            f"{entry['locations'][0]}",
            flush=True,
        )
    for entry in result["stale"]:
        print(
            f"FAIL stale hook {entry['identifier']}: no longer in the source",
            flush=True,
        )
    if result["passed"]:
        print(
            f"PASS debug hooks: {result['counts']['required']} hooks documented in "
            f"{result['document']}",
            flush=True,
        )


def parse_args(argv=None):
    parser = argparse.ArgumentParser(
        description=__doc__.splitlines()[0],
        epilog=(
            "Example:\n"
            "  python3 scripts/check_debug_hooks.py --json\n"
            "\n"
            "Anti-pattern:\n"
            "  rg -o 'LAPIS_[A-Z0-9_]+' . | sort -u\n"
            "  a remembered list of names that drifts from the code it names\n"
        ),
        formatter_class=argparse.RawDescriptionHelpFormatter,
    )
    parser.add_argument(
        "--root",
        type=Path,
        default=ROOT,
        help="repository root to read (default: this checkout)",
    )
    parser.add_argument("--json", action="store_true", help="machine-readable output")
    return parser.parse_args(argv)


def main(argv=None):
    arguments = parse_args(argv)
    root = arguments.root.resolve()
    try:
        result = check(root)
    except HookError as error:
        print(f"error: {error}", file=sys.stderr, flush=True)
        return 2
    if arguments.json:
        print(json.dumps(result, indent=2))
    else:
        report(result)
    return 0 if result["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
