"""The mirrored CLI tables in C++ and Python must agree at the source level."""

import re
import sys
import unittest
from dataclasses import dataclass
from pathlib import Path

from scripts.check_cli_launch import AGENT_MODE_FLAGS
from scripts.check_restore import RESUME_OPTIONS, STARTUP_ARGUMENTS
from scripts.runtime_diagnostics import KNOWN_HARNESSES

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "apps" / "remote"))

from lapis_remote import HARNESS_COMMANDS, HARNESS_FOLDERS  # noqa: E402


CPP_STRINGS = re.compile(r'"((?:\\.|[^"\\])*)"')
CATALOG_FILE = "apps/desktop/src/harness_catalog.cpp"


@dataclass(frozen=True)
class Harness:
    id: str
    command: str
    offered: bool
    resume_option: str


def cpp_string_table(source: str, name: str) -> list[str]:
    """Return the quoted values in the C++ table spelled ``name``."""
    opening = next(
        re.finditer(rf"\b{name}\s*\{{", source),
        None,
    )
    if opening is None:
        raise AssertionError(f"No C++ string table named {name}")
    depth = 0
    for index in range(opening.start(), len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return CPP_STRINGS.findall(source[opening.start() + 1 : index])
    raise AssertionError(f"Unclosed C++ string table named {name}")


def cpp_field(entry: str, field: str) -> str:
    match = re.search(
        rf"\.{field}\s*=\s*(?:QStringLiteral\(\"(?P<value>[^\"]*)\"\)|QString\(\)|\{{\}})",
        entry,
    )
    if match is None:
        raise AssertionError(f"No .{field} in harness entry {entry!r}")
    return match.group("value") or ""


def catalog() -> list[Harness]:
    source = (ROOT / CATALOG_FILE).read_text()
    body = re.search(
        r"static const std::vector<HarnessDescriptor> catalog\{(.*?)\n    \};",
        source,
        re.S,
    )
    if body is None:
        raise AssertionError(f"No catalog table in {CATALOG_FILE}")
    entries = re.split(r"(?=\{\.id\s*=)", body.group(1))
    return [
        Harness(
            id=cpp_field(entry, "id"),
            command=cpp_field(entry, "command"),
            offered=bool(re.search(r"\.offered\s*=\s*true", entry)),
            resume_option=cpp_field(entry, "resumeOption"),
        )
        for entry in entries
        if ".id =" in entry
    ]


def default_arguments() -> dict[str, list[str]]:
    source = (ROOT / CATALOG_FILE).read_text()
    body = re.search(
        r"QStringList HarnessDescriptor::defaultArguments\(\) const\s*\{(.*?)\n\}",
        source,
        re.S,
    )
    if body is None:
        raise AssertionError(f"No defaultArguments body in {CATALOG_FILE}")
    return {
        identifier: CPP_STRINGS.findall(arguments)
        for identifier, arguments in re.findall(
            r'id == QLatin1String\("([^"]+)"\)\)\s*return\s*\{(.*?)\};',
            body.group(1),
            re.S,
        )
    }


def executable_folders() -> list[str]:
    source = (ROOT / CATALOG_FILE).read_text()
    suffixes = re.search(r"for \(const auto\* suffix\s*:\s*\{(.*?)\}\)", source, re.S)
    tail = re.findall(r'QStringLiteral\("(/[^"]+)"\)', source)
    if suffixes is None:
        raise AssertionError(f"No executable suffix folders in {CATALOG_FILE}")
    return [f"~{suffix}" for suffix in CPP_STRINGS.findall(suffixes.group(1))] + tail


class HarnessParityTests(unittest.TestCase):
    def test_agent_mode_identities_match_cli_launch_flags(self):
        values = cpp_string_table(
            (
                ROOT / "services/session/include/lapis/session/launch_spec.hpp"
            ).read_text(),
            "agent_mode_identities",
        )
        self.assertEqual(len(values) % 3, 0, f"Incomplete agent-mode rows: {values}")
        cpp_flags = {
            name: flag
            for name, _option, flag in zip(values[::3], values[1::3], values[2::3])
            if flag
        }
        self.assertEqual(
            cpp_flags,
            AGENT_MODE_FLAGS,
            "services/session/include/lapis/session/launch_spec.hpp "
            "agent_mode_identities and scripts/check_cli_launch.py "
            f"AGENT_MODE_FLAGS disagree: {cpp_flags} != {AGENT_MODE_FLAGS}",
        )

    def test_catalog_ids_match_runtime_diagnostics(self):
        cpp_ids = {harness.id for harness in catalog()}
        self.assertEqual(
            cpp_ids,
            set(KNOWN_HARNESSES),
            f"{CATALOG_FILE} ids and scripts/runtime_diagnostics.py "
            f"KNOWN_HARNESSES disagree: {cpp_ids} != {set(KNOWN_HARNESSES)}",
        )

    def test_restore_resume_and_startup_arguments_match_catalog(self):
        harnesses = {harness.id: harness for harness in catalog()}
        defaults = default_arguments()
        resumable = {
            identifier
            for identifier, harness in harnesses.items()
            if harness.resume_option
        }
        excluded = resumable - set(RESUME_OPTIONS)
        self.assertEqual(
            set(RESUME_OPTIONS),
            resumable - {"agy"},
            f"{CATALOG_FILE} resumable ids and scripts/check_restore.py "
            f"RESUME_OPTIONS disagree: {sorted(resumable - {'agy'})} != "
            f"{sorted(RESUME_OPTIONS)}",
        )
        self.assertEqual(
            excluded,
            {"agy"},
            "scripts/check_restore.py RESUME_OPTIONS must exclude only agy; "
            f"uncovered resumable catalog ids are {sorted(excluded)}",
        )
        for identifier in RESUME_OPTIONS:
            self.assertEqual(
                harnesses[identifier].resume_option,
                RESUME_OPTIONS[identifier],
                f"{CATALOG_FILE} resumeOption and scripts/check_restore.py "
                f"RESUME_OPTIONS disagree for {identifier}: "
                f"{harnesses[identifier].resume_option} != {RESUME_OPTIONS[identifier]}",
            )
            self.assertEqual(
                defaults.get(identifier, []),
                STARTUP_ARGUMENTS.get(identifier, []),
                f"{CATALOG_FILE} defaultArguments and scripts/check_restore.py "
                f"STARTUP_ARGUMENTS disagree for {identifier}: "
                f"{defaults.get(identifier, [])} != "
                f"{STARTUP_ARGUMENTS.get(identifier, [])}",
            )

    def test_offered_catalog_matches_remote_commands_and_folders(self):
        offered_commands = [harness.command for harness in catalog() if harness.offered]
        self.assertEqual(
            offered_commands,
            list(HARNESS_COMMANDS),
            f"{CATALOG_FILE} offered commands and apps/remote/lapis_remote.py "
            f"HARNESS_COMMANDS disagree: {offered_commands} != "
            f"{list(HARNESS_COMMANDS)}",
        )
        cpp_folders = executable_folders()
        self.assertEqual(
            cpp_folders,
            list(HARNESS_FOLDERS),
            f"{CATALOG_FILE} executable search folders and "
            f"apps/remote/lapis_remote.py HARNESS_FOLDERS disagree: "
            f"{cpp_folders} != {list(HARNESS_FOLDERS)}",
        )

    def test_checkpoint_agents_match_catalog_as_a_set(self):
        known_agents = set(
            cpp_string_table(
                (ROOT / "services/session/src/agent_checkpoint.cpp").read_text(),
                "known_agents",
            )
        )
        catalog_ids = {harness.id for harness in catalog()}
        self.assertEqual(
            known_agents,
            catalog_ids,
            "services/session/src/agent_checkpoint.cpp known_agents and "
            f"{CATALOG_FILE} ids disagree: missing {sorted(catalog_ids - known_agents)}, "
            f"extra {sorted(known_agents - catalog_ids)}",
        )
