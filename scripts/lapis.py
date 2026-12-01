"""One-command entry points for lapis; resolves the build environment itself.

Every `just` recipe and documented command goes through here so contributors do
not export LAPIS_GHOSTTY_PREFIX, locate Qt, or remember desktop binary paths by
hand. Configuration stays in one place:

    python3 scripts/lapis.py <command> [arguments]

Run `python3 scripts/lapis.py` with no arguments to list the commands.
"""

import argparse
import json
import os
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DESKTOP_BUILD = ROOT / "build" / "desktop"
GHOSTTY_RUNS = ROOT / "build" / "terminal-probe" / "reproduce" / "ghostty" / "runs"
RUNTIME_DIR = ROOT / "runtime"
DEFAULT_SOCKET = RUNTIME_DIR / "desktop-v6.sock"
# This must mirror every value-taking desktop option declared by add_options()
# in apps/desktop/src/main.cpp. Qt owns the parser; there is no shared manifest.
VALUE_OPTIONS = frozenset(
    {
        "--capture",
        "--capture-delay",
        "--cwd",
        "--qml",
        "--scenario",
        "--screen",
        "--socket",
        "--trace",
    }
)
LAVAPIPE_ICDS = (
    Path("/usr/share/vulkan/icd.d/lvp_icd.json"),
    Path("/usr/share/vulkan/icd.d/lvp_icd.x86_64.json"),
)
VULKAN_HEADER_CANDIDATES = (
    Path("/opt/homebrew/opt/vulkan-headers/include/vulkan/vulkan.h"),
    Path("/opt/homebrew/include/vulkan/vulkan.h"),
    Path("/usr/local/include/vulkan/vulkan.h"),
    Path("/usr/include/vulkan/vulkan.h"),
)
VULKAN_LOADER_CANDIDATES = (
    Path("/opt/homebrew/opt/vulkan-loader/lib/libvulkan.1.dylib"),
    Path("/opt/homebrew/lib/libvulkan.1.dylib"),
    Path("/usr/local/lib/libvulkan.1.dylib"),
    Path("/usr/lib/x86_64-linux-gnu/libvulkan.so.1"),
    Path("/usr/lib/aarch64-linux-gnu/libvulkan.so.1"),
    Path("/usr/lib/libvulkan.so.1"),
    Path("/usr/local/lib/libvulkan.so.1"),
)
MOLTENVK_CANDIDATES = (
    Path("/opt/homebrew/opt/molten-vk/include/MoltenVK/mvk_vulkan.h"),
    Path("/opt/homebrew/include/MoltenVK/mvk_vulkan.h"),
    Path("/opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib"),
    Path("/opt/homebrew/lib/libMoltenVK.dylib"),
)


def desktop_binary_path():
    """CMake emits a macOS bundle and a plain executable on Linux."""
    directory = DESKTOP_BUILD / "apps" / "desktop"
    if sys.platform == "darwin":
        directory /= "lapis_desktop.app/Contents/MacOS"
    return directory / "lapis_desktop"


def default_screen():
    """Normal launch leaves display placement to the OS and saved geometry."""
    return ""


class SetupError(RuntimeError):
    """A missing dependency that the contributor must install or bootstrap."""


def _run(command, *, check=True, **kwargs):
    """Run a command from the repository root, echoing it for copy/paste."""
    printable = " ".join(str(part) for part in command)
    print(f"$ {printable}", flush=True)
    return subprocess.run(
        [str(part) for part in command], cwd=ROOT, check=check, **kwargs
    )


def valid_ghostty_prefix(candidate):
    """Match CMake's installed artifacts and successful pinned-source receipt."""
    try:
        receipt = json.loads((candidate.parent / "reports/receipt.json").read_text())
        sources = json.loads(
            (ROOT / "tools/terminal_probe/ghostty/sources.json").read_text()
        )
        return (
            (candidate / "include/ghostty/vt.h").is_file()
            and (candidate / "lib/libghostty-vt.a").is_file()
            and receipt.get("engine") == "ghostty"
            and receipt.get("passed") is True
            and receipt.get("sources") == sources
        )
    except (OSError, ValueError, AttributeError):
        return False


