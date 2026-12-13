# Debugging

Every debug hook in this repository is on this page: each environment switch,
each CMake option, each logging surface, each hidden flag, each test seam and
each debug-only file, with the place it lives, how to turn it on, what it
shows, and whether an operator can still use it. A hook that is not listed
here does not exist as far as an operator is concerned.

`python3 scripts/check_debug_hooks.py` reads the tree and fails when a hook is
missing from this page, or when this page names a hook the tree no longer
has. `just quality` runs it, so the index cannot drift from the code. The
check compares identifiers, not line numbers, so the file and line below are
where the hook lives today.

The automated guarantee covers three kinds only: environment identifiers,
CMake identifiers and logging categories. The hidden CLI flags and the
debug-only files further down are manually maintained, so removing `--trace`
while keeping its row here does not fail the check. Treat those two tables as
a written record that a reviewer must keep honest, not as a gated one.

## Compile-time CMake options

| Hook | Where | How to enable it | What it observes | Operator use |
| --- | --- | --- | --- | --- |
| `LAPIS_BUILD_DESKTOP` | `CMakeLists.txt:15` | `-DLAPIS_BUILD_DESKTOP=ON` | Builds the desktop app; the session service is always built | Yes |
| `LAPIS_PACKAGE` | `CMakeLists.txt:16` | `-DLAPIS_PACKAGE=ON`, or `python3 scripts/package_macos.py app` | Builds the downloadable app bundle, and with it the `LAPIS_PACKAGED` definition | Yes |
| `LAPIS_NATIVE_GUI_TESTS` | `apps/desktop/CMakeLists.txt:148` | `-DLAPIS_NATIVE_GUI_TESTS=ON` | Runs the GUI tests in native windows, which take keyboard focus | Yes, with focus |
| `LAPIS_WARNINGS_AS_ERRORS` | `cmake/ProjectOptions.cmake:3` | On by default; `-DLAPIS_WARNINGS_AS_ERRORS=OFF` turns it off | Turns compiler warnings into build failures | Yes |
| `LAPIS_SANITIZER` | `cmake/ProjectOptions.cmake:4` | `-DLAPIS_SANITIZER=address` or `thread` | Runtime instrumentation for the whole build | Yes |
| `LAPIS_SPARKLE_FRAMEWORK` | `apps/desktop/CMakeLists.txt:13` | `-DLAPIS_SPARKLE_FRAMEWORK=/path/to/Sparkle.framework` | The framework that gives the downloaded app its updater | Yes |
| `LAPIS_GHOSTTY_PREFIX` | `cmake/Ghostty.cmake:3` | `-DLAPIS_GHOSTTY_PREFIX=...`, or the environment variable of the same name | Where the pinned Ghostty VT build lives | Yes |

These are compile-time definitions rather than switches: they are fixed when
the build is configured, and a rebuild is the only way to change them.

| Definition | Where | What it observes |
| --- | --- | --- |
| `LAPIS_PACKAGED` | `apps/desktop/CMakeLists.txt:94` | Set with `LAPIS_PACKAGE=ON`: the app reads its data from `~/.lapis` and its helpers from the bundle instead of the checkout |
| `LAPIS_SPARKLE` | `apps/desktop/CMakeLists.txt:72` | Set with `LAPIS_PACKAGE=ON` and a Sparkle framework: links the updater into the app |
| `LAPIS_PROJECT_ROOT` | `apps/desktop/CMakeLists.txt:97` | The checkout root, used as the data directory of a development build |
| `LAPIS_SESSION_SERVICE_PATH` | `apps/desktop/CMakeLists.txt:98` | The session service binary the desktop launches |
| `LAPIS_VULKAN_LIBRARY` | `apps/desktop/CMakeLists.txt:99` | The Vulkan loader the probes point the software and native paths at |
| `LAPIS_QML_SOURCE` | `apps/desktop/CMakeLists.txt:146` | The QML file the preview, window-state and capture binaries load; each of those targets defines it for itself |

## Environment switches

