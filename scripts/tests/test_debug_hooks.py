"""Unit coverage for the debug hook index check."""

import contextlib
import io
import json
import shutil
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_debug_hooks as hooks

# The names are built here so this module holds no identifier of its own: the
# check reads the whole tree, and a fixture name written out in full would
# look like a hook of the repository.
PREFIX = "LAP" + "IS_"
SWITCH = PREFIX + "TEST_SWITCH"
OPTION = PREFIX + "TEST_OPTION"
CACHE = PREFIX + "TEST_CACHE"
CONSTANT = PREFIX + "TEST_CONSTANT"
DEFINITION = PREFIX + "TEST_DEFINITION"
CATEGORY = "lapis.test"
# The scanner reads string bodies as code, so a fixture that spells a
# declaration out in full would look like a real hook of this repository.
# Build the call the way PREFIX is built.
CATEGORY_CALL = "Q_LOGGING_" + "CATEGORY"
# The switches the review found missing, spelled so this module holds no
# identifier of its own.
HISTORY_SESSION_BYTES = PREFIX + "HISTORY_SESSION_BYTES"
HISTORY_GLOBAL_BYTES = PREFIX + "HISTORY_GLOBAL_BYTES"
CHART_PALETTE = PREFIX + "CHART_PALETTE"
FIXTURE_CWD = PREFIX + "FIXTURE_CWD"
HOST = PREFIX + "HOST"
ECHO_ID = PREFIX + "ECHO_ID"


def build_tree(files):
    """Write a fixture tree and return its root."""
    root = Path(tempfile.mkdtemp(prefix="lapis-debug-hooks-"))
    for name, content in files.items():
        path = root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
    return root


class FixtureTreeTest(unittest.TestCase):
    def tree(self, files):
        root = build_tree(files)
        self.addCleanup(shutil.rmtree, root, ignore_errors=True)
        return root


