"""Check that every debug hook in the tree is listed in docs/debugging.md.

Replaces the hand-rolled sweep over the identifier prefix that drifts from
the code: this reads the environment switches, the CMake options, cache
variables and compile definitions, and the Qt logging categories out of the
source, then fails when the index does not document one of them, or documents
a hook the tree no longer has.

The scanner reads the source as code, not as text: it skips comments, it
tracks the calls a string literal sits in, and it knows the difference
between a name the process reads from its environment and a name that only
appears in a message. That is what lets it find a switch that reaches the
environment through a local helper, through a mapping the child process
inherits, or through a single-quoted Python key, and it lets it read Swift.

The stale check compares the index with the hooks the tree actually reads,
not with every identifier that appears anywhere in it, so a hook whose read
was deleted while its comment stayed behind is reported.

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
        ".swift",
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
# A logging category in the index, such as `lapis.test`. It carries no
# LAPIS_ prefix, so it needs its own shape. The last segment may not be a
# file extension or a bare number, because the index also names files such as
# `lapis.json` and `lapis.log.1`, and those are not categories.
DOTTED_IDENTIFIER_PATTERN = re.compile(
    r"`([a-z][A-Za-z0-9_]*(?:\.[A-Za-z][A-Za-z0-9_]*)+)`"
)
# A dotted name whose last segment is one of these is a file the index names,
# not a logging category.
FILE_SEGMENTS = frozenset(
    {
        "cmake",
        "cpp",
        "h",
        "hpp",
        "html",
        "js",
        "json",
        "jsonl",
        "log",
        "md",
        "mm",
        "py",
        "qml",
        "swift",
        "txt",
        "ts",
    }
)
# The comment syntax each language uses, so a name that only survives in a
# comment is not mistaken for a name the code still reads.
LINE_COMMENTS = {
    ".c": "//",
    ".cc": "//",
    ".cpp": "//",
    ".cxx": "//",
    ".h": "//",
    ".hh": "//",
    ".hpp": "//",
    ".m": "//",
    ".mm": "//",
    ".qml": "//",
    ".swift": "//",
    ".py": "#",
    ".cmake": "#",
}
BLOCK_COMMENT_SUFFIXES = frozenset(
    {".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".m", ".mm", ".swift"}
)
# The expressions that name the environment itself.
ENVIRONMENT_NAMESPACES = (
    "os.environ",
    "environ",
    "ProcessInfo.processInfo.environment",
    "NSProcessInfo.processInfo.environment",
)
# The calls that read or write one environment variable by name.
ENVIRONMENT_READERS = frozenset(
    {
        "environ.get",
        "getenv",
        "os.environ.get",
        "os.environ.setdefault",
        "os.getenv",
        "putenv",
        "qEnvironmentVariable",
        "qEnvironmentVariableIsEmpty",
        "qEnvironmentVariableIsSet",
        "qgetenv",
        "qputenv",
        "qunsetenv",
        "secure_getenv",
        "setenv",
        "unsetenv",
    }
)
ENVIRONMENT_READER_NAMES = frozenset(
    {
        "getenv",
        "putenv",
        "qEnvironmentVariable",
        "qEnvironmentVariableIsEmpty",
        "qEnvironmentVariableIsSet",
        "qgetenv",
        "qputenv",
        "qunsetenv",
        "secure_getenv",
        "setenv",
        "unsetenv",
    }
)
# The words a name carries when it holds the environment.
ENVIRONMENT_WORDS = frozenset({"env", "envs", "environ", "environment", "environments"})
# The methods that put an entry into a container.
CONTAINER_METHODS = frozenset({"insert", "setdefault", "update"})
ENVIRONMENT_SETTER_PATTERN = re.compile(r"^set.*environment$", re.IGNORECASE)
# The CMake vocabulary: an option, a cache variable, a compile definition and
# an environment variable read with ENV{}.
CMAKE_OPTION_PATTERN = re.compile(
    r"^[ \t]*option\s*\(\s*(LAPIS_[A-Z0-9_]+)", re.MULTILINE
)
CMAKE_CACHE_PATTERN = re.compile(
    r"^[ \t]*set\s*\(\s*(LAPIS_[A-Z0-9_]+)[^)]*\bCACHE\b", re.MULTILINE
)
CMAKE_PROPERTY_PATTERN = re.compile(r"set_property\s*\(\s*CACHE\s+(LAPIS_[A-Z0-9_]+)")
CMAKE_DEFINITION_PATTERN = re.compile(
    r"(?:target_|add_)?compile_definitions\s*\(([^)]*)\)", re.DOTALL
)
CMAKE_ENVIRONMENT_PATTERN = re.compile(r"ENV\{([A-Z][A-Z0-9_]*)\}")
# Q_LOGGING_CATEGORY takes a C++ identifier and then the runtime category
# string. A person writes that string into QT_LOGGING_RULES, so it is the
# string the index must carry; the identifier is unreachable from a rule.
LOGGING_CATEGORY_PATTERN = re.compile(
    r'Q_LOGGING_CATEGORY\s*\(\s*[A-Za-z_][A-Za-z0-9_]*\s*,\s*"([^"]+)"'
)
# A local name bound to the environment, so a later subscript names it.
BOUND_NAMESPACE_PATTERN = re.compile(
    r"\b([A-Za-z_][A-Za-z0-9_]*)\s*(?::[^=\n]+)?=\s*"
    r"(?:dict\s*\(\s*)?"
    r"(?:os\.environ|environ|ProcessInfo\.processInfo\.environment"
    r"|NSProcessInfo\.processInfo\.environment)\b"
)
# A reader called with a name it received, the shape a local helper takes.
READER_ARGUMENT_PATTERN = re.compile(
    r"(?:qEnvironmentVariable(?:IsSet|IsEmpty)?|qgetenv|qputenv|getenv"
    r"|secure_getenv|setenv|putenv|os\.getenv|os\.environ\.get|environ\.get)"
    r"\s*\(\s*(?P<argument>[A-Za-z_][A-Za-z0-9_]*)\s*[,)]"
)
# A local helper: a lambda or a function that takes the name it forwards.
HELPER_PATTERN = re.compile(
    r"(?P<lambda>[A-Za-z_][A-Za-z0-9_]*)\s*=\s*\["
    r"|(?P<function>[A-Za-z_][A-Za-z0-9_]*)\s*\((?P<parameters>[^)]*)\)"
    r"\s*(?:const\s*)?(?:->[^;{]*)?\{"
)
# The expression a subscript reaches into.
SUBSCRIPT_PATTERN = re.compile(
    r"([A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)*)\s*\[\s*$"
)
# The name a mapping is bound to, by assignment or by declaration.
OWNER_PATTERN = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*=\s*$")
DECLARED_OWNER_PATTERN = re.compile(r"([A-Za-z_][A-Za-z0-9_]*)\s*$")
KINDS = ("environment", "cmake", "definition", "logging")
# The kinds an operator has to find in the index.
DOCUMENTED_KINDS = ("environment", "cmake", "logging")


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


def read_string(text, index, pending):
    """The body of the string literal at an index, and the index after it."""
    length = len(text)
    if pending == "R":
        # A C++ raw string: the delimiter sits between the quote and the paren.
        opener = text.find("(", index + 1, index + 20)
        if opener > 0:
            delimiter = text[index + 1 : opener]
            terminator = ")" + delimiter + '"'
            close = text.find(terminator, opener + 1)
            if close < 0:
                return text[opener + 1 :], length
            return text[opener + 1 : close], close + len(terminator)
    quote = text[index]
    terminator = quote * 3 if text.startswith(quote * 3, index) else quote
    cursor = index + len(terminator)
    while cursor < length:
        if text[cursor] == "\\":
            cursor += 2
            continue
        if text.startswith(terminator, cursor):
            return text[index + len(terminator) : cursor], cursor + len(terminator)
        cursor += 1
    return text[index + len(terminator) :], length


def mapping_context(text, index, calls):
    """The mapping a brace group opens, and the call that holds it."""
    before = text[max(0, index - 200) : index]
    owner_match = OWNER_PATTERN.search(before)
    if owner_match is None:
        owner_match = DECLARED_OWNER_PATTERN.search(before)
    arguments = ""
    if calls:
        arguments = text[calls[-1][1] + 1 : index]
    return {
        "owner": owner_match.group(1) if owner_match else "",
        "callee": calls[-1][0] if calls else "",
        "arguments": arguments,
    }


def scan_literals(text, suffix):
    """Every string literal outside a comment, with the calls around it.

    The scanner keeps the stack of open calls and the stack of open mappings
    so that a literal can be judged by the position it sits in, not by the
    line it happens to share with another one.
    """
    comment = LINE_COMMENTS.get(suffix, "//")
    block_comments = suffix in BLOCK_COMMENT_SUFFIXES
    literals = []
    calls = []
    mappings = []
    index = 0
    length = len(text)
    pending = ""
    while index < length:
        char = text[index]
        if block_comments and text.startswith("/*", index):
            end = text.find("*/", index + 2)
            index = length if end < 0 else end + 2
            pending = ""
            continue
        if text.startswith(comment, index):
            end = text.find("\n", index)
            index = length if end < 0 else end
            pending = ""
            continue
        if char in "\"'":
            body, end = read_string(text, index, pending)
            literals.append(
                {
                    "body": body,
                    "start": index,
                    "end": end,
                    "calls": [list(call) for call in calls],
                    "mappings": list(mappings),
                }
            )
            index = end
            pending = ""
            continue
        if char.isalpha() or char == "_":
            start = index
            while index < length and (text[index].isalnum() or text[index] == "_"):
                index += 1
            name = text[start:index]
            pending = pending + name if pending.endswith(".") else name
            continue
        if char == ".":
            pending = pending + "." if pending else ""
            index += 1
            continue
        if char == "(":
            calls.append([pending, index, -1])
            pending = ""
            index += 1
            continue
        if char == ")":
            if calls:
                calls[-1][2] = index
                calls.pop()
            pending = ""
            index += 1
            continue
        if char == "{":
            mappings.append(mapping_context(text, index, calls))
            pending = ""
            index += 1
            continue
        if char == "}":
            if mappings:
                mappings.pop()
            pending = ""
            index += 1
            continue
        if char.isspace():
            index += 1
            continue
        pending = ""
        index += 1
    return literals


def whole_identifier(body):
    """The identifier a string literal holds, when it holds nothing else."""
    if IDENTIFIER_PATTERN.fullmatch(body):
        return body
    return None


def shell_identifier(body):
    """The identifier a shell expansion holds, when it holds nothing else."""
    if body.startswith("${") and body.endswith("}"):
        candidate = body[2:-1]
    elif body.startswith("$") and not body.startswith("$$"):
        candidate = body[1:]
    else:
        return None
    return whole_identifier(candidate)


def is_environment_name(name):
    """True when a name says it holds the environment."""
    if not name:
        return False
    words = re.findall(r"[A-Za-z]+|[0-9]+", name)
    return any(word.lower() in ENVIRONMENT_WORDS for word in words)


def is_environment_reader(callee):
    """True when a call reads or writes one environment variable by name."""
    if not callee:
        return False
    if callee in ENVIRONMENT_READERS:
        return True
    last = callee.rsplit(".", 1)[-1].rsplit("::", 1)[-1]
    return last in ENVIRONMENT_READER_NAMES


def is_environment_setter(callee):
    """True when a call hands the environment to a process."""
    if not callee:
        return False
    last = callee.rsplit(".", 1)[-1].rsplit("::", 1)[-1]
    return ENVIRONMENT_SETTER_PATTERN.match(last) is not None


def bound_namespaces(text):
    """The local names that hold the environment."""
    return {match.group(1) for match in BOUND_NAMESPACE_PATTERN.finditer(text)}


def local_environment_helpers(text):
    """The local helpers that forward a name they receive into the environment."""
    forwarded = {
        match.group("argument") for match in READER_ARGUMENT_PATTERN.finditer(text)
    }
    if not forwarded:
        return set()
    helpers = set()
    for match in HELPER_PATTERN.finditer(text):
        name = match.group("lambda") or match.group("function")
        if match.group("lambda"):
            found = re.match(r"\s*\][^()]*\(([^)]*)\)", text[match.end() :])
            parameters = found.group(1) if found else ""
        else:
            parameters = match.group("parameters") or ""
        for item in forwarded:
            if re.search(
                rf"(?<![A-Za-z0-9_]){re.escape(item)}(?![A-Za-z0-9_])", parameters
            ):
                helpers.add(name)
                break
    return helpers


def is_environment_mapping(mapping):
    """True when a mapping holds the environment of a process."""
    if is_environment_name(mapping["owner"]):
        return True
    receiver, _, method = mapping["callee"].rpartition(".")
    if method in CONTAINER_METHODS and is_environment_name(receiver):
        return True
    return any(
        namespace in mapping["arguments"] for namespace in ENVIRONMENT_NAMESPACES
    )


def argument_index(text, literal, call):
    """The position of a literal among one call's top-level arguments.

    Earlier string arguments are skipped so a comma inside one of them does
    not count as a separator.
    """
    # A call record is [callee, open_paren, closed_at].
    open_paren = call[1]
    index = 0
    depth = 0
    position = open_paren + 1
    while position < literal["start"]:
        char = text[position]
        if char in "\"'":
            _, position = read_string(text, position, "")
            continue
        if char in "([{":
            depth += 1
        elif char in ")]}":
            depth -= 1
        elif char == "," and depth == 0:
            index += 1
        position += 1
    return index


def is_environment_position(literal, text, namespaces, helpers):
    """True when a string literal names an environment variable."""
    before = text[max(0, literal["start"] - 200) : literal["start"]]
    after = text[literal["end"] : literal["end"] + 80]
    # Every call the literal sits in, innermost first.
    callees = [call[0] for call in literal["calls"]]
    # A reader takes the variable name as its first argument, so only that
    # position names a switch. The default in os.getenv("HOME", "X") is a
    # value, not a variable the process reads. The reader may be an outer
    # call, as in qEnvironmentVariable(QStringLiteral("NAME")), so every call
    # in the stack is checked against its own argument list.
    for call in literal["calls"]:
        if is_environment_reader(call[0]) and argument_index(text, literal, call) == 0:
            return True
    expression = SUBSCRIPT_PATTERN.search(before)
    if expression is not None:
        name = expression.group(1)
        if name in ENVIRONMENT_NAMESPACES or name in namespaces:
            return True
        if is_environment_name(name):
            return True
    for callee in callees:
        receiver, _, method = callee.rpartition(".")
        if method in CONTAINER_METHODS and is_environment_name(receiver):
            return True
        if is_environment_setter(callee):
            return True
        if callee in helpers:
            return True
    rest = after.lstrip()
    if rest.startswith("in "):
        target = rest[3:].lstrip()
        if any(target.startswith(namespace) for namespace in ENVIRONMENT_NAMESPACES):
            return True
    # A name inside a mapping that holds the environment names one, whether
    # the mapping spells it as a key or as an initializer pair.
    if any(is_environment_mapping(mapping) for mapping in literal["mappings"]):
        return True
    return False


def collect_environment(
    text, suffix, namespaces, helpers, found, path, root, line_offset, depth
):
    """The environment names a piece of source reads or writes."""
    for literal in scan_literals(text, suffix):
        identifier = whole_identifier(literal["body"])
        if identifier is None:
            identifier = shell_identifier(literal["body"])
        if identifier is not None and is_environment_position(
            literal, text, namespaces, helpers
        ):
            record(
                found,
                "environment",
                identifier,
                path,
                line_of(text, literal["start"]) + line_offset,
                root,
            )
        if depth <= 0:
            continue
        # A string that carries code carries the environment reads inside it.
        body = literal["body"]
        if "LAPIS_" not in body:
            continue
        collect_environment(
            body,
            suffix,
            bound_namespaces(body),
            local_environment_helpers(body),
            found,
            path,
            root,
            line_offset + text.count("\n", 0, literal["start"]),
            depth - 1,
        )


def environment_switches(text, path, root, found, suffix):
    """Names read from or written to the environment as environment switches."""
    collect_environment(
        text,
        suffix,
        bound_namespaces(text),
        local_environment_helpers(text),
        found,
        path,
        root,
        0,
        1,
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


def cmake_definitions(text, path, root, found):
    """The compile definitions the build sets."""
    for match in CMAKE_DEFINITION_PATTERN.finditer(text):
        for identifier in IDENTIFIER_PATTERN.findall(match.group(1)):
            record(
                found,
                "definition",
                identifier,
                path,
                line_of(text, match.start()),
                root,
            )


def cmake_environment(text, path, root, found):
    """The environment variables CMake reads with ENV{}."""
    for match in CMAKE_ENVIRONMENT_PATTERN.finditer(text):
        record(
            found,
            "environment",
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


def mask_comments(text, suffix):
    """Blank out comments while keeping every offset.

    A regex over the result then sees only what a compiler sees, so a
    commented-out read or declaration cannot keep an index entry alive.
    String bodies are left alone, because a comment marker inside a string is
    data.
    """
    comment = LINE_COMMENTS.get(suffix, "//")
    block_comments = suffix in BLOCK_COMMENT_SUFFIXES
    out = list(text)
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if char in "\"'":
            _, index = read_string(text, index, "")
            continue
        if block_comments and text.startswith("/*", index):
            end = text.find("*/", index + 2)
            stop = length if end < 0 else end + 2
            for position in range(index, stop):
                if out[position] != "\n":
                    out[position] = " "
            index = stop
            continue
        if text.startswith(comment, index):
            end = text.find("\n", index)
            end = length if end < 0 else end
            for position in range(index, end):
                out[position] = " "
            index = end
            continue
        index += 1
    return "".join(out)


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
            # CMake reads and definitions are matched by regex, so they see
            # the comment-masked text: a commented-out read must go stale.
            # A CMakeLists.txt has a .txt suffix, so name the comment marker
            # the file actually uses.
            code = mask_comments(text, ".cmake")
            cmake_variables(code, path, root, found)
            cmake_definitions(code, path, root, found)
            cmake_environment(code, path, root, found)
            continue
        environment_switches(text, path, root, found, path.suffix)
        logging_categories(mask_comments(text, path.suffix), path, root, found)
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
    for identifier in sorted(
        {name for kind, name in found if kind in DOCUMENTED_KINDS}
    ):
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
    # A logging category carries no LAPIS_ prefix, so the index names it as a
    # dotted identifier in backticks. Extract those independently of the
    # categories that still exist, or the last one removed never goes stale.
    documented = set(IDENTIFIER_PATTERN.findall(index))
    documented.update(
        name
        for name in DOTTED_IDENTIFIER_PATTERN.findall(index)
        if name.rsplit(".", 1)[-1] not in FILE_SEGMENTS
    )
    # A hook the tree reads, or a definition it compiles in, is still there.
    active = {name for _, name in found}
    stale = [
        {"identifier": identifier, "kind": "documented"}
        for identifier in sorted(documented - active)
    ]
    required_names = {entry["identifier"] for entry in required}
    # The index may name a hook the tree does not read as a switch, such as a
    # compile-time definition. Those are reported, never counted as active.
    unread = [
        {
            "identifier": identifier,
            "kinds": [kind for kind in KINDS if (kind, identifier) in found],
            "mentioned_in_tree": identifier in live,
        }
        for identifier in sorted(documented - required_names)
    ]
    other = [{"identifier": identifier} for identifier in sorted(live - active)]
    return {
        "schema": "lapis.debug-hooks/2",
        "document": DOCUMENT.as_posix(),
        "passed": not missing and not stale,
        "counts": {
            "required": len(required),
            "environment": sum(
                1 for entry in required if "environment" in entry["kinds"]
            ),
            "cmake": sum(1 for entry in required if "cmake" in entry["kinds"]),
            "logging": sum(1 for entry in required if "logging" in entry["kinds"]),
            "definitions": sum(1 for _, name in found if name not in required_names),
            "missing": len(missing),
            "stale": len(stale),
            "unread": len(unread),
            "live_names": len(live),
            "documented": len(documented),
        },
        "required": required,
        "missing": missing,
        "stale": stale,
        "unread": unread,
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
            f"FAIL stale hook {entry['identifier']}: the tree no longer reads it",
            flush=True,
        )
    for entry in result["unread"]:
        kinds = ", ".join(entry["kinds"]) if entry["kinds"] else "nothing"
        print(
            f"note documented but not read: {entry['identifier']} ({kinds})",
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
