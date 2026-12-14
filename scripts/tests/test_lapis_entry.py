"""The launcher's reading of a folder named before ``--`` (the outside-in entry).

A word before ``--`` used to be a program's for the launcher, so the launch went
to the private qualification socket; the desktop now reads it as the folder to
open in the workspace, unless an agent mode or a qualification names a program.
"""

import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_lapis  # noqa: E402


class FolderLaunchTests(unittest.TestCase):
    # The launcher's fixture, without running its tests a second time.
    setUp = test_lapis.LauncherTests.setUp
    launch = test_lapis.LauncherTests.launch

    def test_a_folder_before_the_delimiter_opens_the_workspace(self):
        cases = [
            ["."],
            ["some-folder"],
            ["--screen", "built-in", "some-folder"],
            ["--screen=built-in", "some-folder"],
            ["--compact", "."],
        ]
        for arguments in cases:
            with self.subTest(arguments=arguments):
                _, run = self.launch(arguments)

                command = run.call_args.args[0]
                self.assertNotIn("--socket", command)
                self.assertEqual(command[-len(arguments) :], arguments)
        self.assertFalse(self.runtime.exists())

    def test_each_agent_mode_is_an_explicit_session(self):
        for flag in ("--codex", "--claude", "--shell"):
            with self.subTest(flag=flag):
                _, run = self.launch([flag])

                command = run.call_args.args[0]
                self.assertIn("--socket", command)
                self.assertIn(str(self.runtime / "desktop-v6.sock"), command)


if __name__ == "__main__":
    unittest.main()
