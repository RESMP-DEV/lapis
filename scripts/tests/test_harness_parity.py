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
CATALOG_HEADER = "apps/desktop/src/harness_catalog.hpp"
LAUNCH_FILE = "apps/desktop/src/workspace_launch.cpp"
MODELS_FILE = "apps/desktop/src/harness_models.cpp"
LAUNCH_SPEC_FILE = "services/session/include/lapis/session/launch_spec.hpp"
AGENT_MARK_FILE = "apps/desktop/qml/AgentMark.qml"
TRANSCRIPT_FILE = "apps/desktop/qml/Transcript.qml"
IOS_APP_FILE = "apps/ios/Lapis/LapisApp.swift"
AGENTS_DOC = "docs/agents.md"

# The name each CLI is shown under, as the picker, the status pane and the
# guide give it. The guide's own list pins the offered CLIs below; this table
# also names the retired one, which no guide lists.
CATALOG_LABELS = {
    "claude": "Claude",
    "codex": "Codex",
    "opencode": "OpenCode",
    "grok": "Grok",
    "omp": "OMP",
    "agy": "Antigravity",
    "kimi": "Kimi",
    "gemini": "Gemini",
    "shell": "Shell",
}
# The catalog's one entry that runs no CLI of its own: a Shell is the person's
# login shell with lapis's aliases in front of it (docs/agents.md, "Shell").
SHELL = "shell"
# The model flag each CLI takes, as its own help gives it. The catalog's
# modelOption has to write exactly this flag: another shape would start the
# CLI with a flag it does not read.
CATALOG_MODEL_FLAGS = {
    "claude": "--model",
    "codex": "-m",
    "opencode": "-m",
    "grok": "-m",
    "omp": "--model=",
    "agy": "--model",
    "kimi": "-m",
}

# The agent modes the session service knows, and the name each one carries
# (services/session/include/lapis/session/launch_spec.hpp).
AGENT_MODE_ROW = re.compile(
    r"\{AgentMode::(\w+),\s*\"([^\"]*)\",\s*\"([^\"]*)\",\s*\"([^\"]*)\"\}"
)
# The agent mode each HarnessAdapter names, in the catalog's own switch and in
# the launcher's.
ADAPTER_CASE = re.compile(
    r"case\s+HarnessAdapter::(\w+):\s*return\s+[^;]*?AgentMode::(\w+)\)?\s*;"
)
# The model flag each HarnessModelOption writes.
MODEL_OPTION_CASE = re.compile(
    r"case\s+HarnessModelOption::(\w+):\s*return\s*\{QStringLiteral\(\"([^\"]*)\"\)"
)
# The flags the transcript's model reader takes: option("--model") takes both
# "--model M" and "--model=M", and "-m" is read for every CLI but the one the
# guard names.
LONG_MODEL_FLAG = re.compile(r'option\("(--[^"]+)"\)')
SHORT_MODEL_FLAG = re.compile(
    r'(claude|!claude)\s*&&\s*word == QLatin1String\("(-[^"]+)"\)'
)
CLAUDE_GUARD = re.compile(r'const bool claude = harness == QLatin1String\("([^"]+)"\)')
# The display name the transcript's QML gives a harness id, and the ids the
# QML and the Swift maps name.
QML_DISPLAY_NAME = re.compile(r'harness === "([^"]+)"[^?]*\?\s*qsTr\("([^"]+)"\)')
SWIFT_CASE = re.compile(r'case\s+((?:"[^"]+"\s*,?\s*)+):')


@dataclass(frozen=True)
class Harness:
    id: str
    label: str
    command: str
    update_command: str
    offered: bool
    adapter: str
    model_option: str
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


def cpp_enum_field(entry: str, field: str) -> str:
    """The enumerator a catalog entry gives a field."""
    match = re.search(rf"\.{field}\s*=\s*\w+::(\w+)", entry)
    if match is None:
        raise AssertionError(f"No .{field} in harness entry {entry!r}")
    return match.group(1)


def cpp_enum_spellings(source: str, name: str) -> list[str]:
    """The enumerators of one enum, in the order the header spells them."""
    body = re.search(rf"enum class {name}\s*:\s*unsigned char\s*\{{([^}}]*)\}}", source)
    if body is None:
        raise AssertionError(f"No enum named {name}")
    return [
        spelling.strip() for spelling in body.group(1).split(",") if spelling.strip()
    ]


