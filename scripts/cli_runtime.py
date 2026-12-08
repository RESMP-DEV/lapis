"""Runtime environment and wait policy for the CLI launch check."""

from __future__ import annotations

import os
from pathlib import Path

WAIT = 5
SANITIZER_WAIT = 45


def default_shell() -> str:
    """Mirror the session service: $SHELL, then the account's login shell.

    The service resolves the shell when environment lacks SHELL, so this must
    agree with it or the launch fingerprints differ and attachment is rejected.
    """
    configured = os.environ.get("SHELL")
    if configured:
        return configured
    try:
        import pwd

        return pwd.getpwuid(os.getuid()).pw_shell or "/bin/sh"
    except (ImportError, KeyError, OSError):
        return "/bin/sh"


def wait_budget(build_dir) -> int:
    """5 s per step, or 45 s for an instrumented build.

    The ASan backpressure case measured 27.9 s against 4.5 s uninstrumented,
    so instrumented builds get 45 s, 1.6x that run. LAPIS_SANITIZER overrides
    the build's CMake cache for out-of-tree runs.
    """
    sanitizer = os.environ.get("LAPIS_SANITIZER", "")
    if not sanitizer:
        try:
            cache = (Path(build_dir) / "CMakeCache.txt").read_text(errors="replace")
        except OSError:
            cache = ""
        sanitizer = next(
            (
                line.split("=", 1)[1].strip()
                for line in cache.splitlines()
                if line.startswith("LAPIS_SANITIZER:")
            ),
            "",
        )
    return SANITIZER_WAIT if sanitizer and sanitizer != "none" else WAIT