def shared_checkout_root():
    """Resolve a linked worktree's primary checkout without assuming a host path."""
    try:
        common = Path(
            subprocess.run(
                ["git", "rev-parse", "--path-format=absolute", "--git-common-dir"],
                cwd=ROOT,
                capture_output=True,
                text=True,
                timeout=5,
                check=True,
            ).stdout.strip()
        ).resolve()
    except (OSError, subprocess.SubprocessError):
        return ROOT
    return common.parent if common.name == ".git" else ROOT


def ghostty_prefix():
    """Return the newest successful pinned build, or explain how to create one."""
    configured = os.environ.get("LAPIS_GHOSTTY_PREFIX")
    if configured:
        candidate = Path(configured).resolve()
        if not valid_ghostty_prefix(candidate):
            raise SetupError(
                f"Invalid LAPIS_GHOSTTY_PREFIX: {candidate} "
                "(missing artifacts or an invalid receipt)\n"
                "Unset LAPIS_GHOSTTY_PREFIX or repoint it at a successful "
                "pinned build"
            )
        return candidate
    shared_runs = shared_checkout_root() / "build/terminal-probe/reproduce/ghostty/runs"
    prefixes = []
    for runs in dict.fromkeys((GHOSTTY_RUNS, shared_runs)):
        if runs.is_dir():
            prefixes.extend(
                run / "prefix"
                for run in runs.iterdir()
                if valid_ghostty_prefix(run / "prefix")
            )
    if prefixes:
        return max(
            prefixes,
            key=lambda prefix: (
                (prefix.parent / "reports/receipt.json").stat().st_mtime_ns,
                str(prefix),
            ),
        )
    raise SetupError(
        "Ghostty VT is not bootstrapped.\n"
        "Build the pinned dependency once with: python3 scripts/lapis.py bootstrap"
    )


def environment():
    """Environment overrides required by CMake and the desktop app."""
    screen = os.environ.get("LAPIS_SCREEN", default_screen())
    overrides = {
        **llvm_environment(),
        "LAPIS_GHOSTTY_PREFIX": str(ghostty_prefix()),
        "LAPIS_SCREEN": screen,
    }
    prefix = local_qt_prefix()
    if prefix is not None:
        prefixes = os.environ.get("CMAKE_PREFIX_PATH", "").split(os.pathsep)
        prefixes = [value for value in prefixes if value]
        if str(prefix) not in prefixes:
            prefixes.append(str(prefix))
        overrides["CMAKE_PREFIX_PATH"] = os.pathsep.join(prefixes)
    return overrides


def llvm_environment():
    """Use the complete Linux LLVM bundle unless the caller selected another."""
    if sys.platform != "linux" or "LAPIS_LLVM_BIN" in os.environ:
        return {}
    directory = Path("/usr/lib/llvm-22/bin")
    if all(
        (directory / name).is_file() and os.access(directory / name, os.X_OK)
        for name in ("clang++", "clangd", "clang-format", "clang-tidy")
    ):
        return {"LAPIS_LLVM_BIN": str(directory)}
    return {}


def local_qt_prefix():
    """Find the project-local pinned Qt SDK without changing shell settings."""
    if sys.platform == "linux":
        prefixes = (ROOT / "build/deps/qt/6.11.2/gcc_64",)
    else:
        primary = shared_checkout_root()
        prefixes = (ROOT / "build/release/qt", primary / "build/release/qt")
    for prefix in prefixes:
        if (prefix / "lib/cmake/Qt6/Qt6Config.cmake").is_file():
            return prefix
    return None