def braced_body(source: str, marker: str) -> str:
    """The braced body that follows a marker in a C++, QML or Swift source."""
    start = source.index(marker)
    opening = source.index("{", start)
    depth = 0
    for index in range(opening, len(source)):
        if source[index] == "{":
            depth += 1
        elif source[index] == "}":
            depth -= 1
            if depth == 0:
                return source[opening + 1 : index]
    raise AssertionError(f"Unclosed body after {marker}")


def agent_mode_names(source: str) -> dict[str, str]:
    """The name each agent mode carries, from the session's own table."""
    table = re.search(r"agent_mode_identities\{\{(.*?)\}\};", source, re.S)
    if table is None:
        raise AssertionError(f"No agent_mode_identities table in {LAUNCH_SPEC_FILE}")
    rows = AGENT_MODE_ROW.findall(table.group(1))
    if not rows:
        raise AssertionError(f"No agent mode rows in {LAUNCH_SPEC_FILE}")
    return {mode: name for mode, name, _option, _flag in rows}


def model_source_ids(source: str) -> set[str]:
    """The CLIs whose model list the desktop reads."""
    ask = braced_body(source, "void HarnessModels::ask(")
    read = braced_body(source, "void HarnessModels::readFiles(")
    identifiers = set(re.findall(r'harness == QLatin1String\("([^"]+)"\)', ask))
    for group in re.findall(r"for \(const auto\* id : \{([^}]*)\}\)", read):
        identifiers.update(re.findall(r'"([^"]+)"', group))
    return identifiers


def model_flag_readable(source: str, identifier: str, flag: str) -> bool:
    """Whether the transcript's model reader reads a flag back."""
    body = braced_body(source, "LaunchedModel launched_model(")
    guard = CLAUDE_GUARD.search(body)
    base = flag[:-1] if flag.endswith("=") else flag
    if base in set(LONG_MODEL_FLAG.findall(body)):
        return True
    short = SHORT_MODEL_FLAG.search(body)
    if short is not None and short.group(2) == flag:
        # "-m" is read for every CLI but the one the guard names.
        return not (
            short.group(1) == "!claude"
            and guard is not None
            and identifier == guard.group(1)
        )
    return False


def qml_mark_ids(source: str) -> list[str]:
    """The harness ids the QML mark map names."""
    body = braced_body(source, "readonly property var marks:")
    return re.findall(r'"([A-Za-z0-9_-]+)":\s*\{', body)


def qml_display_names(source: str) -> dict[str, str]:
    """The display name the transcript's QML gives each harness id."""
    body = braced_body(source, "function cliName()")
    return dict(QML_DISPLAY_NAME.findall(body))


def swift_accent_ids(source: str) -> list[str]:
    """The harness ids the Swift accent map names."""
    body = braced_body(source, "static func harness(")
    identifiers: list[str] = []
    for case in SWIFT_CASE.findall(body):
        identifiers.extend(re.findall(r'"([^"]+)"', case))
    return identifiers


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
            label=cpp_field(entry, "label"),
            command=cpp_field(entry, "command"),
            update_command=cpp_field(entry, "updateCommand"),
            offered=bool(re.search(r"\.offered\s*=\s*true", entry)),
            adapter=cpp_enum_field(entry, "adapter"),
            model_option=cpp_enum_field(entry, "modelOption"),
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


def documented_cli_names(text: str) -> list[str]:
    """The CLIs the agents guide names, in the picker's order."""
    flat = re.sub(r"\s+", " ", text)
    section = re.search(r"\*\*The CLI\.\*\* (.*?) appear", flat)
    if section is None:
        raise AssertionError(f"No CLI list in {AGENTS_DOC}")
    names = re.split(r",\s*|\s+and\s+", section.group(1))
    return [name.strip() for name in names if name.strip()]


def documented_update_commands(text: str) -> dict[str, str]:
    """The update command the agents guide names for each CLI."""
    flat = re.sub(r"\s+", " ", text)
    section = re.search(r"CLI updates itself first \((.*?)\)", flat)
    if section is None:
        raise AssertionError(f"No update command list in {AGENTS_DOC}")
    commands: dict[str, str] = {}
    for item in re.findall(r"`([^`]+)`", section.group(1)):
        parts = item.split()
        commands[parts[0]] = parts[1]
    return commands