class ExtractionTests(FixtureTreeTest):
    def test_reads_an_environment_switch_from_a_cpp_call(self):
        root = self.tree(
            {
                "src/main.cpp": f'const auto value = qEnvironmentVariable("{SWITCH}");\n',
                "docs/debugging.md": "",
            }
        )
        found, live = hooks.collect_hooks(root)
        self.assertIn(("environment", SWITCH), found)
        self.assertEqual(found[("environment", SWITCH)], {"src/main.cpp:1"})
        self.assertIn(SWITCH, live)

    def test_reads_an_environment_switch_from_a_python_mapping(self):
        root = self.tree(
            {
                "src/relay.py": f'value = os.environ.get("{SWITCH}")\n',
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("environment", SWITCH), found)

    def test_reads_a_cmake_option_and_a_cache_variable(self):
        root = self.tree(
            {
                "CMakeLists.txt": f'option({OPTION} "An option" OFF)\n',
                "cmake/Options.cmake": f'set({CACHE} "" CACHE PATH "A path")\n',
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("cmake", OPTION), found)
        self.assertIn(("cmake", CACHE), found)

    def test_reads_a_qt_logging_category(self):
        root = self.tree(
            {
                "src/main.cpp": f'{CATEGORY_CALL}(testLog, "{CATEGORY}")\n',
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("logging", CATEGORY), found)

    def test_ignores_the_default_argument_of_an_environment_reader(self):
        # os.getenv("HOME", "X") reads HOME; the second literal is a value,
        # not a variable the process reads, so it must not need an index row.
        root = self.tree(
            {
                "src/relay.py": f'value = os.getenv("HOME", "{SWITCH}")\n',
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertNotIn(("environment", SWITCH), found)

    def test_ignores_a_commented_out_cmake_environment_read(self):
        # A retired read left behind as a comment must go stale, not survive.
        root = self.tree(
            {
                "CMakeLists.txt": f"# if(DEFINED ENV{{{SWITCH}}})\n",
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertNotIn(("environment", SWITCH), found)

    def test_ignores_a_commented_out_logging_category(self):
        root = self.tree(
            {
                "src/main.cpp": f'// {CATEGORY_CALL}(testLog, "{CATEGORY}")\n',
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertNotIn(("logging", CATEGORY), found)

    def test_a_removed_logging_category_is_stale(self):
        # A category carries no LAPIS_ prefix, so the index names it as a
        # dotted identifier. Removing its last declaration must go stale.
        root = self.tree(
            {
                "src/main.cpp": "",
                "docs/debugging.md": f"The `{CATEGORY}` category.\n",
            }
        )
        result = hooks.check(root)
        self.assertEqual(
            result["stale"], [{"identifier": CATEGORY, "kind": "documented"}]
        )

    def test_ignores_a_compile_time_constant_passed_to_a_call(self):
        # The name is a value the build fixed, not a name in the environment.
        root = self.tree(
            {
                "src/main.cpp": f'qputenv("QT_VULKAN_LIB", {CONSTANT});\n',
                "docs/debugging.md": "",
            }
        )
        found, live = hooks.collect_hooks(root)
        self.assertNotIn(("environment", CONSTANT), found)
        self.assertIn(CONSTANT, live)

    def test_ignores_names_outside_the_prefix(self):
        root = self.tree(
            {
                "src/main.cpp": 'const auto value = qEnvironmentVariable("OTHER_SWITCH");\n',
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertFalse([key for key in found if key[1] == "OTHER_SWITCH"])

    def test_the_index_itself_is_not_read_as_a_hook(self):
        root = self.tree(
            {
                "src/main.cpp": f'const auto value = qEnvironmentVariable("{SWITCH}");\n',
                "docs/debugging.md": f"# Debugging\n\n`{SWITCH}` is documented here.\n",
            }
        )
        found, live = hooks.collect_hooks(root)
        self.assertEqual(
            [key for key in found if key[1] == SWITCH], [("environment", SWITCH)]
        )


class SwitchShapeTests(FixtureTreeTest):
    """The shapes a switch reaches the environment through."""

    def test_reads_a_switch_that_reaches_the_environment_through_a_helper(self):
        # The helper forwards the name it is given into the environment, so
        # the literal at the call site is the switch.
        root = self.tree(
            {
                "src/main.cpp": (
                    "static quint64 read_limit(const char* name, quint64 fallback) {\n"
                    "    const auto value = qEnvironmentVariable(name);\n"
                    "    return value.isEmpty() ? fallback : value.toULongLong();\n"
                    "}\n"
                    f'const auto bytes = read_limit("{SWITCH}", 1024);\n'
                ),
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("environment", SWITCH), found)
        self.assertEqual(found[("environment", SWITCH)], {"src/main.cpp:5"})

    def test_reads_a_single_quoted_python_key(self):
        root = self.tree(
            {
                "src/relay.py": f"nonce = os.environ.get('{SWITCH}', '')\n",
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("environment", SWITCH), found)
        self.assertEqual(found[("environment", SWITCH)], {"src/relay.py:1"})

    def test_reads_a_switch_written_into_an_environment_container(self):
        root = self.tree(
            {
                "src/main.cpp": (
                    "QHash<QString, QString> environment;\n"
                    f'environment.insert(QStringLiteral("{SWITCH}"), value);\n'
                ),
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("environment", SWITCH), found)

    def test_reads_a_switch_handed_to_a_process_environment(self):
        root = self.tree(
            {
                "src/main.cpp": (
                    "process.setEnvironment(environment, "
                    f'QStringLiteral("{SWITCH}"));\n'
                ),
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("environment", SWITCH), found)

    def test_reads_a_switch_from_a_child_environment_mapping(self):
        root = self.tree(
            {
                "src/relay.py": (
                    f'environment = dict(os.environ)\nenvironment["{SWITCH}"] = "1"\n'
                ),
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("environment", SWITCH), found)

    def test_reads_a_switch_from_a_swift_source(self):
        self.assertIn(".swift", hooks.SOURCE_SUFFIXES)
        root = self.tree(
            {
                "ios/Tests.swift": (
                    "let environment = ProcessInfo.processInfo.environment\n"
                    f'let host = environment["{SWITCH}"] ?? ""\n'
                ),
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("environment", SWITCH), found)
        self.assertEqual(found[("environment", SWITCH)], {"ios/Tests.swift:2"})

    def test_a_name_that_only_survives_in_a_comment_is_not_read(self):
        root = self.tree(
            {
                "src/main.cpp": (
                    f"// The switch {SWITCH} used to be read here.\n"
                    "int main() { return 0; }\n"
                ),
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertNotIn(("environment", SWITCH), found)
        self.assertIn(SWITCH, hooks.collect_hooks(root)[1])

    def test_a_name_in_a_mapping_that_is_not_an_environment_is_not_read(self):
        # The same shape as an environment mapping, but the mapping holds the
        # values of an Info.plist, not the environment.
        root = self.tree(
            {
                "src/install.py": (f'values = {{\n    "{SWITCH}": "",\n}}\n'),
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertNotIn(("environment", SWITCH), found)


class PassCaseTests(FixtureTreeTest):
    def test_a_documented_hook_passes(self):
        root = self.tree(
            {
                "src/main.cpp": f'const auto value = qEnvironmentVariable("{SWITCH}");\n',
                "docs/debugging.md": f"# Debugging\n\n`{SWITCH}` is set by the test.\n",
            }
        )
        result = hooks.check(root)
        self.assertTrue(result["passed"], result)
        self.assertEqual(result["missing"], [])
        self.assertEqual(result["stale"], [])
        self.assertEqual(result["counts"]["required"], 1)

    def test_the_command_exits_zero_when_the_index_matches(self):
        root = self.tree(
            {
                "src/main.cpp": f'const auto value = qEnvironmentVariable("{SWITCH}");\n',
                "docs/debugging.md": f"# Debugging\n\n`{SWITCH}` is set by the test.\n",
            }
        )
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(hooks.main(["--root", str(root)]), 0)


class FailureCaseTests(FixtureTreeTest):
    def test_an_undocumented_hook_fails(self):
        root = self.tree(
            {
                "src/main.cpp": f'const auto value = qEnvironmentVariable("{SWITCH}");\n',
                "docs/debugging.md": "# Debugging\n\nNothing here yet.\n",
            }
        )
        result = hooks.check(root)
        self.assertFalse(result["passed"])
        self.assertEqual([entry["identifier"] for entry in result["missing"]], [SWITCH])
        self.assertEqual(result["stale"], [])

    def test_an_undocumented_hook_exits_one(self):
        root = self.tree(
            {
                "src/main.cpp": f'const auto value = qEnvironmentVariable("{SWITCH}");\n',
                "docs/debugging.md": "# Debugging\n\nNothing here yet.\n",
            }
        )
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(hooks.main(["--root", str(root)]), 1)

    def test_a_documented_hook_that_is_gone_fails(self):
        root = self.tree(
            {
                "src/main.cpp": 'const auto value = qEnvironmentVariable("OTHER_SWITCH");\n',
                "docs/debugging.md": f"# Debugging\n\n`{SWITCH}` was removed.\n",
            }
        )
        result = hooks.check(root)
        self.assertFalse(result["passed"])
        self.assertEqual([entry["identifier"] for entry in result["stale"]], [SWITCH])
        self.assertEqual(result["missing"], [])


class StaleCheckTests(FixtureTreeTest):
    def test_a_deleted_read_with_a_remaining_comment_is_stale(self):
        # The read is gone and only the comment stayed: the index names a hook
        # the tree no longer has.
        root = self.tree(
            {
                "src/main.cpp": (
                    f"// The switch {SWITCH} is read here.\n"
                    "int main() { return 0; }\n"
                ),
                "docs/debugging.md": f"# Debugging\n\n`{SWITCH}` is documented.\n",
            }
        )
        result = hooks.check(root)
        self.assertFalse(result["passed"])
        self.assertEqual([entry["identifier"] for entry in result["stale"]], [SWITCH])
        self.assertEqual([entry["identifier"] for entry in result["missing"]], [])

    def test_a_read_hook_is_not_stale(self):
        root = self.tree(
            {
                "src/main.cpp": f'const auto value = qEnvironmentVariable("{SWITCH}");\n',
                "docs/debugging.md": f"# Debugging\n\n`{SWITCH}` is documented.\n",
            }
        )
        result = hooks.check(root)
        self.assertTrue(result["passed"], result)
        self.assertEqual(result["stale"], [])

    def test_a_documented_definition_is_reported_as_unread_not_as_stale(self):
        # The index names a compile-time definition: the tree still has it,
        # but nothing reads it as a switch, so it is reported and not counted.
        root = self.tree(
            {
                "CMakeLists.txt": (
                    f"target_compile_definitions(app PRIVATE {DEFINITION})\n"
                ),
                "docs/debugging.md": f"# Debugging\n\n`{DEFINITION}` is a definition.\n",
            }
        )
        result = hooks.check(root)
        self.assertTrue(result["passed"], result)
        self.assertEqual(result["missing"], [])
        self.assertEqual(result["stale"], [])
        self.assertEqual(
            [entry["identifier"] for entry in result["unread"]], [DEFINITION]
        )
        self.assertEqual(result["unread"][0]["kinds"], ["definition"])


class EdgeCaseTests(FixtureTreeTest):
    def test_a_longer_name_does_not_document_a_shorter_one(self):
        # The prefix matches on whole names: documenting the longer one says
        # nothing about the shorter one it starts with.
        longer = PREFIX + "TEST_OPTION_EXTRA"
        root = self.tree(
            {
                "CMakeLists.txt": f'option({OPTION} "An option" OFF)\n',
                "docs/debugging.md": f"# Debugging\n\n`{longer}` is set by the test.\n",
            }
        )
        result = hooks.check(root)
        self.assertFalse(result["passed"])
        self.assertEqual([entry["identifier"] for entry in result["missing"]], [OPTION])
        self.assertEqual([entry["identifier"] for entry in result["stale"]], [longer])

    def test_a_missing_index_is_an_error(self):
        root = self.tree({"src/main.cpp": "int main() { return 0; }\n"})
        errors = io.StringIO()
        with contextlib.redirect_stderr(errors):
            self.assertEqual(hooks.main(["--root", str(root)]), 2)
        self.assertIn("Missing debug hook index", errors.getvalue())

    def test_json_output_carries_the_schema_and_the_counts(self):
        root = self.tree(
            {
                "src/main.cpp": f'const auto value = qEnvironmentVariable("{SWITCH}");\n',
                "docs/debugging.md": f"# Debugging\n\n`{SWITCH}` is set by the test.\n",
            }
        )
        output = io.StringIO()
        with contextlib.redirect_stdout(output):
            self.assertEqual(hooks.main(["--root", str(root), "--json"]), 0)
        payload = json.loads(output.getvalue())
        self.assertEqual(payload["schema"], "lapis.debug-hooks/2")
        self.assertTrue(payload["passed"])
        self.assertEqual(payload["document"], "docs/debugging.md")
        self.assertEqual(payload["counts"]["environment"], 1)
        self.assertEqual(payload["counts"]["required"], 1)
        self.assertEqual(
            [entry["identifier"] for entry in payload["required"]], [SWITCH]
        )

    def test_the_repository_index_matches_the_repository(self):
        # The real tree, the real index: the check that `just quality` runs.
        result = hooks.check(hooks.ROOT)
        self.assertTrue(result["passed"], result)
        self.assertEqual(result["missing"], [])
        self.assertEqual(result["stale"], [])

    def test_the_repository_index_covers_the_switches_the_review_found(self):
        # The real tree: the switches that the review found missing have to
        # be among the hooks the index has to carry.
        result = hooks.check(hooks.ROOT)
        self.assertGreater(result["counts"]["required"], 32)
        required = {entry["identifier"] for entry in result["required"]}
        for name in (
            HISTORY_SESSION_BYTES,
            HISTORY_GLOBAL_BYTES,
            CHART_PALETTE,
            FIXTURE_CWD,
            HOST,
            ECHO_ID,
        ):
            self.assertIn(name, required)


if __name__ == "__main__":
    unittest.main()