| Hook | Where | How to enable it | What it observes | Operator use |
| --- | --- | --- | --- | --- |
| `LAPIS_HOME` | `apps/desktop/src/app_paths.cpp:10` | `export LAPIS_HOME=/tmp/lapis` | The data and runtime root: `~/.lapis` in a packaged app, the checkout in a development build. The remote gateway, the packaging script and the diagnosis script read it too | Yes |
| `LAPIS_CONFIG` | `apps/desktop/src/config.cpp:413` | `export LAPIS_CONFIG=/path/lapis.json` | Which `lapis.json` the app loads instead of the default | Yes |
| `LAPIS_SCREEN` | `apps/desktop/src/main.cpp:557` | `export LAPIS_SCREEN=built-in` | Which display the window opens on when `--screen` is not given | Yes |
| `LAPIS_HISTORY_ROOT` | `services/session/src/session_service.cpp:696` | `export LAPIS_HISTORY_ROOT=/path` | Where the session service keeps its disk history | Yes |
| `LAPIS_HISTORY_SESSION_BYTES` | `services/session/src/session_service.cpp:712` | `export LAPIS_HISTORY_SESSION_BYTES=1048576` | The bytes one session's disk history may take. The service refuses zero and anything above 64 GiB | Yes |
| `LAPIS_HISTORY_GLOBAL_BYTES` | `services/session/src/session_service.cpp:713` | `export LAPIS_HISTORY_GLOBAL_BYTES=2097152` | The bytes every session's disk history may take together | Yes |
| `LAPIS_CODEX_PROFILE` | `services/session/src/terminal_hook_relay.py:256` | Set by the session service for the agent it starts | Which Codex profile the notify hook reads, so the profile's own `notify` entry wins | No, the product sets it |
| `LAPIS_HOOK_NONCE` | `services/session/src/terminal_hook_relay.py:45` | Set by the session service (`services/session/src/session_service.cpp:629`) | The one-shot nonce the relay stamps into the terminal frame; the relay drops anything that does not carry it | No, the product sets it |
| `LAPIS_HOOK_RELAY` | `services/session/src/session_service.cpp:630` | Set by the session service; the agent's `notify` command reads it | The relay source that the notify program runs | No, the product sets it |
| `LAPIS_HOOK_TTY` | `services/session/src/terminal_hook_relay.py:59` | Set by the session service (`services/session/src/session_service.cpp:632`) | The terminal the relay writes to; the relay refuses a path that is not the agent's own character device | No, the product sets it |
| `LAPIS_ALIASES` | `services/session/src/session_service.cpp:651` | Set by the desktop for a lapis Shell's service, which reads it once, adds each alias's nonce, writes the table to the alias folder's private `aliases.json` and unsets it, so the shell inherits none | The CLIs a lapis Shell aliases and the words each alias adds ([agents](agents.md#shell)) | No, the product sets it |
| `LAPIS_ALIAS_DIR` | `services/session/src/session_service.cpp:685` | Set by the session service for a lapis Shell | The owner-only folder of the aliases, of the private `aliases.json` settings and of the shell's lapis startup files, first on the shell's `PATH` | No, the product sets it |
| `LAPIS_ALIAS_ACTIVE` | `services/session/src/shell_alias.cpp:590` | Set by an alias for the CLI it starts | Marks a run lapis's alias started, so a CLI that calls its own name gets the plain program | No, the product sets it |
| `LAPIS_USER_ZDOTDIR` | `services/session/src/shell_alias.cpp:811` | Set by lapis's zsh startup files, which a lapis Shell reads in place of the person's | Where the person's own zsh startup files are | No, the product sets it |
| `LAPIS_CHART_PALETTE` | `apps/desktop/src/workspace.cpp:3024` | Set by the desktop for the agent it starts | The palette file (`~/.lapis/visual/palette.json`) that a chart the agent draws reads | No, the product sets it |
| `LAPIS_GHOSTTY_PREFIX` | `cmake/Ghostty.cmake:5` | `export LAPIS_GHOSTTY_PREFIX=...` before configuring | The pinned Ghostty VT build the terminal probe compiles against. The same name is a cache variable, listed above | Yes |
| `LAPIS_LLVM_BIN` | `scripts/probe_terminal.py:372` | `export LAPIS_LLVM_BIN=/path/to/llvm` | The LLVM toolchain the terminal probe builds the pinned Ghostty VT against | Yes |
| `LAPIS_SIGN_IDENTITY` | `scripts/package_macos.py:885` | `export LAPIS_SIGN_IDENTITY="Developer ID Application: ..."` | Which keychain identity signs the packaged app | Yes |
| `LAPIS_SWEEP_TERMS` | `scripts/package_macos.py:1340` | `export LAPIS_SWEEP_TERMS=...` | Extra terms the packaging sweep reports against | Yes |
| `LAPIS_W0_OUT` | `tools/web_probe/simple_handler.cc:25` | `export LAPIS_W0_OUT=/path` | Where the browser probe writes its captures | Yes |
| `LAPIS_W0_URL` | `tools/web_probe/simple_app.cc:19` | `export LAPIS_W0_URL=https://example.invalid` | The page the browser probe loads | Yes |
| `LAPIS_FAKE_BURST` | `tools/qa/fake_agent.py:199` | `export LAPIS_FAKE_BURST=5` | The stand-in CLI's output burst period, in seconds | Yes |
| `LAPIS_FIXTURE_CWD` | `scripts/probe_claude_failure_hooks.py:360` | Set by the failure-hook probe for the Claude it starts | The directory the synthetic failure hook runs in | No, the probe sets it |
| `LAPIS_NATIVE_TRACE` | `apps/desktop/tests/native_input_probe.cpp:67` | `export LAPIS_NATIVE_TRACE=1` | Every native input event the probe delivers | Yes |
| `LAPIS_ATTENTION_CAPTURE` | `apps/desktop/tests/ui_preview_test.cpp:508` | `export LAPIS_ATTENTION_CAPTURE=/path.png` | A PNG of the preview window while the attention popup is open | Yes |
| `LAPIS_SETTINGS_CAPTURE` | `apps/desktop/tests/ui_preview_test.cpp:869` | `export LAPIS_SETTINGS_CAPTURE=/path.png` | A PNG of the settings window | Yes |
| `LAPIS_SETTINGS_CAPTURE_DIR` | `apps/desktop/tests/ui_preview_test.cpp:4135` | `export LAPIS_SETTINGS_CAPTURE_DIR=/path` | The directory the appearance and sidebar checks write their PNGs to | Yes |
| `LAPIS_WORKSPACE_CAPTURE_PREFIX` | `apps/desktop/tests/ui_preview_test.cpp:1302` | `export LAPIS_WORKSPACE_CAPTURE_PREFIX=/path/prefix` | The prefix for the workspace captures the preview writes | Yes |
| `LAPIS_COMPOSER_CAPTURE` | `apps/desktop/tests/terminal_render_test.cpp:468` | `export LAPIS_COMPOSER_CAPTURE=/path.png` | The rendered composer panel with its erased background | Yes |
| `LAPIS_CAPTURE_HOME` | `apps/desktop/tests/transcript_capture.cpp:2845` | `export LAPIS_CAPTURE_HOME=/path` | The home directory the capture runs under, so you can read what it wrote | Yes |
| `LAPIS_MODELS_LIVE` | `apps/desktop/tests/harness_models_test.cpp:588` | `export LAPIS_MODELS_LIVE=1` | The models the installed CLIs really report, instead of the offline fixtures | Yes |
| `LAPIS_HOST` | `apps/ios/LapisUITests/LapisUITests.swift:10` | Set by `scripts/check_ios_remote.py` for the UI test run | The gateway the phone reaches, which the test drives the app against | No, the harness sets it |
| `LAPIS_ECHO_ID` | `apps/ios/LapisUITests/LapisUITests.swift:121` | Set by `scripts/check_ios_remote.py` for the UI test run | The identifier of the fake echo agent the test opens and types into | No, the harness sets it |
| `LAPIS_MAC_CLIENT` | `apps/ios/LapisUITests/LapisUITests.swift:685` | Set by `scripts/check_ios_remote.py` for the UI test run | Marks the request as the harness's Mac-side client, so the phone shares the agent instead of taking it over | No, the harness sets it |
| `LAPIS_NEW_AGENT_FOLDER` | `apps/ios/LapisUITests/LapisUITests.swift:262` | Set by `scripts/check_ios_remote.py` for the UI test run | The folder the phone creates a new agent in, and the one the test checks | No, the harness sets it |
| `LAPIS_FOLDER_FIXTURE` | `apps/ios/LapisUITests/LapisUITests.swift:630` | Set by `scripts/check_ios_remote.py` for the UI test run | Marks the folders the run shows as fixtures, so the picker can be exercised | No, the harness sets it |
| `LAPIS_CLAUDE_FIXTURE` | `apps/ios/LapisUITests/LapisUITests.swift:700` | Set by `scripts/check_ios_remote.py` when the run drives Claude | Promises the run a Claude fixture agent, so its absence fails the test instead of skipping it | No, the harness sets it |
| `LAPIS_CODEX_FIXTURE` | `apps/ios/LapisUITests/LapisUITests.swift:716` | Set by `scripts/check_ios_remote.py` when the run drives Codex | Promises the run a Codex fixture agent, so its absence fails the test instead of skipping it | No, the harness sets it |
| `LAPIS_TEST_STARTS` | `apps/desktop/tests/workspace_test.cpp:3324` | Set by the workspace test for the agent it starts | The agent starts the workspace test records | No, test only |
| `LAPIS_TEST_THREAD` | `apps/desktop/tests/workspace_test.cpp:3329` | Set by the workspace test for the agent it starts | The thread name the fixture agent answers on | No, test only |
| `LAPIS_TEST_BIN` | `services/session/tests/shell_alias_test.cpp:913` | Set by the shell alias test for the shells it starts | The folder of its stand-in CLI, which those shells run by name | No, test only |
| `LAPIS_TEST_VALUE` | `services/session/tests/pty_process_test.cpp:91` | Set by the pty test for the shell it starts | The value the child shell prints, so the test sees what the environment carried | No, test only |
| `LAPIS_TEST_TTY` | `services/session/tests/pty_process_test.cpp:92` | Set by the pty test for the shell it starts | The character device the child shell reports as its terminal | No, test only |
| `LAPIS_TEST_KEY` | `scripts/tests/test_next_prompt.py:1809` | Set by the next-prompt test only | A stand-in for the environment variable a provider's `apiKeyEnv` field names. The production code reads whatever name that field holds (`apps/desktop/src/next_prompt.cpp:207`), so this is a test spelling, not a lapis switch | No, test only |

