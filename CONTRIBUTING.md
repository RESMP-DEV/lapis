# Contributing to lapis

This is the shared procedure for human and agent contributors: setup, checks,
profiling and pull requests. Start with [README.md](README.md) for implemented
behavior and [architecture](docs/architecture.md) for the current milestone.
Agents also follow [AGENTS.md](AGENTS.md).

## First contributor baseline

Start from a committed `main` baseline. Before changing code, read the README
status table, architecture's component ownership and current acceptance milestone,
and the checks below. For another checkout alongside an existing one:

```sh
git fetch origin
git worktree add -b feature/my-change ../lapis-my-change origin/main
cd ../lapis-my-change
git status --short
git rev-parse HEAD
```

Choose an unused branch/path; do not overwrite an existing worktree. Record the
starting SHA in the PR. Worktrees share Git history, not uncommitted files,
`build/` or `runtime/`. Install the [toolchain](#setup), then bootstrap the
[terminal dependency](#terminal-dependency) or point `LAPIS_GHOSTTY_PREFIX` at an
existing verified prefix. Keep its adjacent probe receipt and source manifest;
reuse this dependency read-only. Configure fresh build directories in each
checkout; never copy CMake caches or compilation databases between worktrees.

On a new contributor checkout or after changing the toolchain, establish both
headless and desktop build configurations on the qualified Mac in this order.
For subsequent edits, select checks using the [matrix](#checks) and
[result-reuse rules](#selecting-checks-and-reusing-results):

```sh
python3 scripts/lapis.py doctor    # report which dependencies are ready
python3 scripts/lapis.py quality  # repository/Python baseline, no GUI
python3 scripts/lapis.py check
```

`scripts/lapis.py` resolves the build environment itself, so no `LAPIS_*`
variable needs exporting. It finds the bootstrapped Ghostty prefix, supplies the
socket path, and selects the local build dependencies. Equivalent `just` recipes
(`just check`, `just desktop`, `just ui-check`, `just cli-check`) call the same
launcher; run `python3 scripts/lapis.py` with no arguments for the full list.
The underlying scripts still accept the documented variables directly when a
specific prefix or display is required.

Use `python3 scripts/lapis.py ui-review` for routine background UI reviews after
the dependencies are ready. The full desktop gate (`python3 scripts/lapis.py build`)
includes GUI tests and requires a logged-in graphical session. Schedule it and
the `ui-check` and `cli-check` capture gates under
[test host selection](AGENTS.md#test-host-selection), reusing existing session
authorization. Use focused targets and background cases for ordinary iteration.
Run GUI checks serially, including across worktrees, so windows do not steal
focus from another test. The baseline is not a substitute for the scope-specific
sanitizer, tooling or dependency checks in the [required matrix](#checks).
For the deferred Linux port, record a headless baseline and its platform limits; do not claim desktop
acceptance from a headless pass. Report a pre-existing failure with its command,
SHA and log before mixing repairs into a large change.

### Large changes and parallel contributors

Contributors share ownership and work together on the same feature. Agree on a
compact task brief: objective, milestone, current editing scope, dependencies,
shared interface/version and acceptance commands. Use the
[component boundaries](docs/architecture.md#component-ownership) to preserve
interfaces, not to assign permanent contributor roles. Coordinate overlapping
edits to root CMake files, shared headers, architecture and status docs. Temporary
worker scopes prevent collisions; separate worktrees are useful when independent
changes need isolated builds.

Before a worker writes, use the [shared work record](#work-records-and-review-checkpoints)
as its brief. Record the coordinator's pre-dispatch check plan there: the exact
allowlisted commands/cases, their platform/build scope and the reusable receipt
paths. Keep the contract and acceptance criteria with the assignment.

Review the diff and completion receipt before integration; a worker's completed
turn is not proof that its assignment or tests finished. Reuse the same scoped
worker for corrections when possible. These temporary write boundaries coordinate
concurrent edits; contributors continue to share ownership of the feature.

For sweeping changes, open reviewable checkpoints that keep `main` buildable.
Separate mechanical moves from behavior changes where practical. Settle the
smallest shared contract before dependent implementations diverge. Record
architecture decisions in the existing architecture document and implementation
handoffs in the PR; do not create another roadmap. A service/transport or terminal
contract change must state how existing clients, live processes and saved fixtures
behave across the transition. Version incompatible wire changes, test rejection or
migration, and use a new private test endpoint rather than attaching a development
build to someone else's live session. GUI detach must continue to preserve the
service-owned child; focus and acknowledgement must never imply approval.

Each checkpoint hands off changed files, interface effects, exact commands and
results, source SHA, platform/tool versions, evidence paths and remaining limits.
The integration owner reviews the combined diff, verifies the required coverage
on the assembled source, and updates README status and architecture acceptance.
Apply the [result-reuse rules](#selecting-checks-and-reusing-results) before
scheduling checks that already passed on unchanged assembled source.
Individual branches passing tests do not establish integration acceptance. Use
one build owner per checkout/preset; shared `build/reports/<mode>/` receipts are
overwritten on rerun, so preserve relevant logs before another run.

### Work records and review checkpoints

For substantial work, keep one compact record in the task context or ignored
`build/<task>/work.md`. A small edit can use the same fields in a short handoff.
This is execution state; README still owns product status, architecture owns the
plan/contracts, and this guide owns procedure. Avoid another tracked roadmap.

```xml
<work_record>
  <objective>Requested outcome, current milestone or maintenance batch, exclusions.</objective>
  <baseline>Checkout, branch, HEAD, dirty work to preserve, relevant PR head and overlap.</baseline>
  <scope>Temporary write allowlist, collaborators, shared-file and build owner.</scope>
  <triage>Difficulty D1–D4, release relevance, dependencies, and the evidence needed to lower uncertainty.</triage>
  <contracts>State/resource owner, session or connection identity, interfaces and compatibility.</contracts>
  <checks>Supported commands and cases, platform, expected observations, build directory, reusable evidence.</checks>
  <validation>Fresh or reused result; command, source SHA/dirty state, scope, platform/tool versions, outcome and receipt.</validation>
  <findings>Kind, concrete trigger, affected contract, disposition, evidence and next action.</findings>
  <handoff>Changed files, tested source state, outcomes, limits and the next unfinished item.</handoff>
</work_record>
```

At each integration checkpoint, update rather than duplicate the record. Classify
findings as **defect**, **contract gap**, **acceptance gap** or **preference**, and
record whether each is open, fixed and verified, deferred with a reason, or
rejected with evidence. A source fix with missing required acceptance remains an
acceptance gap. Transfer these dispositions into the PR/handoff; preserve concise
sanitized evidence in `evidence/` and detailed logs under `build/`.
For reused results, preserve their original revision and explain why their tested
inputs still match; link the receipt instead of copying its full contents.
When a session ends, the record names the next unstarted item in the
[blocks the current release](docs/architecture.md#blocks-the-current-release)
tier whose dependency is closed and the concrete blocker when one stops it; a
session does not end while such an item remains unstarted (see
[AGENTS.md](AGENTS.md#closeout-discipline)).

### Task sizing and independent PRs

Score the task's uncertainty and coupling, not its line count or the worker's
self-reported confidence. Record **difficulty**, **release relevance** and
**dependencies** in the existing work record. This is a routing judgment, not a
new numerical quality gate or an automatic promise that a model can finish it.

| Difficulty | Evidence before delegation | Default path |
| --- | --- | --- |
| D1: mechanical or explanatory | Exact desired result, small file allowlist, no behavioral contract change; text/format checks are sufficient | Worker completes and verifies one focused change, then opens an independent ready PR when publication is in scope. Do not invent behavior tests for wording. |
| D2: bounded behavior | Known owner and failure, stable interfaces, deterministic focused checks, reversible implementation | Worker owns implementation, tests and the ready PR. Examples include a known scheduling defect or validation within an existing launch contract. A small authentication or persistence patch is not automatically D2; its full failure/side-effect boundary must be understood. |
| D3: coupled change | Multiple owners, protocol/persistence or package lifecycle changes, material unknowns or dependent PRs | Coordinator agrees the shared contract and divides it into verifiable slices; workers implement and can publish the independent slices. Integration and cross-version checks remain explicit. |
| D4: architectural or qualification uncertainty | Ownership is unsettled, or decisive evidence requires native/package/hardware/provider behavior not yet exercised | Delegate bounded investigation and probes first. Record the missing evidence, settle the contract, then rescore implementation slices. Do not mark the whole task complete because a source-only worker passed. |

Release relevance is independently **release blocker**, **parallel polish** or
**deferred feature**. A D1 defect can block release; a difficult feature can
remain outside it. Dependencies name a concrete contract, source baseline or PR,
not a person or a requirement to finish every other branch. Reassess difficulty
when investigation reveals a new owner, side effect, migration or missing oracle.

Give a worker the finish line, file scope, committed baseline, shared contracts,
permitted tools/network use, the pre-dispatch check plan and PR destination. Under an
authorized PR task, a D1/D2 worker may commit only its verified scoped files,
push its own branch to `RESMP-DEV/lapis`, and open or update one ready PR with the
template, evidence and remaining limitations. Use the same branch for review
repairs. The worker runs the allowlisted cases and a follow-up only when an exact
failure diagnostic identifies a case inside the assignment; it does not expand to
unrequested full discovery, desktop, sanitizer, GUI, simulator, package, provider,
credential, signing or release gates. An out-of-scope review repair returns to the
coordinator for rescoping. No merge, release, unrelated staging or expanded
production access is implied. If its harness cannot publish, hand off the checked
commit/diff for publication without holding up other work.

Reviewers inspect the actual diff and receipts; worker completion or a green
provider label is not approval. These PRs can wait for review independently of
the release track. Only included changes, actual dependencies and unresolved
release blockers gate the candidate. Known required checks or acceptance still
apply; do not label an unverified implementation ready simply to clear a queue.

### Quality review checkpoints

Reviewers apply these checks to the affected boundaries. These are explicit manual
review rules, supported by behavior tests where useful; no automated architecture
gate is implied.

| Boundary | Review question and expected evidence |
| --- | --- |
| Module and state ownership | Does the existing owner still make the decision? Declare direct build dependencies, keep adapters independent, and give an extraction a concrete consumer. Avoid parallel registries, provider strings in shared policy, and duplicate sources of derived state. |
| Async work and persistence | Capture session/host/generation identity before suspension; validate it before mutation, persistence, deferred cleanup and follow-up work. Check A-to-B-to-A changes and unchanged-identity updates. Cache keys must distinguish complete owners; private task handles stay private. |
| Resources and failure paths | Bound active work, queued work and retained state separately. Check acquisition/start failure as well as normal completion. Preserve the original failure and release only owned resources. Exercise successful cached decisions as well as refusal/retry paths. |
| Test value and isolation | State the observable behavior each new case adds. Reuse shared fixtures without deleting distinct layer contracts. Await a trigger and completion for stale-response assertions; use a removed-fix control when a race test's sensitivity is uncertain. Give concurrent probes private build/runtime artifacts and clean them on setup failure. |
| Evidence and integration | Bind results to tested inputs and scope. Reject empty success, stale passing receipts and unreachable assertions. Retain unresolved native-platform and sanitizer limitations, and reconcile overlapping PR/local changes before integration. |

When creating or changing a verification runner, invalidate the previous output
receipt before attempting checks. Setup, compilation and execution failures must
leave a failing result or no current receipt, never an earlier pass.

If a rule would only be checked by asserting that its wording appears in this
file, use the manual review checkpoint instead. Mechanical standards belong in
the existing formatter, analyzer or quality runner; new tests should detect a
behavioral failure or recovery gap.

## Code standards

This section is the shared coding standard for people and agents. Architecture
owns component/protocol contracts; this guide owns development and verification
procedure; executable configuration owns mechanical style. Apply the same rules
to new code and the code you change. Avoid repository-wide renaming or formatting
mixed into a behavioral repair, especially while other contributors have work in
progress. An established Qt convention is not a reason to rename the core, or
vice versa.

| Area | Standard and authority |
| --- | --- |
| Text and editors | `.editorconfig`: UTF-8, LF, final newline, spaces. Language formatters take precedence for layout. Use a backslash for an intentional Markdown hard break; the whitespace check rejects trailing spaces. |
| C++ / Objective-C++ | C++20; `.clang-format` owns four-space indentation, 100-column wrapping and include layout. `.clang-tidy` and `cmake/ProjectOptions.cmake` own analyzer and warning policy. Include the headers that declare the facilities used. Keep platform imports in platform files. |
| Python | Python 3.11+, standard library unless a dependency is explicitly adopted. `ruff.toml` owns lint/format settings, including the existing 88-column baseline. Use explicit `--config ruff.toml` to avoid inheriting another workspace's settings. |
| Qt / QML | Follow Qt's camelCase properties, signals and slots at the Qt boundary; preserve the surrounding core naming convention elsewhere. Keep declarative bindings as the source of derived UI state, and route session/input decisions through the existing C++ owners. There is no enforced QML formatter/linter gate yet; QML changes require the desktop and capture checks below. |
| Build targets | Every first-party target links `lapis_project_options`. Keep vendor flags local, sanitizers in separate builds, and platform-specific dependencies behind the existing platform boundary. |

### Ownership, failure handling and limits

- Use RAII and move-only wrappers for owned native resources. A raw pointer or
  reference is a borrow unless a framework explicitly owns it; document that
  ownership at the declaration when it is not obvious. Qt parent ownership and
  scene-graph ownership must not conflict with independent deletion.
- State the owning thread and handoff for mutable state. Keep blocking process,
  network, disk and parsing work off the GUI thread; bound queues and caches with
  named limits and explicit overflow behavior. Do not replace these boundaries
  with locks, inheritance or custom allocators without a demonstrated need.
  `platform/published_task.hpp` provides explicit C++ publication for one-shot
  callbacks crossing external Qt queues, whose internal synchronization may be
  invisible to sanitizers. Capture owned values and read guarded GUI objects
  only on the GUI thread; publication does not serialize the task bodies.
- Validate external sizes, IDs, paths and protocol state before allocation or
  mutation. Preserve identity/epoch checks, atomic settings writes and existing
  configuration values. Specify units and whether boundary values such as zero
  disable a feature or are rejected.
- Handle exceptions at process, worker and UI boundaries with an actionable
  diagnostic. Broad catches are for cleanup or those outer boundaries, not for
  silently converting failures into success. Cleanup must preserve the original
  error. Assertions do not replace runtime validation of external input.
- For bounded Python subprocesses, pass an argv list and explicit working
  directory, retain partial output on timeout, and clean up only the process
  group created by the fixture. Reuse the existing process helper instead of
  creating another termination policy. Interactive application launches are not
  bounded test jobs. Never assemble commands from untrusted shell text.
- Fix analyzer findings at their source. A suppression must name the narrow rule,
  explain the concrete API constraint next to the code, and cover only that
  statement or target. Do not disable warnings globally to make a check pass.

### Tests, review and evidence

Test observable contracts and failure recovery: lifetime, limits, invalid input,
ordering, persistence and input ownership. Use isolated fixtures, temporary files
and private endpoints; never reuse someone's live agent or shell as a test fixture.
Await observable completion for asynchronous positive assertions. A fixed sleep
is not proof of delivery; a negative observation interval must be labeled and
paired with evidence that its triggering action occurred. GUI checks own the
foreground only for their declared test and run serially across checkouts. Workspace
shortcuts must respect modal ownership; declaring an explicit shortcut context
and testing blocked navigation is part of review for those controls.

Parameterize cases that share setup and assertions, with a named subtest for each
input variant. Preserve each boundary and its failure diagnostic. Similar scenarios
at different layers can remain separate: Qt events test terminal logic, native
macOS events test OS delivery, and service probes test process/transport behavior.
Do not replace transition-specific recovery assertions with one final assertion
that could hide an earlier failure.

Use `just quality` (or `python3 scripts/lapis.py quality`) for the common repository
and Python checks. It checks the instruction symlink and index ignore rule, diff
whitespace, Ruff and Python tests without compiling C++ or starting a GUI. An empty Python suite is
a failure. The receipt records HEAD plus whether the source tree has local changes. Add
every relevant row of the required-check matrix; the common command is not a
replacement for compiled, sanitizer, native-input or live-adapter verification.

A quality review separates a reproducible defect, an unenforced convention, and
an optional preference. Record the smallest repair, affected contract, useful
validation and disposition for each actionable finding. Preserve failed receipts;
state exactly which command and revision passed on rerun. Current runs, historical
receipts, skipped checks and unmeasured claims are different evidence. A new
standard needs an enforcement mechanism or an explicit manual review rule; do not
present prose-only rules as an automated gate.

## Contribution and PR procedure

1. Inspect `git status --short` and choose one coherent change within the assigned
   feature or maintenance scope. Work on a branch from `main`; preserve unrelated work. Discuss
   architectural changes before expanding implementation, and record decisions
   in `docs/architecture.md` rather than adding another plan.
2. Implement the smallest reviewable result. Keep refactors separate when they
   can be reviewed independently; include necessary tests and documentation with
   the behavior they describe. Use the checks below for the affected scope.
3. Open a ready-for-review PR against `main` (unless a draft was requested) using the
   [PR template](.github/PULL_REQUEST_TEMPLATE.md). Write a concrete title describing
   the result. Explain the problem and resulting behavior, relevant design choices,
   exact checks and outcomes, and remaining risks. Link an issue when one exists;
   an issue, special branch prefix or conventional-commit prefix is not required.
4. Collect review coverage for the actual PR head: invoke the applicable
   reviewers and verify delivery rather than assuming installation covers it.
   Address complete thread-aware feedback together: fix valid findings, rerun
   affected checks, and reply with evidence before resolving threads; explain
   duplicate, stale or inapplicable findings instead of ignoring them. Refresh
   review state after changing the head, and record unavailable reviewers in
   the handoff. Optional reviewer unavailability is neither approval nor a
   merge gate.
5. Before merge, confirm checks and reviews apply to the current head, resolve
   valid findings and conflicts, and satisfy required CI, repository protection
   and human approvals. Report unavailable reviewers in the handoff. Templates
   standardize submissions; they do not enforce these gates in GitHub.

`scripts/grok_review.py` is an optional, on-demand read-only reviewer; its usage,
trust model and limits are documented in the script. Nothing in this repository
installs or schedules it: `review` runs when you invoke it, and the periodic
watcher is a deliberate local install. The configured pull-request review CLIs
are coderabbit and ocr, named in the shared cross-tool review policy.

Keep the PR description current as scope changes. Use `Change`, `Validation` and
`Risks and follow-up`; a small change needs only a sentence or two plus its checks.
For visual changes include useful screenshots/captures; for performance changes
include matched measurements or state explicitly why a claim is still unproven.

Keep Markdown concentrated in the README, architecture, this guide and agent
instructions. Update those documents in place.
Keep reproducible tooling in `scripts/` or `tools/`, sanitized receipts in
`evidence/`, raw builds/logs in ignored `build/`, and local session state in ignored
`runtime/`. Never include credentials or private transcripts. Preserve `.sindexer/`
in `.gitignore` and the relative `CLAUDE.md` symlink to `AGENTS.md`.

### Fast iteration

Start with the changed behavior and reuse verified dependency builds while iterating.
Before handoff, run the rows the [required-check matrix](#checks) names for the behavior
this change touches; those rows plus `just quality` are the complete verification tier.
Rerun a broader check for a change to the behavior it covers, a failure, or an unresolved
concern, and reuse an unaffected result under the
[selection and result-reuse rules](#selecting-checks-and-reusing-results). Do not rebuild
the engine comparison for adapter-only work. Any optional check omitted before handoff must
be named explicitly alongside the evidence it would have provided. Required CI,
repository protection and unresolved correctness findings still govern merges.

### Long-running work

Keep slow work bounded and observable; a silent command is not necessarily stuck.
Operation timeouts and diagnostic checkpoints are not an overall project time
limit. Continue authorized implementation and verification through those
checkpoints; diagnose, resume or replace stalled operations without treating
elapsed time as a reason to declare incomplete work finished.

1. Before a substantial build, investigation or delegated task, state its scope,
   acceptance command, expected duration when known, and diagnostic checkpoint.
   Distinguish a cold dependency build from a cached run. Set a finite command
   timeout appropriate to the workload and retain logs under `build/`.
2. During interactive work, provide a concise update at least every sixty seconds:
   elapsed time, evidence of progress, remaining work and the next checkpoint.
   Use asynchronous commands so a long build does not prevent updates.
3. Diagnose when a task exceeds twice its estimate, or after ten minutes if no
   estimate exists. Inspect process/child state, CPU activity, log growth, output
   artifacts and provider status. Report whether it is progressing, waiting on a
   known dependency, or stalled; elapsed time alone does not prove a hang.
4. At that checkpoint, freeze scope. Continue a progressing task with a revised
   estimate and another bounded checkpoint. For a stalled task, preserve logs and
   partial work, stop only the owned process group, and verify children stopped
   before retrying or handing its files to another worker. Do not launch duplicate
   builds into the same directories.
5. Retry only after identifying a concrete change to the failing conditions.
   After two attempts fail for the same reason, stop repeating that approach,
   report the evidence and choose a smaller diagnostic or an alternative. Continue
   independent authorized work; do not quietly extend the milestone to chase a fix.
6. If required validation remains blocked, report the completed work, missing check,
   cause, evidence path and next action. Preserve a reviewable checkpoint and keep
   its status incomplete. Never describe a timeout or skipped check as a pass.

## Setup

On macOS, run `brew bundle --file Brewfile`. Run
`python3 scripts/package_macos.py qt` once before any build: the session service
and the Claude adapter require Qt 6.11.2 exactly in every build, including the
headless one, and the Brewfile lists no Qt formula because Homebrew's unversioned
ones cannot satisfy the exact version plus Vulkan requirement (see
[Desktop preview](#desktop-preview)). Xcode or its command-line tools must
provide an SDK. Python 3.11+ runs the verification scripts without extra packages.
`just` is an optional command shortcut. The common quality command requires Ruff,
which the Brewfile installs; `brew install just` is optional. The root
`ruff.toml` fixes the rule set; record the installed tool version when comparing
results or adopting a changed formatter. Missing Ruff fails the quality command.

The runner locates Homebrew LLVM without editing shell PATH or replacing Apple's
compiler. Set `LAPIS_LLVM_BIN` to another LLVM installation's `bin` directory to
select it explicitly. Keep clang++, clang-tidy, clang-format, and clangd from
the same LLVM installation. A selected installation must provide all four
executables; the runner refuses to fill gaps from PATH.

On Linux, install LLVM, Cppcheck, CMake, Ninja, a C++ standard library, and Python
through the platform's package manager; optionally install ccache. Qt 6.11.2 is
required there as well, because the session service and the Claude adapter link
Qt 6 Core and Network in every build; provide the pinned SDK under
`build/deps/qt/6.11.2/gcc_64` (see [docs/build.md](docs/build.md)). Headless engine
build/replay has been exercised in an Ubuntu 24.04 ARM64 container. Session,
desktop and GPU behavior remain unqualified there. CMake accepts macOS and Linux
targets; sanitizer presets require a Clang/GCC toolchain.

### Terminal dependency

The normal build includes the production terminal adapter. Bootstrap the pinned
Ghostty library once, then run the checks; the launcher finds the resulting
prefix by itself, so nothing needs exporting:

```sh
python3 scripts/lapis.py bootstrap   # builds Ghostty and reports readiness
python3 scripts/lapis.py check
```

`bootstrap` runs the same probe and prints the prefix it produced. To select a
different prefix explicitly, set `LAPIS_GHOSTTY_PREFIX` before running any
launcher command, or pass `-DLAPIS_GHOSTTY_PREFIX=...` to CMake directly.

CMake accepts the same setting as `-DLAPIS_GHOSTTY_PREFIX=...` and retains it in
its cache. It checks the adjacent successful probe receipt against the source
manifest; this is build provenance, not a cryptographic attestation of the local
archive. Reuse that prefix across development and sanitizer builds. Ghostty runs
in Zig ReleaseSafe mode; ASan/UBSan instruments the C++ adapter and tests.
No network download occurs during CMake configuration. Other bootstrap hosts
remain unqualified; the existing pins cover macOS and Linux ARM64.

### Desktop preview

Install the macOS Brewfile dependencies and bootstrap Ghostty above. On macOS,
build that Qt once with `python3 scripts/package_macos.py qt`: it is the canonical
local setup and produces Qt 6.11.2 with Vulkan under `build/release/qt`. The
official prebuilt Qt has no Vulkan, and Homebrew's unversioned formula cannot
satisfy the exact 6.11.2 plus Vulkan requirement. The desktop requires **Qt 6.11.2
exactly**, Vulkan headers and loader, and MoltenVK (1.4.2). CMake pins no Vulkan
version; 1.4.357.0 is the version recorded in `evidence/vulkan-probe.json` (a
dated observation from 2026-09-18), and Homebrew now provides 1.4.363.0.
Homebrew formulae move; a newer Qt installation deliberately fails the CMake
version check until that version is evaluated. Every build depends on Qt:
`adapters/claude` and `services/session` are added unconditionally and require
Qt 6.11.2 exactly, so the headless check needs the same SDK as the desktop
build. Only the desktop's GUI, QML and Vulkan modules are optional. Check the
built SDK with
`build/release/qt/bin/qmake -query QT_VERSION` (expected: `6.11.2`), or run
`python3 scripts/lapis.py doctor`, before configuring. If `CMAKE_PREFIX_PATH`
already selects another Qt, unset it so the built SDK is the one selected. See
[Build the Mac app](#build-the-mac-app) for the release context. `just desktop`
uses an optimized build with symbols;
`just run` opens `build/desktop/apps/desktop/lapis_desktop.app`; `just run .`
hands the folder to a lapis already holding the checkout's workspace, or opens
one on it ([the outside-in entry](architecture.md#the-outside-in-entry)). The app locates its
service using the build path; copying the bundle alone is not a portable install.

For a repeatable visual/input check:

```sh
python3 scripts/lapis.py smoke    # writes build/window.png

# Equivalent direct invocation, including an explicit new session:
# build/desktop/apps/desktop/lapis_desktop.app/Contents/MacOS/lapis_desktop \
#   --new-session --smoke-input --capture "$PWD/build/window.png"
```

This opens a real window, clears a harmless partial command with Control-U, sends
a unique `printf` marker and `stty size` through Qt key routing (including
Alt-B/Alt-D shell word editing), waits for the
service snapshot, captures the window, and exits. `--compact` tests 980×700 logical
pixels. Record the capture device pixel ratio and distinguish physical image
coordinates from Qt logical coordinates. The shell survives the capture process.
Keep captures private under `build/` unless reviewed for terminal content. This
is functional acceptance, not an input-latency benchmark. Serialize every GUI
check across worktrees; an offscreen or headless result never counts as
native-display qualification. The two CTest GUI suites share `qt_gui` as a
resource lock within one invocation; separate invocations still need explicit
coordination. For renderer changes, run `terminal-render` against the previous
renderer and the proposed change: a valid baseline failure must identify a
pixel/layout assertion after window and snapshot preconditions pass.

Normal launch restores machine-local window geometry and does not force a screen.
`--screen <text>` is an explicit capture/qualification override. Routine UI
iteration uses `just ui-review` or the existing background fixtures
on the current capable checkout. macOS is the active target; use Linux virtual
displays only when Linux is explicitly selected, using
`uv run --no-project python scripts/lapis.py linux-gui`. Native foreground checks run
serially under the session's existing authorization, and their evidence stays
separate from offscreen results.

### Keybindings and layout

`lapis.json` stores appearance and optional keybinding overrides. Empty overrides
use platform defaults. Command-R on macOS reloads it. The product has one terminal
stage, a sidebar listing every category's agents, and an optional agent strip
under the stage; no tab row, preview layout picker or tiling; the stage shows
the category's selected agent. `previewsVisible` shows the strip
(default off); the `togglePreviews` action has no default key.
`harnessArguments` maps a harness id (`codex`, `claude`, `grok`, ...) to literal
arguments added when lapis starts a new agent of that harness; each agent's
arguments are saved with it because they are part of its launch fingerprint.
The committed `lapis.json` holds defaults only (see
`scripts/tests/test_tracked_config.py`).

- macOS: Command-Option-left/right or Command-Shift-up/down changes category;
  Command-Shift-[ / ] moves through the sidebar's agents, across categories. Command-1 through 4
  selects a category.
- Command-T starts the new-agent form; Command-N (or the + under the categories) starts
  the category form.
  Command-Shift-P opens the searchable, scrollable Commands palette. Command-B
  toggles the sidebar; `sidebarVisible` persists in `lapis.json`. Command-V remains paste.
  Command-comma opens Appearance. Command-W (`closeAgent`) closes what is in
  front: the side terminal's panel, else the focused agent (confirming first
  while it may be running), else, with no agent in the category, the window.
  Command-Shift-W (`closeWindow`) and the close button hide the window while
  lapis keeps running, and the Dock icon brings it back; Command-M
  (`minimizeWindow`) minimizes. Command-Q quits the GUI. The intended service
  lifetime is independent, but macOS 27 can terminate GUI-spawned services with
  the app's coalition; see the [production delivery order](docs/architecture.md#production-delivery-order).
  Do not promise quit/update survival until that platform gate is qualified.
  `detachWindow` still works when configured but has no default key.
- Command-O (`resumeConversation`) lists past Claude Code and Codex
  conversations and resumes one as a new agent. ``Command-` `` and ``Control-` ``
  (`toggleTerminal`) show and hide the side terminal; Command-~
  (`chooseTerminal`) picks its machine. On the Mac a local key monitor takes
  ``Command-` `` before AppKit's window cycling. With no agent open, the home list
  holds the keyboard. Appearance lists every action's keys.
- Linux uses Control-Shift-based counterparts, with Alt added for the category
  arrows and new-category creation. Bare terminal Control chords remain
  terminal input.

Each action takes a string or a list of strings, so several chords can share one
action. Qt names the macOS Command key `Meta`; write `Meta+` (or `Ctrl+` for
portability) rather than `Cmd+`. A missing or malformed file falls back to the
built-in defaults and reports the problem instead of failing to start, and the
window logs the path it read. Invalid shortcut strings are diagnosed and omitted;
valid entries in the same list still apply. A known action with no valid entries
(including an empty list) retains its defaults. Ordinary shortcuts can use Qt
multi-chord sequences, but `openSettings` accepts only single chords because its
modal-safe event filter handles one key press at a time. Workspace navigation,
layout toggles, and config reload shortcuts are disabled while Appearance is open.

Appearance settings offer coordinated palettes (including OLED black, whose
resting surfaces are all `#000000`), border/motion treatments,
three chrome densities and the terminal font. The Command color theme is the
default. `terminalFont` holds an optional `family` and a `size` of 10–32 pixels
(default 14); omitting `family` uses the platform fixed-width font, and an
unavailable or proportional family falls back to it. The same family is used for
machine readouts in the window. Enter a size directly in Appearance or use the
plus/minus controls; Enter or focus loss applies a valid size, while invalid
values restore the saved size. Existing saved sizes remain unchanged. These choices persist
atomically in `lapis.json`; category/session identities and window geometry live
in private local runtime files. Legacy layout values can still be read for config
compatibility but do not reintroduce preview panes or change the single stage.
Category bindings now operate on categories; agent bindings operate only within
the selected category. Opening a modal, composing text or pasting prevents
workspace navigation from redirecting the input.

Command-Left and Command-Right inside the terminal move to the start and end of
the line, matching macOS editing. The terminal translates them to the Ctrl-A and
Ctrl-E sequences that interactive shells already implement, so line editing stays
with the shell rather than being reimplemented in lapis. Command-Backspace and
Command-Delete likewise send Ctrl-U and Ctrl-K (delete to line start or end).
Every other Command combination stays available to the window. Command-R reloads
`lapis.json` in place; key handling compiled into the terminal needs a rebuild
and relaunch, which leaves running agents untouched.

The macOS app sets `QT_MTL_NO_TRANSACTION=1` before Qt initialization. On this
Qt/MoltenVK combination, the default transaction layer emitted five-second display
lock warnings; the plain CAMetalLayer path passed threaded Vulkan capture without
them. Recheck this version-specific workaround on Qt upgrades. The app verifies
Vulkan selection at runtime instead of accepting a silent fallback.

Qt Core/Gui/Network/Qml/Quick/QuickControls2 are dynamically linked under the open
source LGPLv3 option; commercial licensing is an alternative. Redistribution must
retain notices, meet the source/relinking requirements and audit the actual bundled
modules/dependencies. MoltenVK and the Vulkan headers/loader formulae report Apache-2.0;
verify their complete bundled notices before redistribution. Qt, Vulkan and Ghostty packaging/SBOM provenance are unfinished;
no distributable binary is published by this checkpoint.

Use the [desktop sanitizer procedure](#desktop-sanitizers) for PTY, transport,
renderer and UI lifecycle changes. Keep ASan and TSan separate. Vendor Qt/MoltenVK/Ghostty libraries are not instrumented
by these C++ presets; a passing test is not coverage of those implementations.

### CLI integration qualification

The shell launch specification is `$SHELL -i` in the checkout. If `SHELL` is unset,
lapis uses the account login shell. Workspace first use offers
**Session → Create or adopt…**; subsequent opens reconnect using recorded
identities and never create replacement processes. In explicit single-session
mode, `--new-session` starts and `--discover` adopts a service. Both flags are
mutually exclusive and unavailable in fixture mode.
Use `--socket PATH --cwd DIRECTORY -- PROGRAM ARG...` for that explicit launch.
Arguments are literal; use `--` to separate lapis options from the child's options.
A program before `--` goes with an agent mode's option or a qualification;
without either a word there is the folder to open (`lapis .`), for the
[outside-in entry](architecture.md#the-outside-in-entry).
Repeat the same launch without `--new-session` to reattach; changing executable/argv/cwd on an occupied
endpoint is rejected. A socket parent must be owned by you and private (0700).
Existing directories/files are not repurposed. The launcher creates a missing
default runtime directory privately and rejects a symlink, non-directory,
wrong-owner directory, or any mode other than 0700 without changing permissions.
Choose an explicit private socket path or repair the directory
deliberately before launching. `doctor` applies the same validation without
creating or changing the directory; an absent default is reported as ready to
create on first launch. Logs are written beside each
socket as `<socket>.log`. The default endpoint is `runtime/desktop-v6.sock`;
old v1/v2/v3/v4/v5 sessions stay untouched. The `<socket>.session` hint is a private 0600
regular file containing session ID, epoch and launch fingerprint. A missing or
corrupt hint disables implicit attachment. Explicit discovery can replace corrupt
contents in a safe file; unsafe modes, symlinks or hardlinks require repair first.
The service identity is always checked live. After the service ends, choose Start
new session explicitly; an occupied endpoint will be rejected, preserving its child.

Run `just cli-check` for isolated service and GUI fixtures. Disposable backend
executables also check Codex argument forwarding, delayed listener readiness, and
normal/crash exit diagnostics without exposing raw stderr. These cases do not
start model turns. For the optional installed Codex test:

```sh
python3 scripts/check_cli_launch.py --desktop --codex \
  --output build/cli-launch-check/codex.json
```

The optional test waits for the owned PTY to disable canonical input and echo
before sending navigation input; its early banner alone is not a readiness signal.
It uses the current Codex configuration with no extra backend-selection flags and types
only an unsubmitted test marker, exercises navigation/paste/resize, captures normal
and compact windows, reattaches to the same child, clears the draft with Ctrl-C,
and quits from the empty composer with Ctrl-D.
It does not send Enter or start a model turn. Service IPC drives those Codex inputs;
the separate shell smoke drives Qt key events. No physical-key, IME or attention
claim follows. Logs/captures stay in a unique directory beside the receipt; runtime
sockets use a fresh private directory. The [launch receipt](evidence/cli-launch.json) and
[reconnect receipt](evidence/session-reconnect.json) delimit the exercised scope.

Read-only Codex inventory can be repeated without starting a model turn:
`codex --help` and `codex features list`. Help and feature output advertise
interfaces; they do not verify TUI behavior, notify delivery or permissions.
Record selected CLI options and the binary hash alongside a receipt when
qualifying the Codex route.

For additional CLI acceptance runs, use a dedicated service/socket and test
directory. Record the lapis revision, Codex
hash, working directory, launch arguments and whether the backend is local to the
TUI or shared. Exercise text/navigation, literal paste, alternate-screen behavior,
resize, interrupt, GUI detach with continuing output, reattach to the same child
and screen, and explicit exit. Distinguish service death from GUI detachment.
Keep raw output/captures private under `build/` and socket/state under `runtime/`.
Do not use `--smoke-input` while Codex is running: that probe sends shell commands.

The no-prompt check clears its draft with Ctrl-C, verifies the cleared screen,
then uses the empty-composer Ctrl-D quit shortcut. It submits no model prompt.

Start with a no-prompt TUI check. A later real input/approval fixture needs a
declared provider/model, bounded turn deadline and explicit test approval policy.
Check the effective runtime route and actual request/response/continuation;
neither a TUI screenshot nor a schema export passes that acceptance. Keep hooks
scoped to the fixture and leave the user's shared daemon/configuration intact.

Use `just check` and `just desktop` for changes to the launch path. The existing
focused cases can also be rerun with:

```sh
ctest --test-dir build/desktop -R '^(launch-spec|pty-process|local-protocol)$' --output-on-failure
```

Those CTest cases cover launch validation, the PTY primitive and framing.
`check_cli_launch.py` covers the full detached service, and `--codex` adds the
installed TUI.
Run lifetime/parsing and lifecycle cases in separately configured desktop-enabled
ASan/UBSan and TSan builds as described above; check `ctest -N` in each build to
confirm the intended cases exist. A default headless sanitizer pass is insufficient.
Point `check_cli_launch.py --build-dir` at each instrumented desktop build to test
its actual service. Run GUI checks one at a time: focus changes from another test
can pause the attention cue and invalidate a timing assertion.

The PR #2 repair passes all seven desktop CTest cases under ASan/UBSan and
TSan, with `QSG_RENDER_LOOP=threaded`, plus the instrumented service harness.
The earlier `TerminalSurface` construction/render reports are resolved by an
explicit mutex handoff of owned immutable render state. No suppression was added;
the render callback no longer reads a GUI-owned `QPointer`, snapshot or preedit.
The [repair receipt](evidence/pr2-review.json) records the tested source and scope.
Vendor Qt/MoltenVK/Ghostty remain uninstrumented; this does not establish race
freedom inside those libraries or physical input-to-presentation performance.

### UI tuning and debugging

After `just desktop`, use `just ui` for an isolated synthetic workspace. It never
constructs a live service connection or sends shell input. Edit
`apps/desktop/qml/Main.qml`, then select **Preview tools → Reload interface**; no C++
rebuild is needed. A load error retains the working view, marks the preview control
and exposes diagnostics in its tooltip and stderr. Normal launches use bundled
QML; rebuild with `just desktop` to include edits there.

The menu describes each effect beside its action. **Show one alert** highlights
the third terminal; **Show two alerts** highlights the second and third.
**Clear one alert** clears the third terminal, while **Clear all alerts** removes
every alert. New alerts pulse twice and remain marked until cleared. **Repeat the
same alert** verifies that an existing alert does not pulse again. Clear it first
to replay the pulse. **Disable animations** uses steady markers; the macOS Reduce
Motion setting also enables it, sampled at startup and app activation. These are
synthetic events, with no agent response or approval attached. Manual navigation
and configurable shortcuts work over these fixtures and retained live sessions.

Run `just ui-check` for five captures and seven expected-failure cases. Artifacts
and a receipt go under `build/ui-preview-check/`. For an individual capture:

```sh
build/desktop/apps/desktop/lapis_desktop.app/Contents/MacOS/lapis_desktop \
  --ui-preview --scenario two --capture "$PWD/build/two.png" \
  --trace "$PWD/build/two.json" --capture-delay 2000
```

Use `--compact` for 980×700 logical pixels, `--reduced-motion` for a steady cue,
and a shorter capture delay to sample the pulse. The normal requested size is
1400×960; the window manager may constrain it. Captures wait for a rendered frame
and fail within 15 seconds plus the configured capture delay. Traces include focus ownership, pane/card geometry,
request state and bounded GUI-thread `frameSwapped` observations. Signal delivery
includes scheduling overhead: these are neither physical presentation nor input
latency measurements. The short post-pulse idle observation is not a CPU/GPU load
benchmark. Capture timing targets remain provisional.

`just ui-debug` opens LLDB with the isolated source-QML fixture. For example:

```text
breakpoint set -n lapis::desktop::AppWindow::load
run
bt
continue
```

Launch/break/inspect/resume and separate `xcrun lldb -p <preview-pid>` attach,
`bt`, `detach` were exercised on this Mac. Use the actual preview PID; the service
is a separate process. Capture native stacks and Qt diagnostics separately from
terminal content. `just desktop` already produces symbols. Preview reload/attention
cases also run under the desktop-enabled ASan/UBSan preset; vendor libraries remain
uninstrumented. See the [receipt](evidence/ui-preview.json) for exercised scope.

The older `--smoke-input --capture` command above attaches to the real one-client
service and types into its shell. Use it only with a dedicated test session;
`--ui-preview` deliberately rejects that combination. Debugging starts from a
reproducible symptom; a screenshot alone does not establish an application defect.

### Build the Mac app

`scripts/package_macos.py` makes the downloadable `lapis.app` and its DMG on an
Apple silicon Mac with Xcode, Homebrew's `vulkan-headers` and `molten-vk`, and a
bootstrapped Ghostty build. Everything goes under ignored `build/release/`.

The canonical app icon is [assets/lapis.svg](assets/lapis.svg): the silk
Cabochon with an ultramarine dome, white six-ray star and raised rim. To
regenerate its checked-in Mac ICNS, iPhone PNG, in-app LapisMark and website
SVG/PNGs, run
`python3 scripts/package_macos.py icon` on macOS with `rsvg-convert` installed
(`brew install librsvg`; exercised with librsvg 2.63.2). This build tool adds no
application runtime dependency. The command renders every Mac size from vectors
and writes source/output hashes to `build/release/icon/receipt.json`.
The command stages all outputs before replacing any asset and publishes the
receipt last. A handled publication failure restores previous bytes and metadata
and removes newly created outputs. If restoration itself fails, the error names
the retained recovery copy. Replacements are atomic per file; abrupt process
death or power loss can leave a mixed set.
Preserve the SVG's `tile-edge`, `tile-face`, `cabochon` and gradient IDs: the
iPhone export uses the tile bounds and background color for an opaque square,
leaving corner masking to iOS. The Mac and website retain the SVG's existing
margin and rim, without an additional crop or mask.

```sh
uv run --no-project python scripts/package_macos.py qt       # once: Qt from pinned source
uv run --no-project python scripts/package_macos.py app      # build, bundle, sign
uv run --no-project python scripts/package_macos.py verify   # release checks
uv run --no-project python scripts/package_macos.py notarize --profile NAME
uv run --no-project python scripts/package_macos.py verify --notarized
```

The official Qt binaries have no Vulkan and Homebrew's need macOS 26 and a
dozen more libraries, so `qt` builds qtbase, qtshadertools, qtdeclarative,
qtsvg and qtmultimedia 6.11.2 from their pinned archives with Vulkan on, bundled
third-party code, and arm64 for macOS 14. Qt Multimedia plays through macOS's
AVFoundation backend only: its FFmpeg, GStreamer and spatial-audio features are
off, so no FFmpeg build (Homebrew's is GPL) is linked or carried. The app build (`LAPIS_PACKAGE=ON`) compiles in no path from
the build machine: it keeps its data in `~/.lapis`, runs the session service
beside its executable, and loads the bundled MoltenVK directly. `app` signs with
the keychain's one Developer ID Application identity (or `LAPIS_SIGN_IDENTITY`)
and the hardened runtime. `notarize` needs a notarytool keychain profile, made
once with `xcrun notarytool store-credentials NAME`, and staples the app and
then the DMG.

For local packaging qualification without a Developer ID identity, use
`LAPIS_SIGN_IDENTITY=- python3 scripts/package_macos.py app`, then
`python3 scripts/package_macos.py verify`. This produces an ad hoc signed bundle
under `build/release/stage/`; it does not establish distribution signing or
notarization. Record the signing mode with the result.

`verify` fails the release when a binary is not arm64-only, needs a macOS newer
than 14, links anything outside the bundle or the system, or holds the build
machine's user name, host name or Homebrew path (add more with
`LAPIS_SWEEP_TERMS`). It also creates a Vulkan instance on the bundled MoltenVK,
asks the windowless host for its harnesses, and starts the app through launchd,
as the Dock does, to confirm it takes the login shell's PATH. None of these opens
a window; a window launch of the packaged app is a separate, scheduled check.
The app build also bundles Sparkle (pinned by SHA-256) for updates; its
feed is the `appcast.xml` a release attaches. The update key is created once
with `build/release/sparkle/bin/generate_keys`, which keeps the private half in
the login keychain and prints the public half, saved in
`apps/desktop/macos/update-public-key.txt`. Back the private key up
(`generate_keys -x FILE`, then store the file somewhere safe and delete it):
without it, installed copies cannot verify later updates.
`notices` regenerates `third_party/qt/NOTICES.txt` from the Qt build's SBOM and
`third_party/moltenvk/NOTICES.txt` from MoltenVK's pinned revisions; rerun it
when either version changes. After the DMG is stapled, run
`package_macos.py appcast --tag vX.Y.Z`; it renders the deterministic
`appcast.xml` that candidate gate receipts must bind. `release --tag vX.Y.Z`
(add `--draft` to review first) refuses a DMG without a stapled ticket, a
pre-existing qualified appcast, complete candidate gates, or a commit not yet
pushed, then creates the GitHub release with the DMG, `appcast.xml` and the
Qt source archives. The download page source in `site/` is repository content;
GitHub Actions are disabled, no Pages site is configured for this repository,
and any future publication needs its own reviewed and locally qualified
procedure rather than a workflow.

## Checks

Run from the repository root:

| Command | What it checks |
| --- | --- |
| `just quality` | Repository contracts, diff whitespace, Python lint/format across `apps`, `scripts` and `tools`, and unit tests; no GUI |
| `just check` | Compiler warnings as errors, CTest, format, clang-tidy, and Cppcheck |
| `just asan` | CTest with AddressSanitizer and UndefinedBehaviorSanitizer |
| `just tsan` | CTest with ThreadSanitizer in a separate build |
| `just verify-tools` | Known-bad fixtures must produce specific failure diagnostics |
| `just format` | Apply C++ formatting |
| `just profile` | Optimized build with debug symbols and CTest |
| `just desktop` | Optimized desktop/service build, PTY/transport/UI cases and static checks |
| `just run` | Open the previously built live shell window |
| `just ui` / `just ui-debug` | Isolated source-QML fixture, directly or in LLDB |
| `just ui-review` | Focused build and background workspace UI, shortcuts and terminal-input checks; no OS focus or pointer changes |
| `just ui-check` | Native bounded isolated captures, attention state and expected failures |
| `just cli-check` | Isolated live service/CLI and shell GUI acceptance |
| `just native-input` | Automated macOS keyboard/clipboard and real Japanese IME through the PTY |
| `just ios-check` | iPhone app UI tests in a headless simulator, synced with a Mac-side client, including real Codex and Claude Code on a fake model |
| `python3 scripts/check_web_engine.py` | Explicit opt-in CEF W0 probe on macOS arm64; downloads/builds a pinned 312 MB standard distribution and never runs as part of `just quality` |

Required coverage accumulates when a change touches multiple areas. Take the
union of the relevant checks; a check satisfying two rows runs once:

| Change | Required validation |
| --- | --- |
| Shared C++ core, public contracts or build configuration | `just check` plus meaningful behavioral cases; add `just desktop` when desktop consumers or configuration are affected |
| Desktop/service-only C++ | `just desktop` plus meaningful behavioral cases; no separate headless run unless shared core/build configuration also changed |
| Memory/lifetime, parsing or process resources | Relevant cases through `just asan` |
| Threading, queues or session lifecycle | Relevant cases through `just tsan`, separately from ASan |
| PTY, local transport or CLI launch | `just desktop`, `just cli-check`, and desktop-enabled ASan/TSan as applicable below |
| QML, rendering or desktop input | `just desktop` and `just ui-check`; live input changes also need `just cli-check` and `just native-input` on the qualified Mac |
| C++ verification runner, compiler/analyzer flags or toolchain | `just verify-tools` plus affected positive check/build paths |
| Test cases or other test harnesses | `just quality` for Python; affected build/CTest cases for C++; exercise the affected runtime probe when its harness behavior changes |
| Session restore, resume records or the registry lock | `uv run --no-project python scripts/check_restore.py` on macOS with the installed Codex and Claude Code; it uses the fake model and leaves nothing running |
| Disk history | `python3 scripts/check_history.py --disk-full` on macOS, plus desktop-enabled ASan/TSan; the disk-full fixture creates and removes its own 32 MiB disk image |
| Python tooling | Focused iteration selects affected Ruff and unittest cases; an assembled integration/release handoff establishes `just quality` (includes Ruff and Python unit tests) unless unchanged assembled-source results are reusable, plus relevant runtime probes |
| iPhone app or gateway (`apps/ios`, `apps/remote`) | `just quality` (includes the gateway suite, with a live service when the desktop is built) and `uv run --no-project python scripts/check_ios_remote.py --codex --claude` on macOS with an iOS Simulator runtime; the gateway suite covers the deck and submit routes that lapis-peers uses |
| Before a release (Mac and iPhone together) | The macOS desktop/native gates above, `just quality` and `just ios-check`, whose Mac-side client stays attached through every UI test and must see and answer the phone. Linux UI qualification remains deferred; run its gate when that port is explicitly selected. |
| Mac app packaging (`scripts/package_macos.py`, `apps/desktop/macos`, `LAPIS_PACKAGE`) | `just quality`, then `package_macos.py app` and `verify` on the Mac; `verify --notarized` for a release |
| Native browser W0 harness (`scripts/check_web_engine.py`, `tools/web_probe/`) | `just quality` for the Python/C++ baseline, focused Ruff/py_compile/clang-format, then the explicit runtime probe on macOS arm64; rerun at least twice when teardown or process cleanup changes |
| Documentation or symlinks only | Verify paths, links and instruction consistency; run `just quality` for shared check/config/instruction changes; no unrelated C++ rebuild |

For focused iPhone UI checks, repeat `--only` to select affected methods in one
build/run, for example `scripts/check_ios_remote.py --only testRotationWhileComposing
--only testSendScreenToMac`. Apply the result-reuse rules below to unchanged
adapter coverage. Simulator cleanup shuts down only the device that this run
booted.

For `AgentSession` or `WorkspaceModel` lifecycle changes, start with the smaller Foundation
check before simulator integration:

```sh
python3 tools/qa/run_history_lifecycle_probe.py \
  --output build/qa/history-lifecycle/receipt.json
```

It compiles the production Swift models on macOS and uses a disposable loopback
HTTP/SSE peer to control old responses, replacement attachments, prefetch,
paging, in-flight input and A-to-B-to-A gateway changes. Preferences and disk
caches are injected into the fixture and remain isolated from the user's state.
It exercises model ownership without a simulator or desktop input. Then
select `testTakenElsewhereThenReopened` and `testScrollingBackLoadsHistory` in the
simulator runner to verify the affected app integration. Reuse unchanged adapter
checks according to the selection rules below.

The CLI launch runner also supports focused cases without starting an installed
agent or desktop window unless explicitly selected and enabled:

```sh
python3 scripts/check_cli_launch.py --list-cases
python3 scripts/check_cli_launch.py --case identity-boundaries \
  --case synchronization-boundaries --output build/qa/cli-ownership.json
```

Listing is inert and needs no build. Repeat `--case` to choose a subset; duplicate
selections run once. Unknown cases and cases missing their required `--desktop`
or `--codex` flag fail before execution and invalidate stale output receipts.
With no selection, the existing full eligible case set runs. Receipts record
the actual cases executed; a subset is not the full CLI gate.

### Claude Code hook qualification

Build with `just desktop`, then run the focused adapter cases and the disposable
live probe:

```sh
ctest --test-dir build/desktop -R claude --output-on-failure
python3 scripts/check_claude_hooks.py --build-dir build/desktop \
  --output build/claude-hooks/live-receipt.json \
  --capture build/claude-hooks/claude-pending.png
```

Run the capture serially with other GUI checks. The live probe launches the
installed Claude Code through the real session service, using an isolated configuration and a harmless permission-gated command.
A disposable project setting explicitly asks for Bash permission; it does not
modify the user's settings or rely on their default approval mode.
It uses the local CCR endpoint and the explicitly selected `zai,glm-5.3` model as
a test fixture; the normal product launch inherits the user's provider and policy.
Run with working local provider credentials. Do not put credentials into arguments,
receipts or version-controlled settings. The probe must retain its failure status
when provider access or hook delivery fails.

Without the router, `--fake-model` points Claude at `scripts/fake_models.py`,
which answers the two fixture prompts with the Bash call and the A/B question,
and spends no model usage. The hooks, terminal and service stay real; only the
model's choice of tool call is scripted. `--claude PATH` checks another installed
build, such as `~/.local/share/claude/versions/<version>`.

Acceptance distinguishes replay from runtime: adapter tests own duplicate,
wrong-session, exact/imprecise retirement, malformed input and transport bounds;
the live probe owns installed-binary identity, actual attention delivery,
terminal-only handling, same-child detach/reattach, and fresh permission delivery
after `/clear` in that same process. GUI tests own the Claude
session option and terminal-only notice presentation. Run `just ui-check` and
`just cli-check` for the assembled launch/UI change. Do not infer hook-history
reconciliation, permission denial or task completion from missing events.

Record the installed version and SHA-256, source revision and dirty state, exact
commands, test scope, and sanitized outcomes. Keep raw fixture screens and logs
under ignored `build/`; publish only the sanitized receipt under `evidence/`.
Hook and process-lifetime changes also require the affected desktop-enabled
ASan/UBSan and TSan cases. Tests must preserve the user's existing global settings
and hook definitions, and must not adopt or type into unrelated live sessions.

For the installed binary's failure-hook contract, run separately:

```sh
python3 scripts/probe_claude_failure_hooks.py \
  --output build/claude-hooks/failure-contract.json
```

This probe uses disposable settings and a loopback Anthropic API with synthetic
replies; it needs no external provider credentials. It verifies a failed Read
and records hook names and payload field types, then checks an HTTP-error turn.
A successful probe means the controlled cases ran as specified; each event's
observed/not-observed result is reported separately. `PostToolUseFailure` is
qualified on 2.1.280, 2.1.302 and 2.1.303; `StopFailure` was not observed for this print-mode API error
and is not registered by the adapter. This probe does not replace the real-provider
permission/input, terminal or GUI checks above. Keep failed receipts in a separate
output directory when diagnosing a rerun.

### Selecting checks and reusing results

For launch-mode defaults and generated resume arguments, run
`build/desktop/apps/desktop/lapis_workspace_tests --case launch-policy` after
building that target. The same selector works in the desktop-enabled sanitizer
builds. It runs the existing mode and real-service argv cases without repeating
unrelated workspace timing, history and updater cases; the full workspace suite
continues to include them.

For history UI iteration after a desktop build, run
`build/desktop/apps/desktop/lapis_ui_preview_tests --background --history-only`.
This selects the real-service history/resize fixture without repeating unrelated
workspace captures. Use the full background UI runner for an assembled handoff.


Select the required commands before running them:

- For routine UI review, start with `just ui-review`. It builds only the two
  fixture targets and runs their three background cases serially, without the
  full CTest/static-analysis gate. Use this for iteration, then apply the native
  and integration rows above when their behavior changes. Do not run the same
  binaries manually again after this command passes.

- `just quality` includes Python lint, format checks and unit discovery. For
  delegated iteration, run only the exact affected Ruff and unittest cases in the
  pre-dispatch check plan; discovery and unrelated suites are not substitutes.
  The integration/release boundary owns the assembled-source quality run. Shared
  check/config/instruction changes require affected quality coverage again.
- `just desktop` includes every suite the desktop build registers (see the
  [inventory](#test-suites-and-failure-triage)) and the C++ static checks. For
  desktop/service-only changes it satisfies normal C++ validation. Keep
  `just check` for shared-core changes and headless/build-configuration coverage;
  Debug and desktop RelWithDebInfo are different configurations.
- `just cli-check` includes the service cases and adds the desktop case. Do not
  also run the service-only harness against the same binary merely to repeat
  those cases. A different sanitizer binary is a distinct validation target.
- ASan/UBSan and TSan detect different failures. Select relevant cases in each
  required build, and record that scope; a targeted run is not a full-suite pass.
  Qt input, native macOS input, disk-full recovery and live adapter probes also
  retain their own acceptance boundaries.

During iteration, run focused cases. Before handoff, establish the relevant
integration coverage on the assembled source. Reuse an earlier passing result
only when its tested code, tests, fixtures, dependencies, toolchain, build options
and relevant environment are unchanged. A documentation/evidence-only commit or
commit-hash change alone does not invalidate behavior checks. Changes to check
selection or agent instructions still require reviewing which coverage applies.

Keep the original receipt, tested revision and scope, and explain why it applies
to the final diff. Do not relabel reused evidence as a fresh run on a new SHA.
Use `git diff --check` and documentation/link checks for the new text instead of
rerunning behavior suites solely to obtain a clean-tree receipt. New behavior,
changed test inputs, failures, shared-contract changes or environment changes
require the affected checks again. Required CI and repository rules still apply.
The commands themselves execute their checks; this procedure does not add an
automatic cache or silently skip a requested run.

For iPhone model lifecycle edits, the fast local check is
`python3 tools/qa/run_history_lifecycle_probe.py`. It compiles the production
Foundation models and checks controlled stale responses, reconnects and cache
ownership without a simulator. The `--negative-control workspace` and
`--negative-control terminals` variants remove one ownership guard from a
temporary source copy; each must exit 1 with its matching stale-response
diagnostic and record `control_verified: true`. The receipt keeps `passed: false`
for these controls, including when the expected failure was observed. A setup
failure, unrelated diagnostic or unexpected fixture route does not verify a
control. Use these controls when changing the regression itself, rather than
rerunning them for unrelated edits. This probe does not replace the iOS
integration row at handoff.

Without `just`, use `python3 scripts/check_cpp.py dev`, replacing `dev` with
`asan`, `tsan`, `profile`, `desktop`, or `format` as appropriate. The detector check is
`python3 scripts/verify_cpp_tools.py`.

Builds use Ninja and ccache when available. Analysis runs in parallel, up to
eight workers by default; use `--jobs N` on `check_cpp.py` to adjust it. Each
invocation records diagnostics, tool versions, exit codes, and durations under
`build/reports/<mode>/`. The C++ runner invalidates the previous receipt before
starting checks and records toolchain/version failures as failures. Format mode
writes its own receipt; it does not establish compilation or behavior coverage.
Static analysis runs even when compilation is cached. Desktop analysis uses the
Qt Cppcheck library and excludes generated MOC/resource files from source analysis;
the compiler still builds those files with project warnings enabled.

Use these runner commands to select LLVM, the macOS SDK, and ccache together;
raw CMake presets do not perform that tool discovery. The `dev` and `profile`
presets explicitly disable sanitizers, including when reusing a build directory
that previously had instrumentation enabled. ASan/UBSan and TSan remain separate.

The development preset generates `build/dev/compile_commands.json`. Point your
editor's clangd extension at the same LLVM installation. `.clangd` supplies the
database location and limits interactive analysis to fast checks. The full batch
checks still run through `just check`.

### Test suites and failure triage

CTest registers the suites below. The list comes from the `add_test` entries in
the tree: `CMakeLists.txt`, `adapters/claude`, `services/session` and
`apps/desktop`. Confirm it with `ctest --test-dir build/dev -N` for the headless
build and `ctest --test-dir build/desktop -N` for the desktop build; an empty or
accidentally headless build is not a desktop test pass. These are suites, not
counts of individual assertions.

`Headless and desktop` means the suite is registered in every build, including
the one without the desktop (`just check`). `Desktop-enabled` means it is
registered only where the build sets `LAPIS_BUILD_DESKTOP=ON`. `offscreen` means
the suite runs on the offscreen Qt platform, `offscreen by default` means it
does unless the build sets `LAPIS_NATIVE_GUI_TESTS=ON`, `native GUI` means it
needs a shown window, `macOS` means it is registered only on Apple platforms,
and `native GUI only` means it is registered only with
`LAPIS_NATIVE_GUI_TESTS=ON`.

| CTest name | Build | Behavior |
| --- | --- | --- |
| `toolchain-smoke` | Headless and desktop | Compiled toolchain baseline |
| `claude-observer` | Headless and desktop | Hook launch settings, relay identity and turn boundaries, exact retirement, privacy bounds, connection overflow and malformed/oversized-event loss |
| `attention-state` | Headless and desktop | Typed requests, exact retirement, stale decisions, reconciliation watermarks, bounds, aging and snooze/cooldown |
| `session-platform-ownership` | Headless and desktop | POSIX descriptor ownership and moves |
| `session-private-file` | Headless and desktop, offscreen | Owner-only private files: atomic replacement, symlink following, and refusals for a read-only target or an unwritable directory |
| `attention-journal` | Headless and desktop | The durable ask and resolution journal, including records written by older services |
| `attention-audit` | Headless and desktop | The headless ask and resolution audit: fail-closed when the journal is unavailable, and retried appends |
| `terminal-behavior` | Headless and desktop | Ghostty parsing, snapshots, history, resize and mode-aware input |
| `claude-rewidth` | Headless and desktop | Claude Code's redraw after a width change lines up with the screen it replaced |
| `history-store` | Headless and desktop | Styled page round trips, per-session/global quotas, corruption, interrupted-write cleanup and file-size write failure recovery |
| `launch-spec` | Headless and desktop | Literal launch validation and private endpoint rules |
| `session-descriptor` | Headless and desktop | Private identity hint, atomic replacement, corruption and unsafe-file rejection |
| `agent-checkpoint` | Headless and desktop | Restore-hook sequences, identity/host checks, private records and observer provenance |
| `terminal-hooks` | Headless and desktop | Hook sequences across reads, nonce binding (printed or service-made), quarantine bounds and notify turn boundaries |
| `shell-alias` | Headless and desktop | The aliases a lapis Shell runs: settings read back and drift refused, each CLI's words, the real program behind the alias, frames to the service, exit statuses and signals passed on to the CLI, names looked up nowhere, the alias folder kept private with the nonces in its file alone, links of CLIs no longer aliased removed, and bash and zsh starting with the aliases first. Under ThreadSanitizer the signal-forwarding case is skipped, with the reason at the test |
| `attention-protocol` | Headless and desktop | Bounded attention snapshots/decisions, typed IDs, stale epochs, canonical JSON, golden wire bytes and malformed payloads |
| `attention-service` | Headless and desktop | Turn detection through the real service: notify and terminal paths, split markers, paced publication, input backpressure and width holds |
| `shell-service` | Headless and desktop | A lapis Shell's service: the window's alias settings bound per CLI and kept out of the shell's environment, an alias's frames naming the CLI in front, hooks of any other CLI dropped, its turns and conversation kept as a started agent's are, the resume record cleared at a start and an end, and the shell back in front when it ends |
| `local-protocol` | Headless and desktop | v6 identity/timing/history envelopes, framing, bounds, snapshots and invalid messages |
| `pty-process` | Headless and desktop | Real launch/I/O/resize, exit, failure and process cleanup |
| `window-state` | Desktop-enabled, offscreen by default | Machine-local window geometry, off-screen restore, isolated modes, unsafe paths, legacy layout values and modal focus |
| `conversation-index` | Desktop-enabled | Claude sessions read-only once opened, interactive Codex rollouts, activity ordering and the cached background scan |
| `app-environment` | Desktop-enabled | Application launch environment and executable discovery |
| `terminal-suggestion` | Desktop-enabled | Where an offered next prompt shows after the cursor |
| `gui-state` | Desktop-enabled | What a restarted window brings back: the private state file, unseen marks, ended turns, seen screens and closed agents |
| `history-strip` | Desktop-enabled | History page composition: overlap across archive pages, hyperlinks, settled and unsettled pages, and forgetting far pages |
| `media-actions` | Desktop-enabled | Mime data for drags and copies, Finder and open requests, saved copies and ink tone |
| `transcript` | Desktop-enabled | The Claude transcript reader: records become items, tool results attach to their calls, unknown blocks stay visible and a file still being written is followed |
| `transcript-clis` | Desktop-enabled | The readers for other CLIs against synthetic conversations: record types, folded turns, unknown records and a file still being written |
| `transcript-table` | Desktop-enabled, offscreen | Markdown tables in the visual view: rows, alignment and a file that changes |
| `transcript-picker` | Desktop-enabled, offscreen | The visual view's picker over a made-up conversation at a short height |
| `transcript-switch` | Desktop-enabled | Switching agents in the visual view: an unread end shows at once, a keep budget drops the least recently shown, kept conversations follow their files and each keeps its place |
| `transcript-keys` | Desktop-enabled, offscreen | The visual view's bar: Mac line editing and send keys, then exit |
| `transcript-live` | Desktop-enabled, offscreen | The live work box against a made-up running turn: fixed height, steps opening, the running strip, the sent prompt's bubble, and the same in a swapped or kept thread |
| `transcript-media` | Desktop-enabled, offscreen | A made-up reply's picture and file: click, drag out, right-click menu and its actions |
| `visual-ui` | Desktop-enabled, offscreen | The visual view's production window: sidebar, bars, previews and the light and dark toggle |
| `visual-new-session` | Desktop-enabled, offscreen | A Claude Code, Codex or agy agent opening on its thread before the CLI saves a file |
| `visual-tab-flow` | Desktop-enabled, offscreen | Tab, Tab, Tab across three agents: the guess filled and logged, then sent, with the bar keeping the keyboard |
| `visual-view-knob` | Desktop-enabled, offscreen | The per-agent Thread switch, Commands' Show terminal and Show thread, and Command-Shift-P |
| `cell-shapes` | Desktop-enabled | Block, box and quadrant geometry |
| `harness-models` | Desktop-enabled | Model discovery, parsing, defaults and result bounds; the Shell's catalog row; the alias settings the window makes, read back by the service's own parser |
| `next-prompt` | Desktop-enabled | Predicting the next prompt for an agent that finished a turn: reading the conversation, concurrent contexts, provider routes and saved entries |
| `tab-ranker` | Desktop-enabled | Ranking agents for the tab key: waiting agents first, the choice log and its folder |
| `agent-state` | Desktop-enabled | Publishing each agent's state for other local readers: owner-only, atomic, rate-limited and only on change |
| `workspace` | Desktop-enabled, offscreen | Category registry (private atomic writes, rollback on failure), agent create/close/reopen, per-category selection, unseen marks, status sources and parent-session marker removal (windowless; omits the desktop-host handover case) |
| `workspace-host` | Desktop-enabled | Desktop host serving the control socket until a window takes over the workspace and the host exits |
| `workspace-remote-hooks` | Desktop-enabled | The workspace's remote-hook case against the real service and a remote agent |
| `workspace-adapter-status` | Desktop-enabled, offscreen | Adapter status reporting through the real service |
| `workspace-retired-plans` | Desktop-enabled | Retired plans leave saved agents startable |
| `workspace-updates-off` | Desktop-enabled | The workspace with updates switched off |
| `workspace-omp-overlay` | Desktop-enabled | The OMP resize overlay in the workspace |
| `workspace-local-codex` | Desktop-enabled, offscreen | A stand-in `codex` through the real service: notify turns ping once, no hook bytes on screen, the person's own notify still runs, the thread is saved and a restart resumes it |
| `workspace-local-shell` | Desktop-enabled, offscreen | A lapis Shell through the real service and a real bash: a typed CLI name starts the stand-in with lapis's words first, a finished turn pings, the person's own notify still runs, the mark follows the CLI in front, and a Shell starts with the login flags before its configured words |
| `shell-launch` | Desktop-enabled, offscreen | What a lapis Shell starts with: the login flags first here and on another machine, the aliases of a Shell the window starts itself holding the configured words and writing nothing before it has a private folder, and the mark of the CLI in front read, cleared and kept |
| `folder-search` | Headless and desktop | The folder field's text read as a folder and words; rows ranked (the typed folder's children, then the warm, then the nearest); a walk of a temporary tree (a level at a time, no hidden folder, link or node_modules; freshness; the folder and time budgets; nested roots); a search's rows and number; the config's `folderRoots` |
| `folder-step-ui` | Desktop-enabled, offscreen | The new-agent form's folder step in the real window with a live workspace: a search lists the folder with agent work first, Return starts a Shell in the highlighted folder, Tab completes it without starting, and the list with nothing typed is unchanged |
| `outside-in-entry` | Desktop-enabled, offscreen | `lapis [FOLDER]` read through the production parser (a folder before `--`, `.` and a relative folder, an agent mode's word a program's, each refusal with its reason); the window's `open` over its own socket with a live workspace (an agent started with the configured CLI, else the first installed; shown again, also through a link; the window asked forward each time; refusals); the windowless host's answer; and two real desktop binaries handing a folder from one to the other, with stand-in CLIs |
| `key-bindings` | Desktop-enabled, offscreen; built where Qt's private Gui headers are found, as the switch benchmark is | In the production window over a live workspace: the palette shows each newly keyed command's key as the registry gives it; every agent is listed to go to by name and folder, the one on the stage as shown, and an entry selects its agent; a key delivered as the platform plugin delivers it switches the appearance, and the keys of commands that cannot run open nothing |
| `sidebar-position-config` | Desktop-enabled, offscreen; no window | `lapis.json`'s `sidebarPosition`: the left is the built-in value, listed for Reset, and what anything else in a file reads as; `top` is saved with the rest of the file as it was and survives a reload; another name is refused with no change signal; the same position again changes nothing; a failed save rolls back |
| `sidebar-position`, `sidebar-position-live` | Desktop-enabled, offscreen | In the production window with the navigation at the top: over a workspace with fixture agents, the bar over the stage and the stage's whole width, each category's name then its agents in the sidebar's order and the lit ones, clicks and the agent's menu, New agent and Commands, the needs-you filter, Commands and Settings moving the navigation, Command-B, a narrow window, an agent dragged onto a category and a category dragged before another, and a long row scrolled by the wheel with the agent on the stage kept in view; over two live Shells, both in the bar, titled as their sidebar rows, and a click showing the other |
| `workspace-sidebar` | Desktop-enabled, offscreen | The sidebar's walk and category colours; no process or window |
| `workspace-visual-files` | Desktop-enabled, offscreen | The visual view's files, with stand-in processes and a restore through the real session service |
| `workspace-agent-links` | Desktop-enabled, offscreen | Links that name an agent, and a registry with the retired homeAgent pin |
| `workspace-agent-view` | Desktop-enabled, offscreen | An agent's own view (its Thread switch) saved with it and read back |
| `workspace-closing` | Desktop-enabled, offscreen | Instant close, a failed close returning and a relaunch mid-close, with stand-in CLIs under the real session service |
| `sound-decode` | Desktop-enabled, macOS | Native WAV decode of the two chimes and rejection of invalid audio data; no playback |
| `live-connection` | Desktop-enabled | Screen-before-input, attention identity and refusals, explicit reconnect/discovery, lost/stale snapshots and legacy-server rejection |
| `remote-thread` | Desktop-enabled, offscreen | A Claude Code agent over a stand-in ssh: mirrored rows by offset, a killed helper resuming, truncation resetting the mirror, a `/clear` moving it, missing python3, a password prompt and a lost connection keeping the cached thread |
| `interaction-log` | Desktop-enabled, offscreen | The private interaction log: settings and limits, secret prompts, sampled pointer moves, rotation and withheld credentials |
| `config` | Desktop-enabled | Theme and density selection, validation of unknown names and persistence back to the config file |
| `config-budget` | Desktop-enabled, offscreen | The keybinding budget counts only the bindings a config accepts, so many refused names cannot spend it; no window is involved |
| `shortcut-registry` | Desktop-enabled, offscreen | Every action's name, label, scope and default keys from one registry, with only the window's own actions configurable |
| `tool-status` | Desktop-enabled | The tool status layer over the canonical harness catalog: bounded probe answers, expiry to stale and re-asking one harness |
| `tools-ui` | Desktop-enabled, native GUI | The Tools pane rendering the status layer's real answers, including failure, timeout, missing, unprobed and stale states |
| `ui-preview` | Desktop-enabled, offscreen by default | Qt reload, screen selection, passive attention, modal response ownership, draft/IME preservation, input and render lifecycle |
| `appearance-input` | Desktop-enabled, offscreen by default | Configured settings shortcut, modal focus, all theme/layout/density controls, persistence and shortcut reload |
| `terminal-input` | Desktop-enabled, offscreen by default | Qt composition commit/cancel, replacement rejection and focus/document/history/disconnect ownership |
| `terminal-paste` | Desktop-enabled, offscreen by default | Long pastes keep their raw bytes in one request, a service refusal is reported without losing the connection, an oversized paste names its real limit, a lost receipt reports uncertainty instead of replaying, and refused keystrokes, IME commits and pastes report why |
| `terminal-render` | Desktop-enabled, native GUI only | Real Qt Vulkan pixel regressions for cell background grids, wide/combining characters, fallback/RTL text, styles/decorations, actual Ghostty resize, cursor placement and clearing |
| `terminal-keys-mac` | Desktop-enabled, macOS | AppKit local key monitor, logical layout keys and teardown using the process's own event queue; no focus or cursor changes |

The two engine comparison suites are registered in their own probe projects rather
than in the root build: `ghostty_replay` under `tools/terminal_probe/ghostty` and
`contour-terminal-replay` under `tools/terminal_probe/contour`.
`scripts/probe_terminal.py` configures and runs those.

`just desktop` runs the registered suites plus static checks. The separate Python
GUI harness checks five preview captures and seven expected failures. The CLI
harness checks detached service behavior, attachment generations, fragmented
handshakes, synchronization timeout, stale controls, bounded queue failure and
replacement identities; `--desktop` adds Qt-to-shell input and
captures, and optional `--codex` adds the installed no-prompt TUI acceptance.
That case checks the controlled child PTY's raw-input mode before typing: the
Codex banner can appear while terminal startup is still in progress.
A screenshot, a headless suite and a real agent turn prove different things. See
[Codex notify qualification](#codex-notify-qualification) for the Codex route.

For retained agents, `lapis_workspace_live_probe` is an opt-in probe of real
service-owned processes: it creates, detaches, reopens and closes agents through
the production workspace without a GUI, prompt, trust response or model turn.
The category workspace replaced the earlier Milestone 3 supervisor, carousel and
flat manifest; their receipts remain dated evidence of that design.

`lapis_folder_walk_probe [root] [runs]` measures the new-agent form's folder
walk through a real tree with the production budgets (time to the first rows,
to the walk's end, folders found, deepest level), one JSON line per run. It is
opt-in and not in CTest: the numbers depend on the machine's disks and
folders, and they are the basis of the walk's limits, not a timing gate.

`just native-input` adds OS-delivered keyboard, Option, bracketed paste and native
IME ownership checks. Deterministic model tests, real-window Qt guards,
native OS input, and live agent decisions cover distinct boundaries; run each
applicable layer once, following the result-reuse rules. No physical typing is
required. A missing desktop build, headless execution or an unrun probe cannot
qualify the milestone.

After a failure, retain `build/reports/<mode>/receipt.json`, the named check log,
and CTest's `build/<build-name>/Testing/Temporary/LastTest.log`. Fix the cause,
rerun the failing suite, then establish the relevant complete coverage on the
final diff. Reuse unaffected results according to the rules above.
For a capture watchdog failure, inspect its log and window activation/frame
prerequisites; stop competing GUI checks and reproduce that case in isolation.
Preserve the original failure even if a clean run subsequently passes.
For process-group cleanup, poll for `ESRCH`; a temporary macOS `EPERM` is
not proof that the group disappeared. The test retains PID, errno and elapsed
time in its failure diagnostic.
Do not weaken assertions, add broad suppressions or count an expected-failure
probe as a pass unless its expected diagnostic was observed. Raw CMake/CTest
commands below do not run format, clang-tidy or Cppcheck; `just desktop` supplies
those checks. Save custom build/test output under `build/` and include exact
commands with any sanitized receipt committed to `evidence/`.

### Codex notify qualification

A local Codex agent reports finished turns through its notify program (see the
[Codex route](docs/architecture.md#codex-route)). The routine checks use a
stand-in `codex` and never the user's account:

```sh
ctest --test-dir build/desktop --no-tests=error \
  -R '^(terminal-hooks|attention-service|agent-checkpoint|workspace-local-codex)$'
python3 scripts/check_cli_launch.py --case codex-notify-arguments \
  --case attention-publication-pacing --case codex-notify-reattachment
python3 -m unittest scripts.tests.test_terminal_hook_relay
```

They cover the argument placement (and a user's own `notify` left alone), the
service-made nonce, frames removed from the screen, pacing, reattachment, the
saved thread and subagent skip, the restart that resumes it, and the relay's
chain to the user's `notify` without `tomllib`. The fixtures set `CODEX_HOME`
to a private folder, so the chain never runs the developer's own program.
When the installed Codex changes, record its SHA-256 and version and run one
disposable session in a private `CODEX_HOME` with a harmless turn: the notify
event must name the thread and finish the turn, and the screen must stay clean.

The attention core is a standalone C++20 library used by the session service.
Run `just check`, `just asan` and `just tsan` for its normal/static and
separate sanitizer checks. `attention-state` is registered in all build modes;
synthetic reducer events do not establish delivery from an agent.

### Reading qualification receipts

Receipts are dated observations, not current-source declarations. Check the schema
identifier, source identity, per-check timestamps, pass/fail results and explicit limits before
reusing one. Source hashes identify working-tree inputs when the final commit did
not yet exist. `recorded_at` records assembly (or a documented upper bound), and
must not precede the results it includes. A newer wire version does not invalidate
or silently rewrite the protocol version exercised by an older receipt.

Two identifier families are intentional: namespaced `schema` strings such as
`lapis.workspace/2` select a specific contract, while `schema_version` integers
version the self-contained review receipts. Preserve historical identifiers;
standardizing a field within one family does not migrate every receipt to that
family. New receipts should follow the closest existing contract and record any
schema change explicitly.

For equivalent summary fields, use `python_tests` for a Python test count, `cases`
for a CLI/native case count, and `thread_id` for a GitHub review-thread ID.
Keep shapes distinct: `static_checks` lists check names, `static_check_count`
counts checks, and `static_analysis_passed` records a Boolean outcome.
`ctest_cases_each` lists sanitizer suite names; `suites_per_build` counts them.
Consumers must interpret the declared schema instead of treating counts, lists
and pass/fail fields as interchangeable.

The two Milestone 2 receipt schemas have these equivalent fields:

| Meaning | `lapis.codex-service/1` | `lapis.milestone-two/1` |
| --- | --- | --- |
| Source file digests | `source.sha256` | `source_sha256` |
| Main starting commit | `source.baseline_revision` | `main_baseline` |
| Exercised IPC version | `route.protocol` | `wire_version` |
| Qualification limits | `limitations` | `limits` |

`codex-service.json` is the historical v5 service checkpoint; `milestone-two.json`
is the assembled v6 desktop qualification. Preserve their schema-specific names
and facts. New review receipts identify the base commit, changed source digests,
commands/results and reused evidence explicitly. Consumers must dispatch on the
schema identifier rather than assume every evidence JSON has the same shape.

`lapis.pr-review-resolution/1` keeps the original source revision, digests,
validation and thread dispositions at the root. Each optional `followups` entry
records its own base revision, changed source digests, validation and limits;
it does not replace or refresh the original evidence.

`lapis.codex-p4-managed-daemon-probe/1` is a self-contained transport-decision
receipt. It requires `recorded_at`, `passed`, `source`, `scope`, `decision`,
`validation` and `non_claims`. `source` identifies the lapis revision and dirty
state, Codex candidate repository/revision, candidate-source cleanliness,
binary SHA-256 and platform. The `decision` object must state:

| Field | Contract |
| --- | --- |
| `managed_daemon_adopted` | Boolean adoption decision, not a process observation |
| `backend_transport` | Exact backend transport selected by the launcher |
| `tui_transport` | Exact TUI transport selected by the launcher |
| `endpoint_owner_verified` | Boolean proof that the endpoint peer is the backend |
| `managed_daemon_process` | Whether a daemon process existed in the disposable fixture |
| `managed_daemon_process_scope` | Process-tree scope to which that observation applies |
| `managed_daemon_state` | Whether either required daemon-state path existed |
| `managed_daemon_state_paths_checked` | Every disposable-home state path checked, not a sample |
| `qualification_identity` | Current identity decision, such as `executable-sha256` |
| `reason` | Source-selection and live process/state evidence supporting the decision |

Every `validation` entry names the check, its exact command, exit code and
result. `non_claims` must retain the installed-daemon,
managed-daemon-lifecycle and platform limits. A launcher that changes endpoint
selection or creates daemon state cannot reuse this receipt; it must repeat P4
and record a new decision.

The app-server probes and live qualification runners these receipts describe
(`probe_codex.py`, `probe_codex_attention.py`, `check_codex_attention.py`,
`check_service_attention.py`) were removed with the app-server route; their
receipts stay as dated evidence.

### History and input qualification

For macOS terminal shortcut routing, build `lapis_terminal_keys_mac_tests` and
run `ctest --test-dir build/desktop -R '^terminal-keys-mac$' --output-on-failure
--no-tests=error`. It sends events only through its own AppKit queue and opens no
window. This covers the local monitor; it does not replace native IME or
pasteboard qualification.

For routine terminal input and workspace UI logic, use the supported background
review command. It configures the desktop preset, builds the required targets,
and runs the three fixtures serially:

```sh
python3 scripts/lapis.py ui-review
python3 scripts/lapis.py ui-review --json  # same checks, machine-readable result
```

Choose one output form per run. Each invocation saves a private receipt, logs and
software-rendered PNGs under `build/reports/ui-review/`. The receipt lists captures
from that invocation, so agents can inspect UI layouts without opening a native
window or rerunning the fixture. Failures return a nonzero exit code and never
fall back to a native window. This focused command shares `build/desktop` with the desktop
gate, so keep one build owner per checkout. It does not run static analysis or
unrelated CTest suites. For diagnosing a single case after building its target,
the underlying modes remain available:

```sh
build/desktop/apps/desktop/lapis_terminal_input_tests --background
build/desktop/apps/desktop/lapis_ui_preview_tests --background
build/desktop/apps/desktop/lapis_ui_preview_tests --background --shortcuts-only
```

These select Qt's offscreen platform and software backend, check those selections,
and exercise the same synthetic key, composition, paste, history and ownership
assertions against local protocol fixtures. They use virtual window focus and
Qt's offscreen clipboard, without requesting macOS foreground access or moving
the system pointer. Timeout diagnostics identify the calling assertion. This is
logical Qt coverage; the background UI mode leaves exact cursor-pixel assertions
to the native GPU run. It does not qualify AppKit input, the system pasteboard,
Apple IME, display rendering or GPU presentation. CTest uses this mode unless
`LAPIS_NATIVE_GUI_TESTS` is ON. Run the background mode while the desktop is in use;
reserve short exclusive windows for the native checks below. Do not replace a
failed native result with a background pass or relabel it as native acceptance.

CTest never shows a window on a Mac by default. With `LAPIS_NATIVE_GUI_TESTS`
OFF (the default), terminal-input, ui-preview and appearance-input get
`--background`, and `window-state` runs offscreen against a generated 1920x1080
virtual screen (`build/desktop/apps/desktop/virtual_screen.json`), which checks
geometry but not native window-manager placement. Tests that still open windows,
the desktop host or an NSApplication carry the `screen` label and are disabled on
macOS: workspace-host, workspace-remote-hooks, workspace-retired-plans,
workspace-updates-off, tools-ui, ui-preview, appearance-input and
terminal-keys-mac; terminal-render is not registered. A new test that creates a
QWindow, NSApplication or desktop process gets the `screen` label. Configure with
`-DLAPIS_NATIVE_GUI_TESTS=ON` only for an authorized native run.

Build the current desktop first. Run these checks serially with other GUI work:

```sh
python3 scripts/check_history.py --disk-full
ctest --test-dir build/desktop -R 'terminal-input|live-connection' --output-on-failure
build/desktop/apps/desktop/lapis_terminal_latency_probe \
  --native --samples 100 --output build/terminal-latency.json
```

`check_history.py` runs a controlled Python child under the real service. It covers
1,500 output rows with a one-row viewport, quota eviction, older/newer paging,
resize, same-child reattachment and corrupt-record recovery. `--disk-full` is
macOS-only and fills a newly created 32 MiB HFS+ image until the OS returns ENOSPC;
it checks that live input survives and browsing recovers after freeing space. It
never formats an existing device. Omit the flag for the portable service cases.
For sanitizer binaries, pass `--build-dir build/desktop-asan` or
`build/desktop-tsan`; keep address and thread instrumentation separate.

The native timing command requires a logged-in desktop and `cliclick` with
Accessibility permission. It briefly activates its own controlled window and
sends Return through macOS. It starts and cleans up its own service/child. Run it
without competing GUI checks or builds for a measurement receipt; omit `--native`
for a separately labeled synthetic Qt baseline. Five warmups precede the requested
samples. Record revision, binary hashes, host, tool versions, observed refresh rate
and workload alongside JSON. Results include p50/p95/p99 stage timings, samples
over one refresh interval, separate desktop/service idle CPU, resident memory and
idle submitted frames and 20 retained history-to-live returns (with at least 30 input
samples). The JSON `transport` interval starts before service snapshot extraction, so it
includes snapshot building/encoding, IPC and GUI decoding; it is not pure socket
latency. Frame submission is not pixel presentation, and idle frame
count is not a hardware GPU-utilization counter. These timings remain observations,
not pass/fail performance thresholds. This probe does not measure cross-session
switches or real agent turns.

Agent and category switching has its own offscreen benchmark. It needs no
desktop session or permission and opens no window:

```sh
cmake --build build/desktop --target lapis_switch_benchmark
build/desktop/apps/desktop/lapis_switch_benchmark --output build/switch.json
# Optional: --interaction-log, --agents 32, --categories 4, --switches 300, --trace
```

It starts disposable agents (a stand-in CLI that draws a screen of text and
waits) under the real session service in a private `LAPIS_HOME`, ends them
afterwards, loads `Main.qml` with
the software scene graph and switches through the keymap's own next-agent and
next-category bindings, delivered as window-system key events, then clicks
strip cards and moves the pointer. Each sample is GUI-thread time from the
input to the end of its delivery (`dispatch`), to the end of the next frame's
scene-graph sync (`synced`) and to its `frameSwapped` (`frame`), as
p50/p95/p99. Software rasterizing is included in `frame` only, and none of it is GPU
presentation: compare runs of this tool with each other, on one machine, and
profile the same run with `sample` or `xctrace` for causes.
Pointer-move samples measure event delivery only; they are not comparable with
the frame-complete keyed and clicked samples. The cleanup path is POSIX-only
and probes processes by the private temporary home; run the tool on a supported
POSIX development host.

Native software input acceptance is automated on macOS; no physical typing is
required. After `just desktop`, run this separately from every other GUI test:

```sh
just native-input
# Equivalent command, also usable with desktop-asan or desktop-tsan builds:
build/desktop/apps/desktop/lapis_native_input_probe --output build/native-input.json
```

The opt-in probe needs macOS 14 or later, a logged-in graphical session, installed
Apple US/Japanese input sources, and macOS Accessibility event-posting permission
for the invoking test environment. It fails with a diagnostic if permission is
absent; it does not prompt or change that permission. It is built on macOS but is
not registered in CTest because headless CI lacks these desktop prerequisites.
Run it on the qualified Mac for changes to native input or composition handling.
Avoid interacting with the keyboard/clipboard during this short exclusive test.

The built-in Japanese input method editor (IME) provides a reproducible test of
provisional composition and explicit commit/cancel: for example, Roman `a`
produces provisional `あ`. Ordinary English typing does not exercise that path.
This fixture does not change lapis's UI language or imply all input methods have
been qualified. Printable/Control/Option keys and paste use the US layout.

CoreGraphics posts keys to the probe's own process. AppKit, the actual Apple
Japanese IME, Qt and the real service-owned PTY handle them. The probe checks exact
received bytes for printable/Control/Option keys and Command-V multiline Unicode
bracketed paste; observes native preedit and commit; checks cancellation and fresh
composition after history, document detach, window focus and actual attachment
replacement/reconnect; and verifies commit plus the candidate anchor after resize.
The workspace case additionally defers focus during an active Japanese IME
composition, commits to the originating session, and verifies that later US
input follows the selected workspace session. A native bracketed paste stays
whole in its originating PTY while an eligible automatic switch is attempted.
Each native key edge waits for AppKit delivery before the next edge is posted;
keys are never resent after a deadline. `LAPIS_NATIVE_TRACE=1` logs the probe's
AppKit key and Qt key/composition events for diagnosis. A delivery deadline is
distinct from a PTY-byte mismatch. Composition cases await an observed preedit
before testing commit or invalidation, and cancellation awaits an empty preedit.
The Qt input fixture also awaits expected service bytes instead of assuming
asynchronous transport completes in 50 ms. Failed native cases preserve preceding results and
verify clipboard/input-source restoration after the fixture is destroyed.
These checks need exclusive desktop input: foreground interference can invalidate
a run. Intermittent failures must be retained and investigated, not hidden by
automatic retries.
If a GUI input fixture reports `Window failed to activate`, record that failed
prerequisite separately from its behavioral assertions. On the qualified Mac,
automation can set the fixture process's `frontmost` property through macOS
System Events, using its exact PID. Such assistance requires existing automation
permission; it must target only the test process and be recorded with the rerun.
It must not force the product application to take focus during normal operation.
On native focus loss, Apple's IME may commit to the original terminal; the probe
asserts that the new terminal receives no composition bytes. This does not add a
multi-session product UI. The candidate anchor check verifies the rectangle
provided to the IME, not the visual pixels of Apple's candidate window.

It temporarily enables US and Japanese input sources, then restores and verifies
the selected source, enabled-source inventory and clipboard MIME data. Only
controlled fixture bytes enter the JSON receipt; user clipboard contents are not
logged. Private temporary services and files are cleaned up. Preserve the JSON
and stderr log on failure. Qt-injected composition tests remain useful separate
coverage. Physical keyboard hardware and key-to-photon measurements are outside
Milestone 1 software acceptance. Selection/copy from terminal cells and a
screen-reader terminal tree remain unsupported.

History is kept in a `history` folder beside the service's endpoint (lapis's
`runtime` folder: `~/.lapis/runtime/history` for the downloaded app), never at a
path fixed when it was built. Before starting a service, set `LAPIS_HISTORY_ROOT`
to an absolute private directory to put it elsewhere, and optionally set
`LAPIS_HISTORY_SESSION_BYTES` / `LAPIS_HISTORY_GLOBAL_BYTES` (positive bytes,
session <= global <= 64 GiB). Defaults are 1 GiB / 8 GiB of compressed pages,
which keeps a session back to its first row in practice: a screenful of agent
output compresses to a few kilobytes. Each session appends pages to segment files
of at most 16 MiB (`<first page>.seg`), indexed in memory so any row is one read
away; over budget, a session's oldest segments go first, and over the global
budget the least recently written closed segments of any session (never another
session's open one). Pages written before segments (`*.page`) are counted and
evicted but not read. The global quota is shared by services using that root,
not every arbitrary root on the machine. Pages preserve their recorded geometry;
only in-memory engine history reflows on resize. History controls never resize
or send input to the child. Return to Live restores its newest retained screen
and requested size.

A storage failure pauses recording and reports a gap when history is requested;
live I/O continues within its memory bound. Free space or repair the configured
storage, then use Older to retry. A damaged page is rejected, never rendered as
valid history. Retire a damaged archive directory only after its owning service
has ended; archiving is terminal content, so retain it only as long as needed.
The store removes only its known abandoned `.pending` write under its root lock,
and cuts off a record an interrupted write left at a segment's end; it leaves
unknown files alone. Byte quotas count segment files, not the sequence counter. Normal exit and direct service error shutdown allow up to three seconds to drain
queued pages; a forced
service kill can lose its queued tail. Stored pages are not process recovery.

### Desktop sanitizers

The default `just asan` and `just tsan` builds are headless. For Qt/PTY service,
renderer and desktop lifecycle coverage, use separate desktop-enabled directories.
On macOS, with the verified `LAPIS_GHOSTTY_PREFIX` exported, configure and run ASan:

```sh
export LAPIS_LLVM_BIN="${LAPIS_LLVM_BIN:-$(brew --prefix llvm)/bin}"
cmake --preset asan -B build/desktop-asan \
  -DLAPIS_BUILD_DESKTOP=ON \
  -DCMAKE_CXX_COMPILER="$LAPIS_LLVM_BIN/clang++" \
  -DCMAKE_OSX_SYSROOT="$(xcrun --show-sdk-path)" \
  -DLAPIS_GHOSTTY_PREFIX="$LAPIS_GHOSTTY_PREFIX"
cmake --build build/desktop-asan --parallel 8
ctest --test-dir build/desktop-asan -N
QSG_RENDER_LOOP=threaded ctest --test-dir build/desktop-asan \
  --output-on-failure --no-tests=error
python3 scripts/check_cli_launch.py --build-dir build/desktop-asan \
  --output build/reports/desktop-asan/cli.json
```

Repeat those configure/build/test/harness commands with preset `tsan` and all
`desktop-asan` paths changed to `desktop-tsan`. Do not combine instrumentation or
use `ctest --preset asan` for the custom directory: that preset targets
`build/asan`. Each desktop-enabled directory must list all registered suites above.
Use the same LLVM installation for normal and instrumented builds. Ccache is
optional (`-DCMAKE_CXX_COMPILER_LAUNCHER=...`); raw CMake does not discover it.
Reduce `--parallel` for host resource limits. The CLI command above runs service
fixtures against the instrumented executable; the CTest UI suite exercises the
threaded renderer. Add `--desktop` to the CLI harness when instrumented live GUI
input is needed. Keep every GUI run serial across all builds.

These commands qualify macOS only. On a Linux qualification host, select its LLVM
compiler and omit the macOS SDK option, then record actual results and dependencies.
Vendor Qt/MoltenVK/Ghostty remain uninstrumented. Do not reuse sanitizer timings
as release performance measurements.

### What the checks cover

- Compiler warnings include conversions, shadowing, and virtual-function mistakes.
- clang-tidy enables the Clang static analyzer, bug-prone patterns, performance,
  portability, concurrency checks, and selected modern C++ practices. Reported
  project diagnostics fail the check. System-header diagnostics are excluded.
- A cognitive-complexity threshold of 25 flags functions that need simplification.
- Cppcheck uses the real compilation database, including defines and include paths.
- ASan catches exercised memory-access faults; UBSan catches exercised undefined
  behavior. TSan detects exercised races and is built separately from ASan.

Sanitizers inspect executed paths. They do not prove race freedom or memory
safety, and ASan is not a complete leak checker on macOS. Use Instruments
Allocations/Leaks for retention and leak investigation.

New CMake targets must link `lapis_project_options` so warning and sanitizer
settings apply. Add meaningful CTest cases for ownership, parsing, event ordering,
and input routing as those components arrive. Header-only code needs a compiled
consumer. Current tests cover the toolchain, POSIX descriptor ownership with real pipes,
and 14 terminal adapter cases on macOS/Linux ARM64. The standalone attention
reducer is additionally exercised on macOS in normal and sanitizer builds. Desktop-enabled tests additionally cover PTY/transport and UI reload/attention
behavior; actual captures run through `just ui-check`. The original
[checkpoint receipt](evidence/cpp-verification.json) records its dated scope;
new local check receipts are under `build/reports/<mode>/`.

### Headless engine experiment

Run `python3 scripts/probe_terminal.py` for both pinned consumers, or select
`--engine ghostty` / `--engine contour`. The script downloads hash-verified source
archives and Zig, checks runner-owned source contents on reuse, and builds in ignored
`build/terminal-probe/reproduce/`. It currently bootstraps Zig on macOS ARM64 and
Linux ARM64; other architectures have not been qualified. Upstream sources stay
out of the normal C++ build, and no runtime package is installed system-wide.

Each invocation builds from a fresh verified source copy under `<engine>/runs/`.
Upstream code generation can modify that copy while the reusable archive tree
stays pristine. Copies and build outputs are retained for inspection.
Manifest destination names form part of each experiment's build layout; change
the manifest and its wrapper together and repeat the relevant replay.

Per-engine logs and JSON receipts live in `<engine>/runs/<invocation>/reports/`
under that build root; the runner prints the receipt path. Reruns retain earlier
evidence. `--mode asan` checks the C++ consumers; Ghostty's Zig library remains
ReleaseSafe, while Contour's compiled C++ graph is instrumented. A failed case
must keep a nonzero exit status and its receipt. Contour currently fails the
fragmented-UTF-8 case; the combined comparison therefore returns nonzero.

Use `--jobs N` for the total build-worker budget and `--build-root` for an isolated
run. An unowned, changed or unexpectedly populated source cache is rejected;
preserve it and choose a fresh build root rather than deleting someone else's work.
The exercised Ubuntu 24.04 toolchain uses Clang/libc++18:

```sh
python3 scripts/probe_terminal.py --engine ghostty \
  --cxx /usr/bin/clang++-18 --cc /usr/bin/clang-18 \
  --cxx-flags=-stdlib=libc++
```

For Contour use `--engine contour` and
`--cxx-flags='-stdlib=libc++ -fexperimental-library'`. Its C++23 setting is confined
to the experiment; lapis remains C++20.

Run `python3 -m unittest discover -s scripts/tests -v` for downloader and failure-
receipt cases after runner changes. `just check` compiles/analyzes the shared
replay contract; adapter changes also need their real standalone builds, replay
and clang-tidy using each experiment's compilation database. The
[saved experiment](evidence/terminal-engine-probe.json) records measured scope and
remaining gaps, including dependency audit coverage.

## Measuring responsiveness

Use **Instruments / `xctrace` as the primary macOS profiler**. It can inspect the
Metal work produced by MoltenVK as well as CPU scheduling. The live tool/hardware
inventory is in [performance-tooling.json](evidence/performance-tooling.json).
A tool's presence or a capture smoke is not a lapis rendering benchmark.

| Tool | Purpose |
| --- | --- |
| Instruments Game Performance / Metal System Trace | Frame pacing, GPU execution, drawable waits and CPU/GPU synchronization |
| Instruments Time Profiler plus signposts | Attribute input, parsing, IPC, layout and render preparation stalls |
| Instruments Allocations / Leaks | Cache footprint, allocation churn, retained objects and growth |
| Xcode Metal frame capture | Diagnose a selected frame's shaders, passes and resources; separate from timing acceptance |
| Qt Creator QML Profiler, once available | QML bindings, layout and scene-graph work; pair with the C++ profiler |
| Tracy, if adopted for shared instrumentation | CPU zones, queues, locks and Vulkan GPU timing across macOS/Linux |
| RenderDoc on Linux, once qualified | Inspect Vulkan frame contents and commands; not a latency acceptance tool |

QML/Tracy/RenderDoc are additional options, not installed project dependencies.
The inventory records which tools were exercised; recheck availability on the
benchmark host.

### Provisional targets and endpoints

Reference class: high-end M-series hardware, initially the M4 Max with 128 GB
unified memory and a nominal 120 Hz display mode. Benchmark at the actual
resolution, scale and refresh used by the app. Confirm presentation cadence;
nominal display mode alone does not prove sustained 120 Hz under variable refresh.
Minimum RAM/chip requirements remain unset until measured on representative hosts.

At 120 Hz, one interval R is 8.33 ms. The following are **provisional hypotheses**:

| Metric | Measured interval | Provisional target |
| --- | --- | --- |
| Warm session switch | Native navigation event receipt to first presented frame showing the selected session | p95 <= R; p99 <= 2R |
| Controlled local echo | Native key event receipt through a deterministic PTY echo to presentation of the matching glyph | p95 <= 2R; p99 <= 3R |
| Active animation | Presented frame intervals and deadline misses, with CPU/GPU work attributed separately | Sustain the configured 120 Hz workload; fit critical frame work within R with headroom |

These numbers are not measured guarantees or PR/release acceptance gates.
Keep them in this table only. Establish a baseline on the first real terminal
view and two-session switch workload, then revisit them. Promoting a number to an
acceptance threshold requires a reviewed change here recording the workload,
hardware, measurement endpoint and supporting receipt; until then it remains
provisional. A warm switch uses retained terminal state and already prepared
display resources; report what was warmed and test cold switches separately.

Report p50/p95/p99, worst stalls and missed presentation deadlines; average FPS
alone cannot establish responsiveness. Higher refresh displays require smaller
budgets when qualified. Measure native event
delivery, service/IPC queues and renderer work separately; do not include model
inference delay in the controlled local-echo benchmark.

Instrument native event receipt, input routing, PTY read, parse completion,
snapshot publication, scene-graph work, GPU submission and presentation with
session/frame correlation IDs. Use a common or calibrated monotonic timebase
across service and GUI. Submission or GPU completion is not on-screen presentation:
`vkQueuePresentKHR` return and Qt `frameSwapped` must not be silently labeled as
pixel visibility. Use verified presentation timestamps/trace events; if only a
proxy is available, label it and leave presentation acceptance unproven. Physical
key-to-photon claims additionally need an external camera/photodiode measurement.

### Capture procedure

1. Build the app with `just desktop` (optimized, symbols, sanitizers off).
   `just profile` covers the headless targets. UI frame observations are available;
   the latency probe correlates native-input, service and frame-submission markers;
   actual pixel-presentation timestamps remain unmeasured.
2. Warm the declared caches, then record a repeatable sequence: local typing,
   scroll/resize, session switches and output bursts. First qualify one terminal,
   then switching with two. Extend the same procedure to 32 sessions later.
3. Capture Game Performance/Metal System Trace for GPU and presentation behavior,
   Time Profiler for CPU causes, and Allocations separately for memory behavior.
   For an existing app PID, use the bounded template below. Raw traces remain
   under ignored `build/`; export sanitized timing distributions into `evidence/`.
4. Compare instrumented and uninstrumented runs to quantify capture overhead.
   Disable API validation and intrusive frame capture for acceptance timing; use
   them separately for correctness. If comparing Vulkan/MoltenVK with native
   Metal, keep source, workload, caches, display and power conditions matched.
5. Record source/tool versions, machine, OS, GPU/backend, resolution/scale/refresh,
   power/thermal conditions, competing agent/model workloads, session/output rates,
   run duration, sample counts and warm/cold state. Include a static idle baseline.

```sh
# Replace 12345 with the actual desktop PID and use a fresh path.
xcrun xctrace record --template 'Game Performance' --attach 12345 \
  --time-limit 30s --output build/lapis-game-performance.trace
```

For RAM, record service/GUI footprint, GPU allocations, cache limits/hit rates,
agent-process usage, memory pressure, compression/swap and growth over time.
CPU/GPU allocations share unified memory; report accounting scope rather than
adding overlapping totals. Generous warm caches are intentional. Check that
switching does not trigger avoidable disk reads, parsing replay, texture uploads
or shader compilation. Exercise cold start and controlled memory pressure
separately; verify cold-history/preview eviction preserves the active session and
keeps queues bounded. Spare RAM is not permission to consume idle CPU/GPU: static
scenes should sleep while live sessions continue consuming output.

## Dependency audit scope

Pin new runtime dependencies and record licenses/redistribution constraints.
Manifest or lockfile changes require the applicable ecosystem audit and a C++
inventory/SBOM scan. Use available ecosystem scanners and record their exact
scope/results; maintainers also run the shared `audit-dependencies.sh` where
installed. The engine experiment records a source/license inventory and direct
OSV commit queries because automatic package discovery does not recognize its
C++/Zig graph. A successful query with no matching advisory is not complete
coverage or a vulnerability clearance.