def qt_qmake():
    """Query explicit SDKs first, then the local SDK and PATH tools."""
    prefixes = [
        Path(value)
        for value in os.environ.get("CMAKE_PREFIX_PATH", "").split(os.pathsep)
        if value
    ]
    local = local_qt_prefix()
    if local is not None:
        prefixes.append(local)
    for prefix in prefixes:
        qmake = prefix / "bin/qmake"
        if qmake.is_file() and os.access(qmake, os.X_OK):
            return str(qmake)
    if sys.platform == "linux":
        return shutil.which("qmake6") or shutil.which("qmake")
    return shutil.which("qmake")


QT_CANONICAL_BUILD = "python3 scripts/package_macos.py qt"
QT_SUMMARY_FILES = (
    "config_qtbase.summary",
    "lib/cmake/Qt6/config_qtbase.summary",
    "config.summary",
    "lib/cmake/Qt6/config.summary",
)
QT_GUI_BINARIES = (
    "lib/QtGui.framework/Versions/A/QtGui",
    "lib/QtGui.framework/QtGui",
    "lib/Qt6Gui.framework/Versions/A/Qt6Gui",
    "lib/Qt6Gui.framework/Qt6Gui",
    "lib/libQt6Gui.dylib",
    "lib/libQtGui.dylib",
    "lib/libQt6Gui.so",
    "lib64/libQt6Gui.so",
)
QT_VULKAN_SYMBOLS = (
    b"QVulkanInstance",
    b"QVulkanWindow",
    b"QVulkanFunctions",
)
QT_TRUE_TOKENS = frozenset({"yes", "on", "true", "enabled", "1"})
QT_FALSE_TOKENS = frozenset({"no", "off", "false", "disabled", "0"})


def qt_prefix(qmake):
    """Return the SDK prefix behind a qmake, following a PATH symlink."""
    if not qmake:
        return None
    try:
        return Path(qmake).resolve().parent.parent
    except (OSError, RuntimeError):
        return None


def _summary_vulkan_value(line):
    """Extract the boolean value from a Qt configure-summary line."""
    _, separator, remainder = line.partition(":")
    if not separator:
        _, separator, remainder = line.partition("=")
    tokens = (remainder if separator else line).strip().rstrip(".").split()
    if not tokens:
        return None
    for token in (tokens[0], tokens[-1]):
        normalized = token.strip(".").lower()
        if normalized in QT_TRUE_TOKENS or normalized in QT_FALSE_TOKENS:
            return normalized
    return None


def _vulkan_from_summary(prefix):
    for relative in QT_SUMMARY_FILES:
        try:
            lines = (prefix / relative).read_text(errors="replace").splitlines()
        except OSError:
            continue
        for line in lines:
            if "vulkan" not in line.lower():
                continue
            value = _summary_vulkan_value(line)
            if value in QT_TRUE_TOKENS:
                return True
            if value in QT_FALSE_TOKENS:
                return False
    return None


def _vulkan_from_binary(prefix):
    """Find QtGui's Vulkan classes, which exist only with FEATURE_vulkan."""
    for relative in QT_GUI_BINARIES:
        try:
            stream = (prefix / relative).open("rb")
        except OSError:
            continue
        # Stream in chunks and keep a small overlap so a symbol that straddles
        # a boundary is still found, without loading all of QtGui into memory.
        with stream:
            overlap = b""
            for chunk in iter(lambda: stream.read(1 << 20), b""):
                if any(symbol in overlap + chunk for symbol in QT_VULKAN_SYMBOLS):
                    return True
                overlap = chunk[-64:]
        return False
    return None


def qt_vulkan_remedy():
    """Name the remedy for a Qt without Vulkan, per platform and SDK selection."""
    if sys.platform == "linux":
        return (
            "not compiled in; no repo command builds this SDK; install a Qt "
            "6.11.2 SDK with Vulkan under build/deps/qt/6.11.2/gcc_64"
        )
    return (
        "not compiled in; run "
        f"{QT_CANONICAL_BUILD} and unset any CMAKE_PREFIX_PATH that selects "
        "another Qt (the official prebuilt Qt has no Vulkan)"
    )


def qt_vulkan_support(qmake):
    """Report whether a resolved Qt SDK compiled Vulkan in, or None if unknown."""
    prefix = qt_prefix(qmake)
    if prefix is None:
        return None
    summary = _vulkan_from_summary(prefix)
    if summary is not None:
        return summary
    return _vulkan_from_binary(prefix)