## Runtime logging

| Surface | Where | How to enable it | What it observes | Operator use |
| --- | --- | --- | --- | --- |
| The app log | `apps/desktop/src/main.cpp:355` | Start the app from Finder or the Dock, so its standard error is `/dev/null` | Every Qt message the app emits, timestamped, in `runtime/lapis.log`. It keeps one predecessor, `lapis.log.1`, and starts over past 2 MiB | Yes |
| The attention log | `apps/desktop/src/main.cpp:359` | Always on, in the app's own runtime folder | One JSON line per attention decision in `runtime/attention.jsonl`: whether a request was unseen or seen, and why. Identifiers only, never transcript text | Yes |
| The interaction log | `apps/desktop/src/main.cpp:515` | `interactionLog` in `lapis.json`, and only in the person's own workspace | One JSON line per input event in `runtime/interaction.jsonl` | Yes |
| The Qt message channel | `apps/desktop/src/main.cpp:292` | Always on | The inline `qInfo`, `qWarning` and `qCritical` calls in the app's own sources under `apps/desktop/src`, 110 sites across every file there including the Objective-C++ `desktop_actions_mac.mm` (26 `qInfo`, 63 `qWarning`, 21 `qCritical`) and no `qDebug`, all on one channel. The tests, the session service and the adapters add 23 more sites on that same channel, 133 over the tree. The tree declares no logging category and no `QT_LOGGING_RULES`, so they cannot be told apart by filter | Yes, but not separated |
| Frame traces | `apps/desktop/src/main.cpp:109` | `--trace <path>` with `--capture` | Bounded frame observations while a capture runs | Yes |

