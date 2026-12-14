# Architecture and near-term plan

This file owns the decisions, executable order, and contracts that still govern
lapis. It is intentionally not a history log. [Status](status.md) owns what is
implemented or exercised, [evidence](../evidence/) owns dated observations, and
Git history retains superseded narratives. If a claim is not needed to build,
review, qualify, or constrain the next slice, it does not belong here.

## Product scope

lapis is a local macOS workspace for supervising live CLI agents. Correct
terminal behavior, stable session identity, explicit attention decisions, and
durable process ownership come before additional integrations. The supported
early-access objective is a signed Apple Silicon app that can install, launch
local Codex and Claude Code sessions, retain work through GUI replacement and
update, recover after service failure, diagnose its own limits, and
survive a measured eight-session workload.

Responsiveness is the first product priority, followed by ergonomics and then
visual polish. Input-to-presentation and warm-switch tails are measured claims
only when a reviewed receipt names the workload, source, artifact, display, and
percentiles. Terminal glyphs are never animated. Motion is short,
interruptible, and respects the user's reduced-motion setting. Colour feedback
in the chrome (hover, press, selection, status) shares one 150 ms ease; a change
of palette (a theme, light or dark, a thread replacing a terminal) is applied
in a single frame with easing off, because the thread itself cannot ease its
glyph colours and a half-way chrome colour would lag or contrast-invert beside
it. Beside a thread, the chrome takes the thread theme's roles.

The current reference machine is an M4 Max with 128 GB unified memory and a
120 Hz display. That is a measurement context, not a minimum requirement or a
capacity claim. Linux remains a deferred platform: portable boundaries are
kept, but no Linux desktop support is claimed until a named distro, toolkit
backend, display server, and workload pass their own qualification.

## Component ownership

| Piece | Owns | Boundary |
| --- | --- | --- |
| Session service | PTYs, terminal state/history, adapter connections, snapshots, and session lifecycle | Runs independently of the desktop and continues consuming output while detached |
| Terminal-engine adapter | Ghostty parser/reflow behavior behind a small lapis interface | Upstream types and its unstable C API stay isolated |
| Agent adapters | Tool-specific observation, response, and reconciliation capabilities | Each tool/version is probed independently; success with one adapter is not adapter independence |
| Attention policy | Source pending requests, ordering, aging, and reconciliation | Desktop combines and presents requests but never changes their response authority |
| Desktop | Layout, keyboard/IME focus, selection, accessibility, rendering, and starting one session service per agent | Targets explicit sessions; never owns PTYs, and quitting leaves services running only where the OS permits background execution |
| Login helper | `scripts/restore_at_login.py`: a LaunchAgent that runs the windowless host at login to restart agents whose services died with the Mac | Leaves running agents alone; it does not watch or restart services after login |
| Tool status | Read-only installed/version observations from `harness_catalog` | Never configures tools, changes launch semantics, or qualifies model access |
| Renderer | Glyph/texture caches, changed-region drawing, and bounded previews | Consumes immutable snapshots; never mutates parser or PTY state |

Messages crossing service IPC are validated by their receiving owner. The GUI
does not retain PTY handles. Input encoding follows the terminal engine's
current modes. Shared code lives under `services/session/`, `adapters/`, and
`apps/desktop/`; a new library needs a concrete consumer and a CMake target
that uses `lapis_project_options`.

## Architecture decisions