def _first_existing(paths):
    """Return the first candidate path that is a file, or None."""
    return next((path for path in paths if path.is_file()), None)


def _vulkan_install_hint(package):
    """Name the package that provides a missing Vulkan component."""
    if sys.platform == "linux":
        debian = {"vulkan-headers": "libvulkan-dev", "vulkan-loader": "libvulkan1"}
        return f"run: sudo apt install {debian.get(package, 'libvulkan-dev')}"
    return f"run: brew install {package}"


def run_python_script(name, arguments, *, needs_ghostty=True):
    """Run a sibling repository script with the resolved environment."""
    script = Path(__file__).resolve().parent / name
    if not script.is_file():
        raise SetupError(f"Missing script: {script}")
    result = subprocess.run(
        [sys.executable, str(script), *arguments],
        cwd=ROOT,
        env={**os.environ, **(environment() if needs_ghostty else llvm_environment())},
        check=False,
    )
    return result.returncode


def desktop_binary():
    binary = desktop_binary_path()
    if not binary.is_file():
        raise SetupError(
            f"The desktop app is not built: {binary}\n"
            "Build it with: python3 scripts/lapis.py build"
        )
    return binary


def private_runtime_dir():
    """The service requires a socket parent owned by the user with mode 0700."""
    try:
        try:
            RUNTIME_DIR.mkdir(mode=0o700, parents=True)
        except FileExistsError:
            pass
        runtime_stat = os.lstat(RUNTIME_DIR)
    except OSError as error:
        raise SetupError(
            f"Cannot create or inspect private runtime directory {RUNTIME_DIR}: {error}"
        ) from error
    validate_runtime_directory(runtime_stat)
    return RUNTIME_DIR


def validate_runtime_directory(runtime_stat, path=None):
    """Apply the same read-only runtime contract to launch and doctor."""
    path = path or RUNTIME_DIR
    if not stat.S_ISDIR(runtime_stat.st_mode):
        raise SetupError(f"Runtime path is not a directory: {path}")
    if runtime_stat.st_uid != os.geteuid():
        raise SetupError(
            f"Runtime directory is owned by UID {runtime_stat.st_uid}, "
            f"not current UID {os.geteuid()}: {path}"
        )
    if stat.S_IMODE(runtime_stat.st_mode) != 0o700:
        raise SetupError(
            f"Runtime directory must have mode 0700: {path}; run: chmod 700 {path}"
        )


def has_positional_program(arguments):
    """Mirror the desktop parser for arguments before its ``--`` delimiter."""
    expecting_value = False
    for argument in arguments:
        if expecting_value:
            expecting_value = False
            continue
        if argument.startswith("--"):
            name, separator, _ = argument.partition("=")
            expecting_value = not separator and name in VALUE_OPTIONS
            continue
        if argument.startswith("-") and argument != "-":
            continue
        return True
    return False


def launch(arguments):
    """Exec the desktop app, passing through any extra arguments."""
    arguments = list(arguments)
    separator = arguments.index("--") if "--" in arguments else len(arguments)
    app_arguments = arguments[:separator]
    separator_program = separator < len(arguments) - 1
    if not any(a == "--screen" or a.startswith("--screen=") for a in app_arguments):
        screen = os.environ.get("LAPIS_SCREEN", default_screen())
        if screen:
            arguments[:0] = ["--screen", screen]
    command = [desktop_binary(), *arguments]
    # A bare launch opens the saved category workspace. Explicit sessions and
    # the development shell use the private qualification socket.
    if (
        not separator_program
        and "--ui-preview" not in app_arguments
        and not any(a == "--socket" or a.startswith("--socket=") for a in app_arguments)
    ):
        explicit_session = any(
            a
            in (
                "--new-session",
                "--discover",
                "--cwd",
                "--codex",
                "--claude",
                "--smoke-input",
                "--development-shell",
            )
            or a.startswith("--cwd=")
            for a in app_arguments
        ) or has_positional_program(app_arguments)
        if explicit_session:
            private_runtime_dir()
            command[1:1] = ["--socket", str(DEFAULT_SOCKET)]
    os.environ.update(environment())
    return _run(command, check=False).returncode