Adding a Qt logging category, a new message file or a new runtime log means
adding it to this page in the same change.

## Hidden CLI flags and commands

The desktop app takes these flags
(`apps/desktop/src/main.cpp:57`): `--development-shell`, `--codex`,
`--claude`, `--shell`, `--restore-agents`, `--serve`, `--registry`,
`--new-session`, `--discover`, `--no-harness-updates`, `--socket`, `--cwd`,
`--ui-preview`, `--qml`, `--compact`, `--screen`, `--reduced-motion`,
`--scenario`, `--capture`, `--capture-delay`, `--trace`, `--smoke-input`. The
capture and preview flags need the isolated preview, and `--smoke-input` is
refused there.

The session service reads `--session-id`, `--session-epoch`, `--codex`,
`--claude`, `--shell`, `--size` and `--claude-hook`
(`services/session/src/service_options.cpp`), plus Codex's own
`-c`/`--config` and `-p`/`--profile`, which it reads to find the notify hook
that a profile layers in. Reached through a link named after a CLI, or started
as `--lapis-alias CLI [ARG ...]`, it is that CLI's lapis alias instead and
never starts a service ([agents](agents.md#shell)).

The measurement binaries take their own flags:
`lapis_switch_benchmark` takes `--agents`, `--categories`, `--switches`,
`--gap-ms`, `--warmup`, `--interaction-log`, `--trace`, `--keep-home` and
`--output` (`apps/desktop/tests/switch_benchmark.cpp:499`);
`lapis_terminal_latency_probe` takes `--output`, `--samples`, `--native`,
`--p95-budget-ms` and `--p99-budget-ms`
(`apps/desktop/tests/terminal_latency_probe.cpp:418`);
`lapis_native_input_probe` takes `--output`
(`apps/desktop/tests/native_input_probe.cpp:396`); the transcript capture
takes `--jsonl`, `--format`, `--census`, `--out`, `--width`, `--height`,
`--font-size`, `--theme`, `--font`, `--code-font`, `--terminal-background`,
`--suggestion`, `--bench`, `--step`, `--keys`, `--live-checks`,
`--media-checks`, `--picker-checks`, `--panel`, `--open`, `--working`,
`--wait`, `--check`, `--list`, `--rows`, `--send`, `--then`, `--switch` and
`--breakdown` (`apps/desktop/tests/transcript_capture.cpp:2851`).

The repository commands are the `scripts/lapis.py` verbs: `doctor`,
`bootstrap`, `quality`, `check`, `asan`, `tsan`, `profile`, `format`,
`verify-tools`, `build`, `cli-check`, `ui-check`, `ui-review`,
`performance-check`, `diagnose`, `run`, `ui`, `ui-debug`, `smoke` and
`linux-gui`.

## Test seams

The seams the fixtures use are the switches above with no product reader:
the capture and preview binaries write a PNG only when their capture switch
is set, the workspace test's agent records its starts in `LAPIS_TEST_STARTS`
and answers on `LAPIS_TEST_THREAD`, the pty test hands its child shell
`LAPIS_TEST_VALUE` and `LAPIS_TEST_TTY`, the harness models test reads the
installed CLIs when `LAPIS_MODELS_LIVE` is set, and the next-prompt test uses
`LAPIS_TEST_KEY` as a stand-in provider key name. Each of them is an
operator opt-in with no producer in the tree, so they stay and are listed
here rather than removed.

The iOS UI test's switches are the harness's own: `scripts/check_ios_remote.py`
starts the gateway and the fake agents on the Mac and hands the phone the
gateway address (`LAPIS_HOST`), the echo agent's identifier
(`LAPIS_ECHO_ID`), the folder a new agent goes in
(`LAPIS_NEW_AGENT_FOLDER`), and the flags that promise a folder fixture
(`LAPIS_FOLDER_FIXTURE`), a Claude fixture (`LAPIS_CLAUDE_FIXTURE`) or a
Codex fixture (`LAPIS_CODEX_FIXTURE`). `LAPIS_MAC_CLIENT` marks the request
as the harness's Mac-side client.

## Debug-only files

| File | What it is for |
| --- | --- |
| `scripts/probe_claude_failure_hooks.py` | The installed Claude's failure-hook contract, answered by synthetic replies over a loopback API. Those replies carry the `lapis-synthetic-reply` marker, which is literal text and not an environment switch. It writes no product state |
| `scripts/runtime_diagnostics.py` | Read-only diagnosis of an installed package and its private runtime |
| `scripts/probe_terminal.py` | The terminal probe: builds the pinned Ghostty VT against a chosen LLVM and measures it |
| `tools/web_probe/` | The opt-in browser engine probe. It is never part of `just quality` |
| `tools/qa/fake_agent.py` | The stand-in CLI the workspace and launch fixtures drive |
| `apps/desktop/tests/` | The capture, preview and probe binaries listed above |