| Decision | Current position | Constraint or next gate |
| --- | --- | --- |
| Platform | macOS 14 or later on Apple Silicon | Linux requires a separate named platform qualification |
| Language and UI | C++20 with Qt 6.11 Quick and public scene-graph text nodes | No private Qt renderer APIs or OpenGL-only terminal surface |
| Terminal engine | Pinned Ghostty `libghostty-vt` | Keep the unstable C API and dependency notices isolated; replay cases remain the compatibility gate |
| Rendering | Qt Quick, Vulkan through MoltenVK on macOS | Runtime API verification is required; presentation and resize tails still need candidate measurements |
| Session wire | Internal version 6 framing with epochs, generations, history paging, and attention messages | Incompatible changes need rejection/migration tests and a private endpoint |
| Codex route | Ordinary TUI under the service's PTY; Codex's notify program reports finished turns through the terminal, as for a remote agent | Observation only: requests are answered in Codex's terminal; there is no per-agent app-server, approval ping or interrupted-turn signal. The desktop's short-lived app-server model-list probe is outside this agent route |
| Claude route | Hook/terminal observation with explicit answers in Claude's terminal | No GUI response routing until a supported protocol is version-pinned and qualified |
| Shell route | A lapis Shell is a `shell` agent mode: the person's login shell under the service's PTY with lapis's aliases ahead of the real CLIs, so a typed CLI name starts it with lapis's words first and its turns reported; the alias tells the service which CLI is in front | Nothing is written into a CLI's configuration or the person's shell files; the alias folder is owner-only and holds links to the service binary only; bash and zsh keep the aliases first at every prompt, other shells get `PATH` only ([the aliases](#a-lapis-shells-aliases)) |
| Folder search | The new-agent form's folder field lists the typed folder's children and searches every folder below `newAgent.folderRoots` (the home folder until the config names them) off the UI thread, folders where agents work first; Return starts the agent in the highlighted row | The walk is breadth-first and bounded (40,000 folders, 1.5 s); another machine's folders are not searched ([the search](#the-new-agent-forms-folder-search)) |
| Outside-in entry | `lapis` typed in another terminal asks the lapis holding the workspace, over `workspace-control.sock`, to bring its window forward and to show the agent open in the folder named (`lapis .` for the terminal's own) or start one there; with no lapis running, the one typed opens the window and does it itself | A word before `--` is a folder only for a plain launch; only agents on this Mac are matched; whether the system makes the window the active app is not lapis's to decide ([the entry](#the-outside-in-entry)) |
| Keys | One registry (`shortcut_registry`) holds every window action's name, label and default keys; the window binds them, the Commands palette shows them and Settings lists them. Seven commands the palette alone reached have keys, and the palette lists every agent to go to by name or folder | A new key is written in the registry and nowhere else; a key's command runs through the palette's own check of what is enabled, so a key that cannot run now does nothing. The seven are bound on the Mac only: without a Command key their chords are the terminal's |
| Navigation position | The navigation sits where `sidebarPosition` says: `left` (the built-in value), the sidebar beside the stage, or `top`, a bar across the window with the same groups in one row (`TopBar.qml`: the needs-you badge, New agent and Commands, each category's name then its agents, the new category's +) | Settings, Commands and `lapis.json` all write the one key. The bar shows where the sidebar would (hidden in a narrow window and by Command-B), lists the same agents in the same order and calls the same window functions to select, to open the menus and to drag, so neither position has behaviour the other lacks; a row longer than the window scrolls along its length ([the bar](#the-sidebar-at-the-top)) |
| Process birth | The window (or the windowless host) starts one detached session service per agent; agents survive window quitting only where the OS permits background execution, and the login helper restarts those whose services died with the Mac | Restart of a crashed session service is not implemented: the agent keeps its last screen until it is restarted or lapis next opens; macOS 27 also requires the Allow in the Background conditions in [install](install.md) |
| Settings | Tracked `lapis.json` defaults plus private runtime workspace/window state | Machine-local state never becomes a portable credential or session transcript |
| Native browser surfaces | CEF 156.0.30 / Chromium 156.0.8078.96 passed the isolated hidden W0 probe | Product and service wiring wait for R1/R4; each later W checkpoint needs its named receipt |
| Extensions | Proposed `lapis.extension/1`: explicit packages, negotiated capabilities, an out-of-process Studio sidecar, and host-rendered declarative UI | X1 ships only manifest/schema/test-kit evidence; sidecar actions and production supervision require their reviewed phase gates |

The old terminal-engine comparison and pinned source receipts remain in
[evidence](../evidence/). They justify the selected engine; they are not a
standing instruction to rebuild the engine or add a second renderer.

## Production delivery order

The next release is a vertical durability slice, not a feature expansion. Work
is valuable only when its exact source and artifact can pass the named gate.

| Order | Executable slice | Observable exit |
| --- | --- | --- |
| 1 | Restore the signing host's Developer ID Application identity and notarytool profile, package the pinned service, then exercise a live signed update transition | Manifest, appcast, app, DMG, and six candidate-gate receipts bind one immutable source/artifact pair; rollback preserves or explicitly disposes of live work |
| 2 | Close candidate input gates in parallel | Large paste, bracketed-mode changes, cancellation, reconnect, and focus/IME transitions preserve exact destination and PTY bytes |
| 3 | Run the declared eight-session support workload | Bursty output, history paging, reconnect, diagnostics, warm/idle transitions, resource bounds, Codex/Claude continuity, and input/switch/frame tails have one candidate-scoped receipt |
| 4 | Publish only the qualified local slice, then schedule controlled 32-session scale | Early-access reports identify exact source/artifact; wider capacity claims wait for the separate 32-session result |

Process lifetime stays as it runs today: the window starts each session
service, services outlive the window where the OS permits background
execution, and the login helper restores agents after login. Restart of a
crashed session service is not implemented, and no
step above adds it. Step 2 may proceed as parallel focused repairs, but those
repairs cannot claim candidate readiness until they run against the assembled
package from step 1. A merged PR, source test, or worker self-report is not a
release qualification receipt.

The [priority triage](#priority-triage) ranks the remaining work by difficulty
and release relevance; it does not change the order above.

## Priority triage

The remaining work is ranked by difficulty and release relevance, not by date.
Difficulty uses the [task sizing](../CONTRIBUTING.md#task-sizing-and-independent-prs)
scale: D1 mechanical or explanatory, D2 bounded behavior, D3 coupled change, D4
architectural or qualification uncertainty. Release relevance keeps the same
three values the contributor guide names, and the tiers below are those values:
blocks the current release is release blocker, relevant next is parallel polish,
and deferred is deferred feature. A dependency names a concrete contract,
source baseline, credential set, or measurement, never a person or a wish to
finish everything else.

No item below carries a date or a horizon. A horizon guesses when; this
ordering is decided by what an item needs. A closed dependency does not change
a release blocker's tier: a blocker clears when its own work is done, while a
deferred item is unpromoted when its gate closes. An item's difficulty is
rescored when investigation finds a new owner, a side effect, or a missing
oracle.

The [production delivery order](#production-delivery-order) still decides what
the release contains; this section decides what is worked next and what waits.
A tier is not a schedule: an item in the first tier can wait on a credential
or a measurement that no amount of work produces, and an item in the third tier
is unpromoted rather than forbidden. [Deferred work](#deferred-work) carries
the capabilities this plan does not pursue, and its entries keep their own
gate.

Lapis is not release-driven right now. No release is being prepared, and the
tier below records what a release would need instead of gating what is worked
next: a session closes out correctness, cleanup and open review findings
without starting an item here, and the tier is re-read before release work is
scheduled. Each dependency still names what its item waits on, so no item is
promoted by being skipped.

### Blocks the current release

| Item | Difficulty | Release relevance | Dependencies |
| --- | --- | --- | --- |
| Developer ID signing restored | D4 | release blocker | The signing host's account identity and notarytool profile, which live outside this repository |
| The release and update chain qualified | D4 | release blocker | The restored signing identity and the R4 external candidate receipts that bind it |
| Native macOS input qualified | D4 | release blocker | Serialized interactive time and Accessibility permission; native evidence does not run beside itself |
| Vulkan presentation qualified | D4 | release blocker | The candidate build's native presentation path and serialized interactive time; the background Qt captures are not presentation evidence, and the resize tails still need candidate measurements |
| The live CLI routes qualified | D4 | release blocker | Each adapter probed against its own installed binary and version; source or schema presence alone does not qualify a route |
| R1 process lifetime qualified: service death, and an actual reboot through the login helper restoring the agents | D4 | release blocker | A real reboot and a service-death receipt; the simulated power losses in `scripts/check_restore.py` do not qualify it |

### Relevant next

| Item | Difficulty | Release relevance | Dependencies |
| --- | --- | --- | --- |
| The measured frame, switch, and history-decode hotspots optimized | D3 | parallel polish | The eight-session measurement and the budgets it promotes, as the baseline any optimization is measured against |
| The thirty-two session scale qualified | D3 | parallel polish | The optimized hotspots and the budgets the eight-session measurement promoted; the scale run is measured against those budgets rather than asserted ahead of them |
| A ratcheted QML static gate added, and the remaining monoliths decomposed | D3 | parallel polish | The line-count ratchet and the debug-hook index as the shape a static gate takes; the decomposition is bounded by the ratchet it tightens |
| Opt-in per-session native CLI hooks adopted | D4 | parallel polish | The [Codex native hooks open choice](#open-choices): turn starts and approval requests need a live relay-loss and trust receipt, and lapis never installs global hooks |
| Remote sessions and threads graduated to multi-host | D4 | parallel polish | The [remote threads](#remote-threads) contract and its one-host evidence; every further host is qualified on its own |
| The headless browser slice delivered | D4 | parallel polish | The items in the [blocks the current release](#blocks-the-current-release) tier: the headless slice begins only after R1 and R4 close |

### Deferred

| Item | Difficulty | Release relevance | Dependencies |
| --- | --- | --- | --- |
| The rest of the browser ladder | D4 | deferred feature | The headless slice and each checkpoint's own named receipt; the later checkpoints stay behind the first |
| The extension system beyond its schema and fixtures | D4 | deferred feature | The [extension transport open choice](#open-choices) and the extension ladder's own phase gates |
| A third CLI adapter | D4 | deferred feature | The two qualified adapters; a new CLI is qualified against its own installed binary, version, and request kinds |
| The phone companion | D4 | deferred feature | The [workspace registry read contract](#the-workspace-registry-is-a-read-contract) and the phone gateway's own qualification |
| A Linux desktop target | D4 | deferred feature | A named distro, toolkit backend, display server, and workload; the portable boundaries stay, and no Linux claim exists yet |

## Native browser utilization

The next web objective is a native, service-owned browser surface: agents use
bounded `lapis web` CLI operations against headless views and never require an
external browser, an MCP transport, a visible GUI, or a caller-named browser
profile. The September [web-surface research](../evidence/web-surface-research.json)
selected the boundary; the current [W0 engine receipt](../evidence/web-engine-probe.json)
exercised the pinned runtime. Research does not authorize W1 while R1/R4 remain open.

The ladder below is ordered and non-collapsing. Passing one checkpoint does not
promote the next, and no checkpoint makes lapis a general-purpose browser.

| Checkpoint | Bounded slice | Exit evidence |
| --- | --- | --- |
| W0: engine probe | Implemented as an explicit opt-in runner. It pins the exact macOS arm64 stable CEF artifact, verifies size and both digests, overlays a hidden lapis-owned Alloy windowless host, and exercises BGRA `OnPaint`, trusted host input, in-process Accessibility/DOM/Runtime DevTools methods, bounded process sampling, scoped listener checks, and contract-safe cleanup on a local fixture. | `evidence/web-engine-probe.json` records the resolved version, artifact digests, source digest, toolchain, twenty consecutive lifecycle-gated passes, semantic replies, frame observations, memory, and cleanup. It also records that SDK/codesign/redistribution inventory remains open and pixel hashes are not a determinism contract. |
| W1: headless vertical slice | After R1 and R4 close, add `services/web/` with one service-owned engine tree and isolated per-view request contexts. Register the deterministic bootstrap host-side for new documents, with a heartbeat and explicit degraded state. Expose only `status`, `open`, `navigate`, `snapshot`, `click`, `wait`, and `close` over a private versioned socket; the CLI emits one bounded JSON envelope and meaningful exit codes. `lapis.web.page-state/1` snapshots carry semantic roles/names/states, frame and shadow boundaries, geometry, visibility and affordance, content-derived refs, navigation/view epochs, bounded diffs, and bootstrap health; refs are re-resolved at action time and stale refs reject rather than guess. | Real local fixtures, including full navigation and SPA-style route change, pass through the CLI without a GUI. A deliberately broken bootstrap makes injection health explicit; malformed/stale actions never execute. |
| W2: GUI compositing | Add a `WebSurface` beside the terminal surface. Upload bounded dirty BGRA regions through public Qt scene-graph interfaces, use the same focus/IME ownership policy, and keep previews throttled, non-interactive, and never view-resizing. | Background Qt and native macOS input evidence cover typing, IME, selection, and refusal while the user owns input; terminal latency gates do not regress. |
| W3: attention and approvals | Register `adapter_id` `web`; classify login/captcha, form submission, download, upload, clipboard, payment, and navigation-risk actions. Decision tokens bind the current view, navigation epoch, target, and arguments. | Risky fixture actions block for an explicit user decision and retire only that request. Page text can request attention but never act or redirect focus. |
| W4: credential import and isolation | Permit explicit user-initiated import only. Start with a `storageState` interchange file; Chromium-family disk import requires a later reviewed probe under lapis' final code signing. Cookies and storage enter one in-memory isolated context before first navigation, are never exposed by a verb/event/receipt, and are never copied as a profile directory. | User-consented fixture login passes; fixture credential bytes appear in no CLI output, event, log, or receipt; cross-view isolation and revocation/destruction tests pass. |
| W5: workload and publication | Exercise the assembled package with eight concurrent web views under controlled navigation/output load, then record memory, frame/action latency, and idle cost. Complete dependency notices, inventory/SBOM, and the pin/update policy. | One candidate-scoped receipt reports p50/p95/p99 and recovery on service/GUI restart. A 32-view workload is a later separate scale claim. |

CEF is the current W0 engine because the pinned 156.0.30 / Chromium
156.0.8078.96 standard artifact passed the hidden host probe. The runner never
exposes remote DevTools, caller JavaScript, page-dispatched input, or a caller
profile. WKWebView remains a display candidate without a qualified headless
control path, and a separately supervised Qt WebEngine host is the recorded
alternative if a later W checkpoint fails. Neither is a silent substitution.
External-browser CDP attachment remains a different capability and does not
solve profile ownership or process cleanup.

The userscript and browser-agent prior art is deliberately narrowed to the
deterministic parts lapis can own: host-registered per-document bootstrap,
semantic state derived from accessibility and DOM boundaries, stable refs with
action-time re-resolution, explicit stale-ref rejection, and trusted host input.
For browser control, arbitrary caller scripts, browser extension capability
grants, and debugger attachment do not become the public surface. A separately
installed Studio package is a different boundary and receives no browser,
debugger, page-input, or profile authority merely by being an extension.

Firefox supplies a future model-isolation pattern, not a W0 dependency: run
advisory classification in a separate inference process, pin runtime and model
revisions, verify downloads, enforce an allowlist and bounded cache, and never
let an annotation act, focus, navigate, or approve. No model runtime is added in
this milestone.

## Extension system

The contributor surface is the contract in this section, not a fork of the
desktop or an in-process plugin. A Studio-style contribution is an explicitly
installed `lapis.extension/1` package with a validated manifest, literal-argv
descriptors, negotiated capabilities, extension-scoped state, and one
out-of-process sidecar when executable logic is required. Lapis renders
declarative slot models; extensions provide neither QML nor pixels.

The contract exists so a contributor can build a Lapis Studio-style companion
without forking the desktop, linking private C++ objects, loading third-party
QML into the app, or speaking the internal session wire. Nothing in it is
implemented or advertised as a product capability yet; [status](status.md) owns
that.

Lapis Studio is treated as a second client of a live workspace, never a second
owner of that workspace. Its extensions can inspect workspace state, present
declarative panels and commands, and eventually ask Lapis to perform actions
that Lapis already owns. They cannot replace the renderer, own a PTY, route
approvals, or move keyboard focus.

The first supported package is therefore an explicitly installed extension:

- a versioned manifest and capability list;
- an optional data-only CLI descriptor for the harness catalog;
- an optional out-of-process Studio entry point;
- host-rendered declarative UI slots;
- extension-scoped private state;
- fixture-based protocol and manifest tests.

This choice preserves the existing crash domains. Extension code never runs in
the GUI process or a session service: a GUI crash already removes the
workspace view, and the session service's process-group guard kills the live
agent group when that service dies. Sidecars are separate processes whose
malformed, stale, hung, or crashed state degrades to explicit
`unknown`/`unavailable`. They never own, start, adopt, or terminate services or
PTYs, assign focus, inject keys or paste, answer approvals, speak session wire
v6, use `workspace-control.sock`, or read private workspace state files.

### Trust and package identity

Protocol exclusions are API boundaries, not an operating-system sandbox.

An extension package is installed by an explicit user action. Installation
presents its identity, developer, resolved absolute executable path, executable
digest, bundle inventory digest when applicable, manifest digest, requested
capabilities, and protocol range before enablement. Presence on disk does
nothing. Lapis re-verifies the executable and manifest digests before every
launch; a changed path or byte sequence requires fresh consent. A manifest
digest alone never authorizes replacement executable bytes, and extension
commands are never resolved afresh through `PATH`.

For X2 development, an enabled sidecar runs with the user's normal privileges.
It is not OS-confined. The capability contract governs the supported protocol
and Lapis-owned UI, but it does not make an untrusted executable safe. Consent
must say this plainly: installing a Studio package is trusting that package
with the user's local privileges, just as installing a CLI is. Production
automatic start requires a separate reviewed decision to retain that explicit
trust or add a named, enforced restriction before sidecars are supervised.

The manifest contract is `lapis.extension/1`. A major mismatch fails the whole
package, with no partial catalog entries or sidecar start. Unknown fields may
be ignored only when their capability is known; unknown capability names fail.
Identifiers are unique and cannot shadow a built-in harness such as `codex` or
`claude`.

Executable fields are literal argv. They accept no shell string, environment
expansion, command substitution, caller script, dynamic library, QML module, or
debugger attachment. This is a Studio package identity, not a browser-content
capability and not a mechanism for a web page to obtain host authority.

### Capabilities

Version 1 has three capability groups:

| Capability | Grants | Does not grant |
| --- | --- | --- |
| `harness.descriptor` | A terminal-adapter CLI descriptor with only `id`, label, resolved absolute command, literal default argv, model-argument shape, and resume option | A Codex or Claude adapter, update command, probe behavior, response routing, or a process owned by the extension |
| `workspace.observe` | Versioned read-only workspace DTOs and coalesced state events | Direct reads of private workspace files, the session wire, transcripts, credentials, or workspace-control |
| `ui.slot` | Declarative models for named Lapis-owned UI slots | QML, JavaScript, pixels, native views, focus, keyboard, paste, or arbitrary layout |

Actions are deliberately absent from v1. A later major version may add a
separate `workspace.command` capability for operations Lapis already owns. It
must use per-command consent, explicit confirmation for destructive work, and
the desktop's existing error and audit paths. Even then, an extension cannot
compose raw CLI invocations, bypass the harness catalog, or obtain a direct
PTY, session, adapter, browser, or focus handle.

### Sidecar process and protocol

When an enabled package declares a Studio entry point, Lapis starts one
sidecar process for that package. The sidecar is not a session service and is
not loaded into the GUI. It may be manually launched during development;
production automatic start and supervision wait for the process-lifetime R1
result.

The transport is newline-delimited JSON-RPC 2.0 over stdio for the development
slice. An owner-only local socket is the later alternative when a second
Lapis-owned process needs to reach the same sidecar. The host is the sole
handshake initiator: it sends `initialize`, the sidecar replies with its
supported protocol range and selected capabilities, and neither side may wait
for later methods while that request is outstanding. Payloads are bounded,
schema-validated, and versioned. Exact byte and timeout limits must be selected
with a resource-safety rationale and regression tests; they are not part of
this architecture decision.

The protocol exchanges stable data-transfer objects, never serialized
`Workspace`, `Agent`, `Config`, transcript, attention, browser, or adapter
objects. Initial DTOs cover only workspace summary, categories, agents,
attention summaries, and extension health. Conversation and artifact reads are
a separate future capability with their own privacy review.

### Events and UI

Host-to-extension events are observations from the workspace DTOs. They are
published publish-to-publish: the first change after quiet is delivered
immediately, sustained changes coalesce to a deadline, and the deadline
publishes the newest state rather than replaying stale intermediate states.
Queues are bounded and report lag or explicit loss. Events never run on the
terminal input path.

Extension UI is a model, not code or pixels. A v1 slot registry may provide a
sidebar section, stage-adjacent inspector, Commands entry, Settings section, or
status segment. Models are limited to labels, details, badges, rows, bounded
action references, and simple declared controls. Lapis owns theme, layout,
accessibility, keyboard navigation, focus, IME, selection, paste, and reduced
motion. A malformed model makes that slot explicitly unavailable; it never
falls back to executable content.

### State ownership

Each extension owns private state under an ignored, owner-only,
extension-scoped runtime directory. Lapis records enablement, package digest,
protocol range, health, and user-visible diagnostics separately.

Extensions never write `workspace.json`, `gui_state.json`, `agent_state.json`,
`factory_state.json`, `attention.jsonl`, or Lapis configuration sections. They
do not read these files directly. If a future judge or artifact capability is
added, it goes through a versioned protocol sink that preserves the existing
rule that live workspace state outranks external judgment.

### Failure and performance

A missing, stale, malformed, hung, or crashed extension is explicit
`unknown` or `unavailable`. It cannot block terminal input, answer a request,
close an agent, or change focus. A sidecar restart gets a new epoch and must
re-negotiate before its prior UI or state is trusted.

The only reviewed performance budget today is the existing 20/30/35 ms input
budget. No synchronous extension work may occur in key handling, paste, IME,
terminal publication, or renderer submission. Extension dispatch happens after
input publication and visible frame presentation. Idle extension UI must not
draw or wake the renderer. A hidden CEF view already costs six processes and
roughly 570 MiB RSS in the recorded W0 probe, so a web view is not the Studio
logic host; one may later display selected rich content only under the separate
native-browser ladder.

Startup, IPC, resource, crash-containment, and contributor-iteration numbers
must come from named extension-host workloads before any is promoted to a
release budget. The absence of those measurements is a gate, not permission to
infer a budget from the session service.

### Delivery ladder

| Phase | Bounded slice | Exit evidence |
| --- | --- | --- |
| X1: schema and fixtures | Manifest parser, capability validation, terminal-only literal-argv harness descriptors, protocol schema, malformed and compatibility fixtures, and an offline test kit | Contributors can validate a package and replay protocol fixtures without rebuilding the desktop; no sidecar or UI is enabled |
| X2: observation sidecar | One manually launched, explicitly trusted process per enabled extension; host-initiated negotiated JSON-RPC; read-only workspace snapshots; coalesced events; and one declarative slot | Fuzz, slow-reader, lag, malformed-DTO, stale-epoch, digest-change, and crash cases leave terminal input and agents intact |
| X3: limited commands | Only commands Lapis already owns, with command consent and destructive-operation confirmation | Every rejection, audit, rollback, and authorization case has focused tests; no direct process, PTY, session, browser, or focus handle appears |
| X4: lifecycle and qualification | Production trust/supervision decision, start/stop, degradation, epochs, restart policy, idle cost, IPC tails, and contributor iteration | Named M-series workload receipts cover GUI close/crash/reopen, sidecar death, stale state, and visible/hidden UI without regressing terminal input |

No phase may displace the current release order. Production supervision waits
for R1; browser-backed panels remain behind the separate W ladder.

## Codex route

A local Codex agent is Codex's own TUI under the session service's PTY. The
service starts it with `-c notify=[...]` before every other argument (unless
the arguments already set `notify`), makes a 32-hex-digit hook nonce, binds it
to the agent's `TerminalHookChannel` itself, and puts the nonce, the Python
relay (`services/session/src/terminal_hook_relay.py`) and the PTY device in
the agent's environment. After each finished turn Codex runs that program: the
relay writes the event's bounded metadata (`type`, `thread-id`, `turn-id`) to
the device as an OSC 7717 frame, which the service removes from the output,
and then runs the person's own effective `notify` from
`$CODEX_HOME/config.toml` layered with the selected
`$CODEX_HOME/<profile>.config.toml` (read without `tomllib` on python3 before
3.11). `NotifyTurns` marks the turn
finished; submitted input returns the status to the output estimate. The
event's `thread-id` is the conversation to resume, recorded as an observer
identity because the nonce is never printed to the terminal. The nonce is not a
secret from Codex or its configured notify command: both inherit it. Codex's
default shell environment also inherits it, although
`shell_environment_policy` can filter it from tool commands. The nonce rejects
terminal text that does not carry the channel value; it does not identify the
emitting process or isolate the notify program from Codex. A thread whose
rollout's first line names a parent is a subagent's and is skipped. Remote
Codex agents use the
same relay through their login shell's preamble (`withRemoteHooks`).

Saved arguments and the `lapis-codex-v1` launch fingerprint are unchanged, so
a service started by an older lapis (a `codex app-server` beside a `--remote`
TUI) still attaches; its requests show read-only until the agent is reloaded.
The notify route reports no turn start, approval request or interrupted turn;
between finished turns the status is estimated from output, and every request
is answered in Codex's terminal. Upstream has marked `notify` legacy in favor
of the hooks engine below; if a release removes it, Codex status falls back to
the output estimate.

### Codex native hooks (research)

Codex upstream ships a Claude Code-style hooks engine, enabled and stable. The
surface below is source-verified at inspected checkout `1f69eb089d`, whose
upstream merge basis is `17f29f3ff8`; upstream stable at the survey time was
0.163.0. It is recorded in
[codex-hooks-surface evidence](../evidence/codex-hooks-surface.json). It is
design evidence only: lapis installs no hooks and claims no hook response
capability. Codex does not replay hook runs through thread history.

Verified surface: twelve events (PreToolUse, PermissionRequest, PostToolUse,
Pre/PostCompact, SessionStart/End, UserPromptSubmit, SubagentStart/Stop,
Stop, Interrupt) with command, MCP-tool, prompt, and agent handlers, sync or
async execution, thread or turn scope, per-event JSON schemas, and
Claude-compatible decision JSON. PreToolUse can block a call and rewrite its
input. PermissionRequest handlers return Allow or Deny, folded
any-deny-wins, decided in core before Guardian or user approval UI. Stop
carries a continuation guard, a changed-files list, and an internal
memory-consolidation target, so a Stop hook never proves task completion;
handler-added context spills to disk past a 2,500-token default. Since the
surveyed 0.157.1, the app-server gained `hooks/list` (per-cwd hook inventory)
beside the existing `hook/started`/`hook/completed` run notifications, and
hooks additionally distribute through the plugin marketplace with
content-hash trust.

A hook that reports turn starts and approval requests through the same
terminal relay would recover what the notify route lacks; one that answers
approvals changes the agent's execution policy and stays per-session opt-in.
The earlier app-server H0 receipt is retained in
[Codex hooks H0 evidence](../evidence/codex-hooks-h0-20261018.json).

## Release gates

**R1, process lifetime.** The window starts each agent's session service and
does not own it afterwards: quitting the window leaves the service and its
agent running where the OS permits background execution, and clients attach by
validated identity. On macOS 27 that means the Allow in the Background and
old-app conditions in [install](install.md); otherwise macOS ends the agents.
The login helper restarts agents whose services died with the Mac. Restart of a
crashed session service is not implemented. Qualify GUI close/crash/replacement,
service death, login/logout, and reboot. Same-child survival and replacement
with a new epoch are different outcomes and must be reported separately.

**R2, input integrity.** Paste admission, mode-aware encoding, attachment
identity, cancellation, and reconnect reporting stay service-owned. Candidate
acceptance compares actual PTY bytes and bracket markers under a full queue,
slow reader, focus/IME transition, and disconnect. Background Qt evidence does
not replace native macOS presentation.

**R3, account identity.** lapis neither chooses nor holds CLI credentials:
each CLI starts with the sign-in its machine or ssh host already has, and a
remote command saved with a retired plan preamble loses it at its next start.
Uncertain approval operations never replay automatically.

**R4, package and update provenance.** The manifest binds source, version,
dependency inventory, notices, app, DMG, appcast, and six external candidate
receipts: downloaded-asset verification, notarized staged verification,
fresh-user Finder launch, installed update with live sessions, update-failure
recovery, and registry/history migration rollback. No current receipt satisfies
these gates.

**R5, workload and support.** The first measured workload is eight local
sessions: one active stage plus seven previews, with bursty output, history
paging, and reconnect. Record rates, duration, warm/idle transitions,
input/switch/frame tails, memory, descriptors, disk, and idle CPU/GPU. A
fresh-user environment must diagnose missing CLIs, registration/permission
failures, and service disconnect without developer tools.

## Open choices

| Topic | Current position | Decision gate |
| --- | --- | --- |
| Codex native hooks | Research only; the notify route reports finished turns | A per-session hook relayed through the terminal would add turn starts and approval requests; it needs a live receipt for relay loss and trust, and lapis never installs global hooks |
| Native browser surfaces | W0 is an isolated engine probe; W1 begins only after R1/R4 close | Promote each checkpoint with its named runtime, input, isolation, credential, and workload receipt |
| Extension transport | stdio is the X2 development transport; an owner-only local socket is the later multi-client candidate | Choose the production transport only from measured IPC, supervision, credential, and crash-recovery evidence |
| Performance thresholds | Existing 20/30/35 ms input budget is the only reviewed budget | Promote switch, frame, sustained-output, or memory numbers only from named candidate workloads and tails |

## Deferred work

The following are not release dependencies and must not displace the delivery
order: new adapters, a provider-routing framework, a second terminal engine,
web views, native Codex hook routes, multiple windows, automatic carousel,
widgets, triggers, Keychain
fill or Touch ID, Linux UI, and broader OS/CLI support claims. Existing
prototype code and receipts remain valid dated observations, but no prototype
becomes an advertised capability through this plan.

Optional prediction features remain off the critical path.
Their provider calls, account identity, logs, and input behavior need separate
reviewed contracts before they are enabled by default.

The [priority triage](#priority-triage) gives the deferred tier its difficulty
and dependency: the rest of the browser ladder, the extension system beyond
its schema and fixtures, a third CLI adapter, the phone companion, and a Linux
desktop target. That tier ranks work this plan does not schedule, and it adds
nothing to the list above. The opt-in per-session native hook and the headless
browser slice are ranked in the triage's relevant-next tier and stay behind the
open choice and the release gates they name, so a web view and a native hook
route still wait for their own gate before anything is advertised.

Explicitly not yet, and named here so that no second list grows elsewhere: a
generated CLI metadata manifest, which would replace the mirrored tables the
harness parity test keeps in agreement; Studio shims or private APIs;
in-process plugins and third-party QML; the browser, which waits for the
release and native items it depends on; the retired supervisor path that would
have restarted a crashed session service, removed rather than left half
supported, so no crash restart exists by design: after a service crash the
agents are restored by reopening the normal workspace, and each agent keeps
its last screen until lapis next opens; desktop-routed approval responses,
because every agent still takes its answers in its own terminal; and
capacity claims made ahead of the measured workload. The routing framework,
the multiple windows, and the suggestions that would become default-on are
already named above and stay named there. Each item needs its own reviewed
contract before it becomes an advertised capability.

## Verification discipline

1. Start from the relevant [status](status.md) row and the required-check
   matrix in [CONTRIBUTING](../CONTRIBUTING.md#checks), not from an old
   narrative section.
2. Select the smallest check that can fail on the contract being changed.
   Focused source, sanitizer, real adapter, background UI, native input/GPU,
   package, reboot, and soak evidence are distinct and are not interchangeable.
3. Reuse unchanged evidence only with its original source, platform, dirty
   state, and non-claims. Re-run the assembled integration gate once after
   dependent changes combine.
4. A worker's green test is implementation evidence, never parent acceptance.
   The integrating owner reviews the diff and observes real process or UI state.
5. Every non-trivial batch writes a sanitized receipt. Candidate receipts bind
   exact source and artifact hashes, commands, OS/CLI versions, results, known
   limits, and recovery instructions.
6. Update status only when behavior passes the check that owns its claim. Use
   implemented, exercised, measured, and proposed precisely; silence or a live
   process is not automatically completion.

## Contracts to preserve

### Session identity and process boundaries

Every session has a stable lapis ID. Sessions own PTYs and terminal engines;
every agent, Codex included, is its ordinary CLI. Observers (Claude Code's hook
socket, the terminal hook channel) are service-owned, so GUI detachment does
not invalidate a healthy source.

The window starts a session service only for a create-mode attach, passing the
session ID it chose, and then attaches with that ID; later attaches use the
saved descriptor. A failed start leaves the agent disconnected with the reason
shown; the connection does not launch the service again by itself.

### Verified adapter contracts

Adapters declare observation, response, and reconciliation separately. Supported
protocols are preferred; verified hooks are next; launcher exits, bells, and
prompt heuristics are advisory only. Preserve source request, thread, turn,
item, connection-epoch, and typed-ID identity. Deduplicate events, detect gaps,
and retire only the request actually resolved.

Source transport loss makes requests stale and disables replies until
reconciliation. A returning GUI refreshes service state before enabling actions.
Attention attachment identities remain separate from source epochs so delayed
input cannot target a reused request. Codex and Claude qualification is pinned
to the installed binary/version and request kind actually exercised.

### Agent-mode identity and debug hooks

The CLI identity of an agent mode, the option a person types, and the flag the
session service reads live in one table, `agent_mode_identities` in
`services/session/include/lapis/session/launch_spec.hpp`. The desktop and the
service read that table; the launch qualification script mirrors the flags in
Python, so a renamed mode has to be renamed in the table and in that mirror.
`services/session/src/launch_spec.hpp` is a forwarding header for that table,
never a second copy.

Every debug hook is indexed in [debugging](debugging.md) and enforced by
`scripts/check_debug_hooks.py`, which `just quality` runs: a switch added
without an index row fails the gate, and an index row whose switch is gone
fails it too. The check compares identifiers, not line numbers, so the file
and line it prints are where the hook lives today.

### A lapis Shell's aliases

A `shell` agent (`AgentMode::shell`, the catalog's `shell` entry, the option
`--shell`) is the person's login shell under the service's PTY, started as a
login shell in the agent's folder (`-l -i`, before any configured argument;
`$SHELL` is taken with or without its folder). The window passes the aliases
as one JSON object in `LAPIS_ALIASES`, keyed by the CLI name typed, for the
CLIs whose turns lapis can report (Codex, Claude Code, OMP): `args` (the
person's configured arguments, added first to every run), `mode` (the approval
mode as that CLI's flags, added only when the typed command is the CLI's own
screen and names no mode; `modeOptions` says which names one), `program` (the
program as the window resolved it, for a `PATH` that lacks it), `hooks` (the
adapter a CLI's frames arrive under: its own name, unless it goes by
another), `overlay` (OMP) and `nonce` (made by the service). The service makes
the nonces, reads `LAPIS_ALIASES` once and unsets it, and writes the table with
them to `aliases.json` in the alias folder, readable by the account alone:
nothing the shell starts inherits a nonce, the CLI in front included, so none
can speak for another CLI. The alias folder sits beside the agent's endpoint,
owner-only, holding that file, a link named after each CLI to the service
binary and the startup files bash and zsh read in place of the person's own. A
link of lapis's to a CLI no longer aliasedthe person's own. A
link of lapis's to a CLI no longer aliased is removed at the next start; a
file or link of the person's is never replaced. It never changes a CLI's
configuration or the person's shell files, and refuses a folder that is a
link, another account's, or readable by others instead of repairing it. The
window gives each list at most 32 words of 4096 bytes and the whole table 64
KiB, as the service reads them: words that do not fit are left out, and the
last CLIs' aliases go until the table fits. The window knows the configured
arguments and the new-agent defaults before it starts any agent, a restored
one or an explicit `--shell` launch included, so those Shells get the same
aliases; and an OMP overlay is written only once there is a private folder.

Run through a link, the service binary does not start a service: it plans the
run (`plan_alias`) and takes the CLI's place behind it (`run_alias`), ending
by the CLI's status or signal. It ignores the interrupt and quit signals from
before its start frame, and a termination or hangup sent to it alone goes on
to the CLI before each wait, its end still reported; one that comes once the
CLI is gone ends the alias itself. The name typed is a name: one with a
slash, or one a CLI cannot have, is looked up nowhere. The binary's
`--lapis-alias CLI` entry is read only when it was not started through a link
named after an aliased CLI, so the person's own `codex --lapis-alias claude
...` stays Codex's words. lapis's own words go first, where each CLI
takes them before a subcommand too: Codex's update prompt off and notify
program, Claude Code's `--settings` hooks, OMP's overlay in `PI_CONFIG_FILES`,
then the configured arguments, the mode, and what was typed. A word the person
supplied that already chooses one of these (a `notify`, a `--settings`, a mode)
is kept and lapis's is not added. The real program is the first executable of
that name on `PATH` past the alias folder and the service binary itself,
identified through `_NSGetExecutablePath` and never `argv[0]`, which a shell
may set to the typed word. `LAPIS_ALIAS_ACTIVE` in the environment marks a
nested run (a script the CLI runs, a shell it opens): it gets the plain
program and no words of lapis's.

The PTY cannot say which CLI is in front of a Shell, so the alias does: before
it starts the CLI, and after the CLI ends, it writes an OSC 7717 frame to the
PTY device named by `LAPIS_HOOK_TTY` (`lapis-event`, its nonce,
`{"type":"lapis-alias","event":"start"|"end"}`), to a terminal alone
(`isatty`), opened without blocking. The frames arrive on the terminal hook
route, whose channel a service binds to one CLI at a time; for a Shell it is
bound to every aliased adapter's name at once, each with its own nonce (at
most eight). A start clears the previous CLI's attention state, its durable
resume record included, and begins the new adapter's; an end, and every other
hook event, is honoured only from the CLI in front, so one CLI's hooks cannot
speak over another's. The service then names the CLI in the first line of
every attention snapshot's `diagnostic` (`lapis shell: codex`, or `lapis
shell` for none), a carrier that needs no wire change: an older client shows
the line and changes nothing else. The line is kept whole and what follows it
is cut to the snapshot's diagnostic bound (4096 bytes), on a character's end.
The window sets the mark only for a CLI its catalog knows, clears it when the
line names none, and keeps it when the agent's harness is set again.
The agent's `harnessId` stays `shell`, because launch, resume and thread logic
are keyed on that record; `frontHarness` and `markHarness` exist for the
sidebar mark alone. A Shell has no thread view, model, approval mode, update
or resume identity, and records no checkpoint. On another machine a Shell is
that machine's login shell with the configured arguments, without aliases.

### The new-agent form's folder search

The form's folder field asks one object for its rows (`FolderLibrary`, QML's
`folders`) and lists nothing itself. What the field holds is read three ways
(`parse_folder_query`): a path names the folder whose children are offered
and its partial name after the last slash; a path's partial name and each
word after a space are search words, lowercased; text that is not a path is
all search words, split at slashes and spaces. A searched folder's path must
have every search word, each after the previous one.

The rows come in two groups (`rank_folder_matches`). First the children of
the typed folder whose names start with its partial name, in the order the
form always used (`conversations::order_children`: the most active first,
work in a folder below a child counting for it, then by name with `_folders`
last), at most sixty. Then, only when the field has words, the searched
folders that have them: the most active first (`conversations::folderHeat`,
so a folder where an agent runs now or a conversation is recent comes before
a cold one), then the nearest to its root, then by name. At most a hundred
rows in all, and a child already listed is not repeated. A child shows its
name; a search result shows its path from the home folder (`~/src/lapis/`).

The searched folders are those below `newAgent.folderRoots`, the home folder
by default. A walk runs off the UI thread, breadth-first, so the folders
nearest a root are always found and a budget spent cuts the deepest level
rather than a wide one; it stops at 40,000 folders or 1.5 s, whichever comes
first. Those bounds come from `lapis_folder_walk_probe` on a developer Mac on
2026-12-13: a home folder held about 22,000 folders through five levels and
46,000 through six; one walk found 29,344 in the 1.5 s with cold caches and
all 40,000 in 0.4 to 0.9 s once warm, so the five nearest levels were always
covered. They bound what one walk may spend, not what a person may do. A walk does not enter a hidden folder, a
link, or a folder named `node_modules`, `Library`, `Caches`, `DerivedData`,
`Pods`, `__pycache__`, `site-packages` or `venv`. Each level's folders are
published as the level ends (a long list only when the walk ends), and the
form asks again when they change, so rows fill in while the person types. A
walk is fresh for sixty seconds and the form asks for one each time it opens;
the isolated fixture has no roots, so its rows are the same on every Mac. The
listing of a folder's children and the matching run off the UI thread too;
only the model assignment is on it, and a search's answer is applied only
while it is the latest one asked for. The walk reads a directory entry by
entry (`platform::folder_entries`), using each entry's own type, and asks
between entries whether its budget is spent or the library is being
destroyed, so one slow or large folder cannot carry the walk far past its
budget.

Return with a row highlighted starts the agent in that row's folder; Tab
completes the row into the field and keeps the form open. Return with no row
highlighted starts in the folder as typed, as before. Another machine's
folders are not listed: a remote listing needs its own contract.

### The outside-in entry

`lapis` is also typed in a terminal. A plain launch, with none of the options
that change what lapis starts (`--socket`, `--cwd`, `--new-session`,
`--discover`, `--ui-preview`, `--capture`, `--serve`, `--restore-agents`) and
with no agent mode or qualification, reads one word before `--` as the folder
to open: absolute, or relative to the terminal's own folder, so `lapis .` is
the common case. With an agent mode (`--codex`, `--claude`, `--shell`) or a
qualification (`--development-shell`, `--smoke-input`) the word is a program's
first, as it always was. Options come before the folder, as every option does
on this command line. A folder that is not one, a second word, or a folder
named to one of those launches ends the typed lapis with its reason (exit 2)
before anything starts (`read_entry` in `entry.cpp`).

A plain launch asks the lapis that already holds its workspace over
`workspace-control.sock` (`hand_to_owner`): one version 1 request, `open`,
with the folder, or an empty string for the window alone. The window answers
once it has shown the agent already open in that folder (compared through
every link, so a path by a symlink is the same folder) or started one there,
and then brings itself forward (`showRequested`: shown, raised, activated).
A started agent is as the new-agent form starts one with nothing chosen: in
the active category, named after the folder, with `newAgent.harness` when it
is installed and else the first CLI the picker offers that is, the CLI's own
model, the mode `newAgent.mode` gives, and its conversation's title in place
of the folder's once there is one. The typed lapis exits 0 on the answer and
starts nothing itself.

When no lapis holds the workspace, or only the windowless host does (which
answers that it has no window), the typed lapis opens a window and opens the
folder there as the window opens (`finish_entry`); with a host, it takes the
workspace over as any window does. Agents on another machine are never
matched: their folders are there.

This is a request the person typed, not something an agent's output asked
for. The focus policy's deferral of automatic changes, during typing, held
keys or a paste, is for changes nobody asked for; this one selects its agent
at once and brings the window forward, where lapis never takes the focus from
another application on its own. It approves nothing. Whether the window also
becomes the active application is for macOS to allow: lapis orders it front
and asks.

`open` is the only request a typed lapis makes of the window; the rest are
the phone's. That `lapis` is on a terminal's PATH is the person's or the
package's to arrange: the command is the app's own executable,
`Lapis.app/Contents/MacOS/lapis` ([agents](agents.md#starting-one)).

### The sidebar at the top

Where the navigation sits is a preference, and people differ: some want the
categories and their agents down the window's left edge, some across its top,
the way tabs are. `sidebarPosition` in `lapis.json` says which: `left`, the
built-in value, or `top`. Settings has it in General (**Category sidebar
on the**), Commands has **Sidebar at the top** and **Sidebar on the left**,
and each writes the one key (`Config::setSidebarPosition`, kept in
`config_layout.cpp` because `config.cpp` is at its line budget). Anything
else in a file reads as `left`.

The two positions are two views of one navigation, not two navigations. The
window's `shownGroups` (every category with its agents, or with the needs-you
filter on only those waiting on you), `focusedAgent`, the selection and the
drag state feed both; `TopBar.qml` calls the same window functions the
sidebar does (`clickAgent`, `selectCategory`, `popupAt`, `beginAgentDrag`,
`dropOnCategory`, `dropCategory`, `dropOnNewCategory`) and draws the same
status mark (`StatusMark.qml`). So an agent is shown, picked, moved or
renamed the same way at the top as on the left, and a change to the
navigation's behaviour is made once. The differences are geometry: one row
instead of a column, the group's line under its chips instead of down its
rows, a before-or-after drop marker instead of above-or-below, and a row
longer than the window that scrolls along its length (a wheel or a swipe)
while the agent on the stage is kept in view.

The bar takes no room from the stage's width. While the navigation is shown
the stage starts under it (the bar, its margin and a gap: `stageTop`), where
beside the sidebar it starts flush with the window's top; while the
navigation is hidden, or the window is too narrow for it, the title line over
the stage takes the bar's place as it takes the sidebar's. Command-B slides
the bar down from the window's top edge as it slides the sidebar in from its
left. The change of position itself is instant, as a config load is.

### The workspace registry is a read contract

`runtime/workspace.json` is not private to this repository. An external
companion reads it to list categories and agents, and talks to agents through
the `lapis-peers` CLI rather than through our transport. Two rules follow.

Lapis Studio is an external, highly experimental MIT tool; its use of the
`runtime/workspace.json` read contract and the `lapis-peers` inbox fallback is
advisory compatibility, not a Studio support guarantee, a stable Studio API, or
a constraint on lapis's own runtime, phone gateway, or peer-safety behavior.

Its root is `LAPIS_HOME` when that is set, else `~/.lapis` in a packaged app
and the checkout in a development build; a reader that hardcodes `~/.lapis`
finds nothing in a development build. A peer message is only a peer turn when
it carries the `lapis-peers` envelope our transcript model parses
(`apps/desktop/src/transcript.cpp`); anything else arrives as an ordinary
prompt. One exception: a hook wake whose reason opens with
`lapis-peers inbox (not an error):` is a peer's message with an unknown
sender even without an envelope, because the inbox preface alone already
names the peer channel. That case is pinned by the transcript test, so it is
part of the contract rather than an accident.

### Attention and keyboard ownership

Only desktop focus policy assigns keyboard ownership. Agent output can request
attention but cannot redirect input. Typing, held keys, paste, IME composition,
selection, dragging, and modal work defer automatic focus changes. lapis never
splits a paste or composition or steals OS focus while another application is
active.

Session positions stay stable. Manual navigation, pinning, snoozing, and an
opt-in carousel must not starve quiet sessions. Viewing or acknowledging a
request never approves it. No current adapter routes a response: every agent
takes its answers in its own terminal, and the service refuses a decision an
older desktop sends.

The window draws status, not attention: an agent's mark shows what it is doing
(working, done, waiting on an answer, lost, unknown, ended) and never whether
the person looked at it (decided Nov 11, 2026, after unseen dots and counts
re-flagged agents the owner had already read). The desktop still keeps one
unseen mark per agent for Tab, the chime and `agent_state.json`, owned by
`Workspace` (the rule is written above `Workspace::looking` in `workspace.cpp`):
a finished turn or new request marks it once unless the person is looking
(stage agent, window active, input within two minutes); looking by any path
clears it for good; transient statuses and reconnects never re-mark a seen turn.

The one drawn exception is the sidebar's solid dot (`Agent::dotVisible`, Nov
20, 2026): unseen marks from quiet output (`Need::quiet`, 65% of them in
`attention.jsonl`, firing mid-turn while agy and Codex run tools) re-flagged
agents falsely, so the dot lights only for a confirmed end: an observer's
finished turn (`Need::finished`), a finished-while-away turn an observer
reported, or agy's transcript. For agy, `Workspace` stats `transcript.jsonl`
(else `transcript_full.jsonl`, or a remote agent's existing mirror) every two
seconds and reads only the last 64 KB when it grew: a last complete line that is
a `PLANNER_RESPONSE` with status `DONE`, text and no tool calls at a new
`step_index` is a finished turn; a new `USER_INPUT` clears the dot. History
present on first sight marks nothing. The dot clears with the unseen mark or
when the status turns to working, and `saveMarks` keeps it (`"dot"`), so a
restart restores confirmed dots only.

### Terminal rendering and pacing

The service screen is authoritative; desktop snapshots are replaceable caches.
Preserve Unicode, shaping, wide cells, escape-sequence behavior, resize, IME,
selection, clipboard, and accessibility. Focused terminal glyphs render 1:1 on
a whole-device-pixel cell grid. Only bounded previews may scale snapshots down,
and scaled previews never resize PTYs. A category model reset releases visible
preview delegates, while delegates already pooled by scrolling may be rebound.
Pooling a preview must make its terminal surface invisible and stop viewer
registration; off-screen cards are not retained as live render surfaces.

An inline agent renderer can rebuild its scrollback on a PTY resize by erasing
every kept row and replaying the transcript (OMP's default
`tui.resizeScrollback: rebuild`, and Kimi). Local OMP agents receive a
lapis-owned `PI_CONFIG_FILES` overlay that sets `tui.resizeScrollback:
preserve`, so a resize repaints only the viewport. A user's existing overlays
are kept, and the lapis overlay is appended after them. Remote OMP agents keep
the remote machine's own configuration; lapis does not copy its local overlay
over ssh.

Typing while scrolled back returns the live screen, or sends a full-screen
program to its bottom on the same ordered connection before the key. That
return debt is tracked for programs that report the mouse (wheel notches) and
for those that scroll with arrow keys, and is reset when the program's screen
changes. `scrollToBottomOnTyping` gates the behavior.

Rate limits measure publish-to-publication time and publish the newest state at
the deadline; they never queue stale snapshots or tax the first event of a
burst with a full interval. Debounce is a separate named feature where waiting
for quiet is intentional. Hidden panels stop drawing while their output remains
bounded and consumable. Static scenes sleep.

### Visual view loading and switching

One `TranscriptModel` is re-pointed at the selected agent's conversation file;
the desktop keeps one list view over it. Switching never waits for a parse:

- **Kept threads.** Every conversation read stays parsed (its reader, file
  offset, opened work and scroll place) while it fits `visual.keepMB` (default
  1024 MB, counted as about three times the text the reader holds, which is
  what the process footprint was measured to grow by) and `visual.keepThreads`
  (default 32), least recently shown first out; the shown one is never let go.
  Showing a kept one reads only the bytes its CLI wrote since.
- **Cold threads.** A conversation not kept shows its end at once: about the
  last 1 MB, read on the GUI thread (1 to 10 ms measured), further back up to
  4 MB until it holds two turns' starts, shown from its second turn so no turn
  is missing records before its prompt (Codex readings start at a turn's
  `task_started`). The whole file is read on a pool thread, plus an 8 MB tail
  first when the file is over 16 MB and the first tail is short; the whole
  reading replaces the tail in one reset while the view keeps its place.
- **Read ahead.** With `visual.all`, about four seconds after launch the
  workspace hands the model every local agent's conversation, most recently
  written first; one low-priority thread reads them whole, one at a time,
  only into room the budget has (never pushing out one the person showed).
  Every 5 s one kept conversation whose file grew is brought up to date on
  that thread from a copy of its reader, only the new bytes.
- **Making rows.** Before the rows are replaced the view gives the list no
  height and no cache buffer, so the reset makes no delegates; placing the
  view at its end (or its kept place) and then restoring the height makes only
  the rows on screen. The 2000 px cache fills back in 250 ms later. A reply is
  styled in a scratch document and copied into its row's document in one edit,
  so its text is laid out once.

Measured with `lapis_transcript_capture --switch` over 20 local
conversations (16 Claude Code, 2 Codex, 2 Antigravity, 9 to 358 MB, 1.86 GB
in all), offscreen with software rendering, on a machine under other load
(load average 16 to 33; runs vary by up to 2x). In the quieter run, a switch
to a kept thread reaches its first frame at p50 28 to 40 ms, p95 39 to 46 ms;
before, a switch among 20 agents missed the six-thread cache and was blank for
p50 175 ms, p95 0.84 s, and switching between two kept threads was p50 16 ms,
p95 97 ms. A thread not read yet shows its end at p50 34 ms, p95 54 ms, the
whole history by p95 0.79 s. Idle CPU with 19 kept: 0.25% of a core. The
footprint with all 20 kept was 489 to 774 MB across runs (320 to 435 MB
before with six). Native GPU presentation and a real window are not measured.

### Remote threads

Decision (2026-11-13): a Claude Code agent on another machine shows its thread
by mirroring its conversation file to this Mac and parsing the mirror locally
with the same `TranscriptModel`. `RemoteThreads` (owned by `Workspace`, GUI
thread) runs one helper per shown conversation: `remote_thread.py`, sent on
ssh's standard input to that machine's `python3` (`ssh -o BatchMode=yes -o
ConnectTimeout=10 -o ControlPath=none -o ServerAliveInterval=15 -o
ServerAliveCountMax=4 -T -- <host> python3 - follow ...`, the precedent Tab's
remote helper set), which streams length-prefixed frames (hello, tail, data,
reset, missing, error) into `<runtime>/remote/<host>/<id>.jsonl`. It resumes
at the mirror's size after checking the file's inode, first 4 KiB and size;
a file over 4 MB sends its end first into `<id>.tail.jsonl`, shown until the
mirror has caught up past it. The conversation is the one the agent's hooks
last reported through its terminal, a `relayed` resume record the session
service now keeps, which also makes restarts resume it by rewriting the
remote command's `s=<id>`. Decision (2026-11-18): an Antigravity (agy) agent
on another machine is mirrored the same way, into
`<runtime>/remote/<host>/<id>/transcript_full.jsonl` (agy's file name, so
`format_of` reads it as agy's). agy never names its conversation, so its
helper runs with `--discover` and finds it there: the presence lock an agy
process working in the agent's folder holds open (Linux `/proc`), else that
process's one open conversation database, else agy's
`cache/last_conversations.json` entry for the folder. An open database or that
record never takes a conversation another agy process holds locked, never
moves a followed one, and several agy agents in one folder decide nothing; a
lock that differs from the followed conversation sends a `C` frame and lapis
restarts the helper on it. A `--conversation <id>` in the launch is the
initial guess. Paths in a remote thread are never resolved on this
Mac (`TranscriptModel::remote`): no media lookup, no Command-click on files,
no task files, no fork; attachments are uploaded to the agent's machine
first, the only thing lapis writes there. Alternatives rejected: a parser
running remotely would duplicate the three readers in Python, drift from
them, and send rows rather than records, losing the kept-thread cache; a
mounted folder (sshfs or similar) needs software installed on the Mac and the
machine, blocks the GUI thread on network stalls through ordinary file reads,
and gives no change notification; a new port or daemon would leave something
running there. Measured on a LAN earlier: an append reaches an open channel in
2 to 3 ms (p50), an ssh connect takes about 0.3 s and 4 MiB copies in 0.07 s;
transcripts reach 444 MB, hence the tail first. Codex and Antigravity agents
over ssh still show their terminal.

### Agent links

A link in a thread that names an agent (`lapis://agent/<id or prefix>` or
`conversation://<id or prefix>`) is resolved by `Workspace::resolveAgentLink`
and selects that agent on the stage; keyboard ownership follows the existing
focus rules and the transcript model is not touched. The Factory view (an
orchestrator thread beside a judged pipeline board) was removed on
2026-11-15; a leftover `visual.factory` in lapis.json is ignored and kept as
written, and a leftover registry `homeAgent` is dropped on the next save.

### Storage, credentials, and diagnostics

Tracked `lapis.json` contains defaults only. Private workspace, window, and
support state stays under ignored runtime paths with bounded size, owner-only
permissions, atomic replacement, and explicit corruption behavior. Credentials
never enter Git, transcripts, logs, support exports, or architecture receipts.
Diagnostics are read-only until an explicit user action mutates state, and
redaction is tested against representative private paths and identifiers.

## History policy

On October 17, 2026, this document replaced a 5,987-line accumulated work log
with this executable plan. Removed dated narratives remain available from Git
history at `44cbcdd053066504fb95cf565f9062000cda7f83b`; their evidence receipts
remain unchanged under [evidence](../evidence/). Future dated entries are
allowed only when they record a decision or gate that cannot be expressed in
the sections above, and they should be folded into those sections once their
consequences are settled.

Superseded narratives and parked branches are indexed in
[evidence/archive-index.json](../evidence/archive-index.json), an append-only
ledger that maps each retired item to its Git revision, receipts, and the
section that supersedes it. It is the query path for history that is no longer
load-bearing; query it with `jq` or `rg`, then read the named revision. A branch
named there must exist on origin or be marked local-only. When a dated entry is
folded into a section above, append an index entry recording the original date
range and destination anchor so the audit trail stays append-only while the plan
body is edited.
