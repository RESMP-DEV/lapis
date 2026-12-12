"""Behavioral boundaries for Claude's live qualification harness."""

import asyncio
import json
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest.mock import AsyncMock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import check_claude_hooks
from check_cli_launch import CheckError
from check_claude_hooks import SUPPORTED_VERSION, main, stable_notice, terminal_notice
from probe_claude_failure_hooks import SUPPORTED_VERSION as FAILURE_SUPPORTED_VERSION


class FakeModelLifetimeTests(unittest.TestCase):
    """The scripted model must not outlive the probe's own bound."""

    def test_router_endpoint_starts_no_model_process(self):
        args = types.SimpleNamespace(fake_model=False)

        async def enter():
            async with check_claude_hooks.model_endpoint(args) as url:
                return url

        self.assertEqual(asyncio.run(enter()), check_claude_hooks.ROUTER_URL)

    def test_teardown_stops_waiting_after_kill(self):
        class Stubborn:
            def __init__(self):
                self.terminated = 0
                self.killed = 0

            def terminate(self):
                self.terminated += 1

            def kill(self):
                self.killed += 1

            def wait(self, timeout=None):
                raise check_claude_hooks.subprocess.TimeoutExpired("stubborn", timeout)

        stubborn = Stubborn()
        with self.assertRaises(RuntimeError):
            check_claude_hooks.stop_fake_model(stubborn)
        self.assertEqual(stubborn.terminated, 1)
        self.assertEqual(stubborn.killed, 1)

    def test_teardown_is_a_plain_call_that_returns_nothing(self):
        class Obedient:
            terminated = 0

            def terminate(self):
                self.terminated += 1

            def kill(self):
                raise AssertionError("an obedient model is never killed")

            def wait(self, timeout=None):
                return 0

        model = Obedient()
        self.assertIsNone(check_claude_hooks.stop_fake_model(model))
        self.assertEqual(model.terminated, 1)

    def test_missing_claude_path_fails_through_the_parser(self):
        with self.assertRaises(SystemExit) as stopped:
            main(["--claude", "/nonexistent/claude"])
        self.assertEqual(stopped.exception.code, 2)


class NoticeTests(unittest.TestCase):
    def request(self):
        return {
            "id": "r",
            "epoch": 1,
            "revision": 2,
            "submitted": False,
            "choices": [],
            "details": {
                "adapter": "claude-code",
                "responseLocation": "terminal",
                "observationOnly": True,
                "toolName": "Bash",
            },
        }

    def test_requires_terminal_only_metadata_without_private_content(self):
        terminal_notice(self.request(), "Bash")
        for update in (
            {"choices": ["allow"]},
            {"submitted": True},
            {"details": {**self.request()["details"], "toolInput": {}}},
        ):
            with self.subTest(update=update), self.assertRaises(CheckError):
                terminal_notice({**self.request(), **update}, "Bash")

    def test_missing_notice_reports_observation_loss(self):
        with self.assertRaisesRegex(CheckError, "Pending notice disappeared"):
            stable_notice(self.request(), None)

    def test_reconnection_preserves_exact_request_token(self):
        before = self.request()
        stable_notice(before, before.copy())
        for field in ("epoch", "revision", "id", "submitted"):
            with self.subTest(field=field), self.assertRaises(CheckError):
                stable_notice(before, {**before, field: "changed"})


class EntryPointTests(unittest.TestCase):
    def test_live_and_failure_probes_pin_the_same_claude_version(self):
        self.assertEqual(SUPPORTED_VERSION, FAILURE_SUPPORTED_VERSION)

    def test_main_runs_event_loop_and_does_not_launder_failures(self):
        for failure in (
            None,
            TimeoutError("fixture timed out"),
            RuntimeError("cleanup failed"),
        ):
            with (
                self.subTest(failure=failure),
                tempfile.TemporaryDirectory() as temporary,
            ):
                output = Path(temporary) / "receipt.json"
                fixture = AsyncMock(side_effect=failure)
                with (
                    patch("check_claude_hooks.exercise", fixture),
                    patch("builtins.print"),
                ):
                    result = main(["--output", str(output)])
                fixture.assert_awaited_once()
                receipt = json.loads(output.read_text())
                self.assertEqual(result, int(failure is not None))
                self.assertEqual(receipt["passed"], failure is None)

    def test_main_does_not_launder_keyboard_interrupt(self):
        with tempfile.TemporaryDirectory() as temporary:
            output = Path(temporary) / "receipt.json"
            output.write_text('{"passed": true, "stale": true}')
            fixture = AsyncMock(side_effect=KeyboardInterrupt)
            with (
                patch("check_claude_hooks.exercise", fixture),
                patch("builtins.print"),
                self.assertRaises(KeyboardInterrupt),
            ):
                main(["--output", str(output)])
            fixture.assert_awaited_once()
            self.assertFalse(output.exists())