def documented_resume_option(text: str, identifier: str) -> str:
    """The resume flag the agents guide names for one CLI."""
    flat = re.sub(r"\s+", " ", text)
    match = re.search(rf"`{identifier} (--[^`]+)`", flat)
    if match is None:
        raise AssertionError(f"No resume flag for {identifier} in {AGENTS_DOC}")
    return match.group(1)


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
        # The gateway finds each offered CLI's program by its command name. The
        # Shell runs the person's login shell, which is no program to find.
        offered_commands = [
            harness.command
            for harness in catalog()
            if harness.offered and harness.adapter != SHELL
        ]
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
        # A Shell records no conversation to resume, so it writes no checkpoint.
        checkpoint_agents = catalog_ids - {SHELL}
        self.assertEqual(
            known_agents,
            checkpoint_agents,
            "services/session/src/agent_checkpoint.cpp known_agents and "
            f"{CATALOG_FILE} ids disagree: missing "
            f"{sorted(checkpoint_agents - known_agents)}, "
            f"extra {sorted(known_agents - checkpoint_agents)}",
        )

    def test_catalog_adapters_match_the_agent_modes_they_name(self):
        catalog_source = (ROOT / CATALOG_FILE).read_text()
        launch_source = (ROOT / LAUNCH_FILE).read_text()
        spec_source = (ROOT / LAUNCH_SPEC_FILE).read_text()
        spellings = cpp_enum_spellings(
            (ROOT / CATALOG_HEADER).read_text(), "HarnessAdapter"
        )
        modes = agent_mode_names(spec_source)
        # The catalog names an agent mode with the adapter, and the launcher
        # names the mode the same adapter does.
        catalog_modes = dict(
            ADAPTER_CASE.findall(
                braced_body(catalog_source, "QString harness_adapter_name(")
            )
        )
        launch_modes = dict(
            ADAPTER_CASE.findall(
                braced_body(launch_source, "session::AgentMode launchMode(")
            )
        )
        self.assertEqual(
            catalog_modes,
            launch_modes,
            f"{CATALOG_FILE} harness_adapter_name and {LAUNCH_FILE} launchMode "
            f"name different agent modes: {catalog_modes} != {launch_modes}",
        )
        self.assertEqual(
            set(catalog_modes),
            set(spellings),
            f"{CATALOG_HEADER} HarnessAdapter names {sorted(spellings)} but "
            f"{CATALOG_FILE} harness_adapter_name maps {sorted(catalog_modes)}",
        )
        cli_modes = {name for name in modes.values() if name != "terminal"}
        for harness in catalog():
            self.assertIn(
                harness.adapter,
                spellings,
                f"{CATALOG_FILE} entry {harness.id} names the unknown adapter "
                f"{harness.adapter}",
            )
            mode = catalog_modes[harness.adapter]
            self.assertIn(
                mode,
                modes,
                f"{CATALOG_FILE} entry {harness.id} names the agent mode {mode}, "
                f"which {LAUNCH_SPEC_FILE} does not know",
            )
            named = modes[mode]
            if named == "terminal":
                # A plain terminal names no CLI, so it must not take one.
                self.assertNotIn(
                    harness.id,
                    cli_modes,
                    f"{CATALOG_FILE} entry {harness.id} runs as a plain terminal "
                    f"but takes the CLI name {harness.id}",
                )
            else:
                self.assertEqual(
                    named,
                    harness.id,
                    f"{CATALOG_FILE} entry {harness.id} runs as the {mode} agent "
                    f"mode, whose name {named} is the CLI's own id",
                )
        # Each CLI's own agent mode is named by exactly one entry, because the
        # launcher looks a mode's name up in the catalog for the CLI it runs.
        for mode, named in modes.items():
            if named == "terminal":
                continue
            claiming = [
                harness.id
                for harness in catalog()
                if catalog_modes[harness.adapter] == mode
            ]
            self.assertEqual(
                claiming,
                [named],
                f"{CATALOG_FILE} entries naming the {named} agent mode are "
                f"{claiming}, and the catalog needs one entry named {named}",
            )

    def test_catalog_model_options_match_the_flags_the_transcript_reads(self):
        catalog_source = (ROOT / CATALOG_FILE).read_text()
        models_source = (ROOT / MODELS_FILE).read_text()
        spellings = cpp_enum_spellings(
            (ROOT / CATALOG_HEADER).read_text(), "HarnessModelOption"
        )
        flags = dict(
            MODEL_OPTION_CASE.findall(
                braced_body(
                    catalog_source, "QStringList HarnessDescriptor::modelArguments("
                )
            )
        )
        self.assertEqual(
            set(flags) | {"unsupported"},
            set(spellings),
            f"{CATALOG_FILE} modelArguments writes {sorted(flags)} but "
            f"{CATALOG_HEADER} HarnessModelOption names {sorted(spellings)}",
        )
        for harness in catalog():
            self.assertIn(
                harness.model_option,
                spellings,
                f"{CATALOG_FILE} entry {harness.id} names the unknown model "
                f"option {harness.model_option}",
            )
            flag = flags.get(harness.model_option, "")
            expected = CATALOG_MODEL_FLAGS.get(harness.id, "")
            self.assertEqual(
                flag,
                expected,
                f"{CATALOG_FILE} entry {harness.id} writes the model flag "
                f"{flag or 'none'}, but the CLI takes {expected or 'none'}; "
                f"name it in CATALOG_MODEL_FLAGS when it is a new CLI",
            )
            if not flag:
                continue
            self.assertTrue(
                model_flag_readable(models_source, harness.id, flag),
                f"{CATALOG_FILE} entry {harness.id} writes the model flag {flag}, "
                f"which {MODELS_FILE} launched_model does not read back",
            )
        # A CLI whose model list the desktop reads must take a model flag, and
        # a CLI with no list must not offer one.
        sources = model_source_ids(models_source)
        with_option = {
            harness.id for harness in catalog() if harness.model_option != "unsupported"
        }
        self.assertEqual(
            with_option,
            sources,
            f"{CATALOG_FILE} entries taking a model flag are {sorted(with_option)} "
            f"but {MODELS_FILE} reads model lists for "
            f"{sorted(sources)}",
        )

    def test_catalog_update_commands_match_the_documented_commands(self):
        harnesses = {harness.id: harness for harness in catalog()}
        documented = documented_update_commands((ROOT / AGENTS_DOC).read_text())
        offered = {harness.id for harness in catalog() if harness.offered}
        # The guide names the update command of every offered CLI but Codex,
        # whose observer keeps the qualified build instead of updating it, and
        # the Shell, which runs no CLI of its own.
        self.assertEqual(
            set(documented),
            offered - {"codex", SHELL},
            f"{AGENTS_DOC} names the update command of {sorted(documented)} but "
            f"the offered CLIs are {sorted(offered)}, Codex takes none and the "
            f"Shell runs no CLI",
        )
        for identifier, command in sorted(documented.items()):
            self.assertEqual(
                harnesses[identifier].update_command,
                command,
                f"{CATALOG_FILE} updateCommand and {AGENTS_DOC} disagree for "
                f"{identifier}: {harnesses[identifier].update_command} != {command}",
            )
        for harness in catalog():
            if harness.id in documented:
                continue
            self.assertEqual(
                harness.update_command,
                "",
                f"{CATALOG_FILE} entry {harness.id} runs the update command "
                f"{harness.update_command}, which {AGENTS_DOC} does not name",
            )

    def test_catalog_labels_match_the_display_names_the_ui_and_docs_use(self):
        harnesses = {harness.id: harness for harness in catalog()}
        offered = [harness for harness in catalog() if harness.offered]
        documented = documented_cli_names((ROOT / AGENTS_DOC).read_text())
        for harness in catalog():
            self.assertIn(
                harness.id,
                CATALOG_LABELS,
                f"{CATALOG_FILE} entry {harness.id} has no name in the table",
            )
            self.assertEqual(
                harness.label,
                CATALOG_LABELS[harness.id],
                f"{CATALOG_FILE} labels {harness.id} {harness.label}, but the "
                f"picker shows {CATALOG_LABELS[harness.id]}",
            )
        self.assertEqual(
            [harness.label for harness in offered],
            documented,
            f"{AGENTS_DOC} names the offered CLIs {documented} but {CATALOG_FILE} "
            f"labels them {[harness.label for harness in offered]}",
        )
        display_names = qml_display_names((ROOT / TRANSCRIPT_FILE).read_text())
        for identifier, name in sorted(display_names.items()):
            self.assertIn(
                identifier,
                harnesses,
                f"{TRANSCRIPT_FILE} gives {identifier} the display name {name}, "
                f"which {CATALOG_FILE} does not know",
            )
            self.assertEqual(
                harnesses[identifier].label,
                name,
                f"{CATALOG_FILE} label and {TRANSCRIPT_FILE} display name disagree "
                f"for {identifier}: {harnesses[identifier].label} != {name}",
            )

    def test_every_catalog_command_names_its_cli(self):
        # The gateway keys the installed programs by the CLI's command name and
        # looks them up by harness id, so every CLI's command is its id.
        for harness in catalog():
            if harness.adapter == SHELL:
                self.assertEqual(
                    harness.command,
                    "",
                    f"{CATALOG_FILE} entry {harness.id} is the Shell and runs "
                    f"{harness.command}, but it is the person's login shell",
                )
                continue
            self.assertEqual(
                harness.command,
                harness.id,
                f"{CATALOG_FILE} entry {harness.id} runs {harness.command}, but "
                f"the phone looks the program up by the harness id",
            )
        commands = [harness.command for harness in catalog() if harness.command]
        self.assertEqual(
            len(set(commands)),
            len(commands),
            f"{CATALOG_FILE} names the same program twice: {commands}",
        )

    def test_agy_resume_option_and_startup_arguments_match_the_documented_values(self):
        harnesses = {harness.id: harness for harness in catalog()}
        agy = harnesses["agy"]
        documented = documented_resume_option((ROOT / AGENTS_DOC).read_text(), "agy")
        self.assertEqual(
            agy.resume_option,
            documented,
            f"{CATALOG_FILE} agy resumeOption and {AGENTS_DOC} disagree: "
            f"{agy.resume_option} != {documented}",
        )
        defaults = default_arguments()
        self.assertEqual(
            defaults.get("agy", []),
            [],
            f"{CATALOG_FILE} defaultArguments gives agy {defaults.get('agy', [])}, "
            f"which {AGENTS_DOC} does not name",
        )
        # The restore check's tables cover every CLI that takes a resume option
        # or startup arguments, and no other.
        resumable = {harness.id for harness in catalog() if harness.resume_option}
        self.assertEqual(
            resumable,
            set(RESUME_OPTIONS) | {"agy"},
            f"{CATALOG_FILE} entries with a resume option are {sorted(resumable)} "
            f"but scripts/check_restore.py RESUME_OPTIONS covers "
            f"{sorted(RESUME_OPTIONS)}",
        )
        with_arguments = {
            identifier for identifier, arguments in defaults.items() if arguments
        }
        self.assertEqual(
            with_arguments,
            set(STARTUP_ARGUMENTS),
            f"{CATALOG_FILE} entries with startup arguments are "
            f"{sorted(with_arguments)} but scripts/check_restore.py "
            f"STARTUP_ARGUMENTS covers {sorted(STARTUP_ARGUMENTS)}",
        )

    def test_harness_ids_match_the_qml_marks_and_swift_accents(self):
        known = {harness.id for harness in catalog()}
        offered = {harness.id for harness in catalog() if harness.offered}
        marks = qml_mark_ids((ROOT / AGENT_MARK_FILE).read_text())
        accents = swift_accent_ids((ROOT / IOS_APP_FILE).read_text())
        display_names = qml_display_names((ROOT / TRANSCRIPT_FILE).read_text())
        self.assertEqual(
            set(marks) - known,
            set(),
            f"{AGENT_MARK_FILE} draws marks for {sorted(set(marks) - known)}, which "
            f"{CATALOG_FILE} does not know",
        )
        self.assertEqual(
            offered - set(marks),
            set(),
            f"{AGENT_MARK_FILE} has no mark for {sorted(offered - set(marks))}, "
            f"which the picker offers",
        )
        self.assertEqual(
            set(accents) - known,
            set(),
            f"{IOS_APP_FILE} tints {sorted(set(accents) - known)}, which "
            f"{CATALOG_FILE} does not know",
        )
        self.assertEqual(
            offered - set(accents),
            set(),
            f"{IOS_APP_FILE} has no accent for {sorted(offered - set(accents))}, "
            f"which the picker offers",
        )
        self.assertEqual(
            set(display_names) - known,
            set(),
            f"{TRANSCRIPT_FILE} names {sorted(set(display_names) - known)}, which "
            f"{CATALOG_FILE} does not know",
        )
