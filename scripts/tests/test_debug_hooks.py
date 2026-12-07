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
CATEGORY = "lapis.test"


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
                "src/main.cpp": f'Q_LOGGING_CATEGORY({CATEGORY}, "lapis")\n',
                "docs/debugging.md": "",
            }
        )
        found, _ = hooks.collect_hooks(root)
        self.assertIn(("logging", CATEGORY), found)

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
        self.assertEqual(payload["schema"], "lapis.debug-hooks/1")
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


if __name__ == "__main__":
    unittest.main()