def command_doctor():
    """Report which pieces of the local environment are ready."""
    rows = []
    prefix = None
    try:
        prefix = ghostty_prefix()
        rows.append(("Ghostty VT", "ok", str(prefix)))
    except SetupError as error:
        detail = " ".join(str(error).splitlines())
        rows.append(("Ghostty VT", "missing", detail))
    rows.append(
        (
            "Desktop app",
            "ok" if desktop_binary_path().is_file() else "missing",
            "built"
            if desktop_binary_path().is_file()
            else "run: python3 scripts/lapis.py build",
        )
    )
    qmake = qt_qmake()
    qt = (
        subprocess.run(
            [qmake, "-query", "QT_VERSION"],
            capture_output=True,
            text=True,
            check=False,
        ).stdout.strip()
        if qmake
        else ""
    )
    rows.append(
        (
            "Qt",
            "ok" if qt == "6.11.2" else "check",
            qt
            or (
                "not found; no repo command installs this SDK; place Qt 6.11.2 "
                "with Vulkan under build/deps/qt/6.11.2/gcc_64"
                if sys.platform == "linux"
                else "not found; run "
                f"{QT_CANONICAL_BUILD} (the official prebuilt Qt has no Vulkan)"
            ),
        )
    )
    if qmake:
        vulkan = qt_vulkan_support(qmake)
        if vulkan is False:
            rows.append(
                (
                    "Qt Vulkan",
                    "fix",
                    qt_vulkan_remedy(),
                )
            )
        elif vulkan is True:
            rows.append(("Qt Vulkan", "ok", "compiled in"))
        else:
            rows.append(
                (
                    "Qt Vulkan",
                    "check",
                    "could not determine; confirm this Qt was built with Vulkan",
                )
            )
    headers = _first_existing(VULKAN_HEADER_CANDIDATES)
    rows.append(
        (
            "Vulkan headers",
            "ok" if headers else "fix",
            str(headers) if headers else _vulkan_install_hint("vulkan-headers"),
        )
    )
    loader = _first_existing(VULKAN_LOADER_CANDIDATES)
    rows.append(
        (
            "Vulkan loader",
            "ok" if loader else "fix",
            str(loader) if loader else _vulkan_install_hint("vulkan-loader"),
        )
    )
    if sys.platform == "darwin":
        moltenvk = _first_existing(MOLTENVK_CANDIDATES)
        rows.append(
            (
                "MoltenVK",
                "ok" if moltenvk else "fix",
                str(moltenvk) if moltenvk else "run: brew install molten-vk",
            )
        )
    else:
        # MoltenVK is the macOS Vulkan ICD; Linux uses its own loader and drivers.
        rows.append(("MoltenVK", "ok", "not required on this platform"))
    try:
        runtime_stat = os.lstat(RUNTIME_DIR)
        validate_runtime_directory(runtime_stat)
        rows.append(("runtime/", "ok", "owned directory, mode 0700"))
    except FileNotFoundError:
        rows.append(("runtime/", "ok", "created privately on first launch"))
    except (OSError, SetupError) as error:
        rows.append(("runtime/", "fix", str(error)))
    width = max(len(name) for name, _, _ in rows)
    for name, state, detail in rows:
        print(f"{name.ljust(width)}  {state:8}  {detail}")
    return 0 if all(state == "ok" for _, state, _ in rows) else 1


def command_bootstrap():
    """Build the pinned Ghostty VT dependency, then report readiness."""
    code = run_python_script(
        "probe_terminal.py", ["--engine", "ghostty"], needs_ghostty=False
    )
    if code != 0:
        return code
    try:
        print(f"\nGhostty prefix: {ghostty_prefix()}")
    except SetupError as error:
        print(f"\n{error}", file=sys.stderr)
        return 1
    command_doctor()
    # Ghostty is this command's deliverable. Report the rest, but do not fail a
    # documented one-time setup step because an unrelated row is not ready.
    return 0


def command_run(arguments):
    return launch(arguments)


def command_gui(arguments):
    """Live shell window with no extra flags for the common case."""
    return launch(arguments)


def command_ui(arguments):
    """Isolated QML fixture for visual iteration."""
    return launch(
        [
            "--ui-preview",
            "--qml",
            str(ROOT / "apps" / "desktop" / "qml" / "Main.qml"),
            *arguments,
        ]
    )


def command_ui_debug(arguments):
    """Isolated fixture under the macOS native debugger."""
    if sys.platform != "darwin":
        raise SetupError("ui-debug requires macOS and xcrun lldb")
    return _run(
        [
            "xcrun",
            "lldb",
            "--",
            desktop_binary(),
            "--ui-preview",
            "--qml",
            ROOT / "apps" / "desktop" / "qml" / "Main.qml",
            *arguments,
        ],
        check=False,
    ).returncode


def command_smoke(arguments):
    """Drive Qt key input through the PTY and capture the window."""
    capture = ROOT / "build" / "window.png"
    return launch(["--smoke-input", "--capture", str(capture), *arguments])


def command_linux_gui(arguments):
    """Run isolated software-rendered GUI checks; this is not GPU qualification."""
    if sys.platform != "linux":
        raise SetupError("linux-gui requires Linux")
    xvfb, openbox = shutil.which("xvfb-run"), shutil.which("openbox")
    xprop = shutil.which("xprop")
    if not xvfb or not openbox or not xprop:
        raise SetupError(
            "linux-gui requires xvfb-run and openbox plus xprop; "
            "install with: sudo apt install xvfb openbox x11-utils"
        )
    icd = next((path for path in LAVAPIPE_ICDS if path.is_file()), None)
    if icd is None:
        expected = ", ".join(str(path) for path in LAVAPIPE_ICDS)
        raise SetupError(
            "linux-gui requires the Mesa lavapipe Vulkan driver; "
            "install with: sudo apt install mesa-vulkan-drivers; "
            f"expected ICD at: {expected or 'no ICD paths are configured'}"
        )
    command = list(arguments) or [
        sys.executable,
        str(Path(__file__).resolve()),
        "build",
    ]
    # User arguments remain positional shell arguments, never shell source.
    script = """
"$1" --sm-disable &
wm=$!
xprop=$2
shift 2
cleanup() { kill "$wm" 2>/dev/null || :; wait "$wm" 2>/dev/null || :; }
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM
attempt=0
while :; do
    if ! kill -0 "$wm" 2>/dev/null; then
        echo 'linux-gui: openbox exited before becoming ready; inspect its startup errors' >&2
        exit 1
    fi
    property=$("$xprop" -root _NET_SUPPORTING_WM_CHECK 2>/dev/null)
    case "$property" in *'window id # 0x'*) break ;; esac
    attempt=$((attempt + 1))
    if [ "$attempt" -ge 50 ]; then
        echo 'linux-gui: openbox did not become ready within 2.5 seconds; check Xvfb/openbox setup' >&2
        exit 1
    fi
    sleep 0.05
done
"$@"
status=$?
exit "$status"
"""
    with tempfile.TemporaryDirectory(prefix="lapis-linux-gui-") as runtime:
        env = {
            **os.environ,
            **environment(),
            "XDG_RUNTIME_DIR": runtime,
            "LAPIS_SCREEN": "",
            "QT_QPA_PLATFORM": "xcb",
            "QT_IM_MODULE": "compose",
            "VK_DRIVER_FILES": str(icd),
            "VK_ICD_FILENAMES": str(icd),
            "LIBGL_ALWAYS_SOFTWARE": "1",
            "GALLIUM_DRIVER": "llvmpipe",
        }
        return _run(
            [
                xvfb,
                "--auto-servernum",
                "--server-args=-screen 0 1600x1200x24 -nolisten tcp",
                "/bin/sh",
                "-c",
                script,
                "lapis-linux-gui",
                openbox,
                xprop,
                *command,
            ],
            env=env,
            check=False,
        ).returncode


COMMANDS = {
    "quality": lambda a: run_python_script("check_quality.py", a, needs_ghostty=False),
    "check": lambda a: run_python_script("check_cpp.py", ["dev", *a]),
    "asan": lambda a: run_python_script("check_cpp.py", ["asan", *a]),
    "tsan": lambda a: run_python_script("check_cpp.py", ["tsan", *a]),
    "profile": lambda a: run_python_script("check_cpp.py", ["profile", *a]),
    "format": lambda a: run_python_script("check_cpp.py", ["format", *a]),
    "verify-tools": lambda a: run_python_script(
        "verify_cpp_tools.py", a, needs_ghostty=False
    ),
    "build": lambda a: run_python_script("check_cpp.py", ["desktop", *a]),
    "cli-check": lambda a: run_python_script("check_cli_launch.py", ["--desktop", *a]),
    "ui-check": lambda a: run_python_script("check_ui_preview.py", a),
    "performance-check": lambda a: run_python_script(
        "check_performance_budget.py", a, needs_ghostty=False
    ),
    "ui-review": lambda a: run_python_script("check_ui_review.py", a),
    "diagnose": lambda a: run_python_script(
        "runtime_diagnostics.py", a, needs_ghostty=False
    ),
    "run": command_run,
    "gui": command_gui,
    "ui": command_ui,
    "ui-debug": command_ui_debug,
    "linux-gui": command_linux_gui,
    "smoke": command_smoke,
    "doctor": lambda _: command_doctor(),
    "bootstrap": lambda _: command_bootstrap(),
}

DESCRIPTIONS = {
    "quality": "Repository contracts, Python lint/format and unit tests (no GUI)",
    "check": "Compile, lint, format-check and run CTest",
    "asan": "CTest with AddressSanitizer and UndefinedBehaviorSanitizer",
    "tsan": "CTest with ThreadSanitizer",
    "profile": "Optimized build with symbols for profiling",
    "format": "Apply repository C++ formatting",
    "verify-tools": "Prove the tools detect known-bad fixtures",
    "build": "Build the desktop app and run its checks",
    "cli-check": "Dedicated CLI/service/GUI acceptance fixtures",
    "ui-check": "Bounded preview captures and failure cases",
    "performance-check": "Compare measured performance receipts against the "
    "reviewed snappiness budget",
    "ui-review": "Serial offscreen/software UI and input review while using the desktop",
    "diagnose": "Read-only runtime/package diagnosis (no GUI or session restore)",
    "run": "Open the live shell window (pass extra app flags through)",
    "gui": "Alias for run",
    "ui": "Open the isolated QML fixture for visual iteration",
    "ui-debug": "Open the isolated fixture under lldb",
    "linux-gui": "Run build or supplied argv in isolated Linux software graphics",
    "smoke": "Drive Qt input through the PTY and capture the window",
    "doctor": "Report which local dependencies are ready",
    "bootstrap": "Build the pinned Ghostty VT dependency",
}


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument("command", nargs="?", help="command to run; see the list below")
    parser.add_argument(
        "arguments", nargs=argparse.REMAINDER, help="passed to the command"
    )
    args = parser.parse_args()
    if not args.command:
        parser.print_help()
        print("\nCommands:")
        width = max(len(name) for name in COMMANDS)
        for name in sorted(COMMANDS):
            print(f"  {name.ljust(width)}  {DESCRIPTIONS[name]}")
        return 0
    handler = COMMANDS.get(args.command)
    if handler is None:
        print(f"Unknown command: {args.command}", file=sys.stderr)
        print(f"Available: {', '.join(sorted(COMMANDS))}", file=sys.stderr)
        return 2
    try:
        return handler(args.arguments)
    except SetupError as error:
        print(f"\n{error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
