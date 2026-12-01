# Status

What lapis does today, what has been qualified, and what remains. The user pages
([agents](agents.md), [workspace](workspace.md) and the rest) describe behavior;
this page records how far each part has been exercised. Update the table as
components land, from code and tests, and keep receipts as dated observations.

## Rollout

The next delivery target is a dependable macOS Apple Silicon early-access
release. The [production delivery order](architecture.md#production-delivery-order)
prioritizes a consolidated candidate, independent process ownership and verified
upgrades, input integrity, then workload and support qualification before
more integrations. The first workload target is eight local sessions; it is not
yet a measured capacity claim. Controlled 32-session qualification precedes wider
workload claims and further feature expansion. Source checks, daily use and
the published app are distinct evidence: the latest v0.5.0 release targets
`0ec13cb`, not every fix now on main. Support claims follow the OS, CLI versions
and artifact actually exercised.

A 2026-11-15 signing-host audit confirms the distinction between publication
history and current release readiness: v0.5.0 is directly verified as Developer
ID signed and stapled/notarized, but this signing keychain currently has no
Developer ID Application identity or notarytool profile. Restoring those
credentials is a precondition to building the next R4 candidate; see the
[signing readiness receipt](../evidence/developer-id-release-readiness-20261115.json).

## Release reconciliation (2026-10-01)

At the documentation-reconciliation main
`18bf34166d7c10c2bbce577526be894eb7052336` and the later PR70 merge
`d7db964b76c77e056573d19761c9e528f9413010`, v0.5.0 remains the latest release
and still targets `0ec13cb46491a4f63faa372dba7b58959426c7d6`. The
following repairs are therefore not claims about that published package. This
documentation-only reconciliation did not rerun behavior suites.

Implemented means the code is present at the named source. Exercised means a
dated receipt names its source and result. No tracked daily-use or measurement
evidence covers these six batches. Unknown means no tracked receipt establishes
execution.

| PR | Merged source | Evidence and non-claims |
| --- | --- | --- |
| #63 | `90d6abf6c185aeb1e077b465ce64107055a9a122` | Desktop preview and service attention publication now use last-publication pacing. The [pacing receipt](../evidence/update-pacing-review.json) records focused normal, ASan and TSan cases at source `8debe7ae623c5e9750c822feaff18f3e11d75f95`; the later merge changed test fixtures and later main changed pacing-adjacent source, so execution at this reconciliation revision is unknown. It is not a latency, throughput, GPU or native-input measurement. |
| #64 | `6c255c8374704260b59c17b41abf03f5ecc6bfb8` | iOS newer-history catch-up is paced from its last attempt. The production change and its Foundation probe surface are implemented, but no tracked receipt records their execution; this is not an installed-iPhone qualification. |
| #65 | `00474ef3eee3240e6a5fd0308de555f695ce76c4` | The current packaging source captures source/tree/version and clean/dirty state plus exact dependency inputs, atomically rebinds mutable app/DMG bytes, revokes stale approval/verification state, and release preflight requires a clean matching source, artifacts, notarization, notarized-scope qualification and appcast bindings. See the [manifest reconciliation receipt](../evidence/release-manifest.json); the [R4 source audit](../evidence/r4-provenance-source-audit.json) records its focused Python checks passing at `efb17db`. This does not upgrade v0.5.0, produce an artifact, or qualify native install, Sparkle, GPU or reboot recovery. |
| #66 | `31b716b648d2f68f6c8b8390584c6debb835da11` | The remote gateway bounds connection admission, listing fan-out and deadlines, and bounded reads/scans. The bounds are implemented in source with test surfaces, but no tracked receipt records their execution. This is not a measured load or latency qualification. |
| #69 | `230cd2ee9bcebcfe2b3ee3a18d2204b0c5dff95c` | A finished turn that ends on what the user already saw stays quiet, and chime decisions—quiet reasons included—are written to the owner-only `runtime/attention.jsonl`. [Config](config.md) records the private-title and rotation contract. Production and workspace-test code are present, but no tracked receipt records their execution; this is not native Mac or daily-use qualification. |
| #70 | `d7db964b76c77e056573d19761c9e528f9413010` | Remote account preflight, Claude 2.1.286 fixture preparation, focused quality tooling, the opt-in supervisor state primitive and PTY output retention are implemented. The [release reconciliation receipt](../evidence/release-manifest.json) tracks PR65's implementation reconciliation and says that no behavior suite was rerun; it is not execution evidence for PR70. No tracked receipt establishes PR70 test execution. This is not a package, sustained-output, memory, provider-account or native qualification. |

PR65 supersedes the source-provenance portion of the September 30 release
audit: manifest enforcement is implemented on main. Its package, install,
update-transition and reboot gates remain open. PR63, PR64 and PR66 likewise
repair tracked source risks but do not close the broader responsiveness,
remote-host or packaged-workload gates.

The merged R4 candidate-gate source further blocks `package_macos.py release`
until a versioned manifest binds six sanitized, digest-bound receipts for
independent downloaded assets, notarized staged verification, fresh-user Finder
launch, installed Sparkle update with live sessions, update-failure recovery,
and registry/history migration rollback. No such receipts exist, so this is
release enforcement only; it neither produces a candidate nor qualifies any of
those behaviors. The
[source receipt](../evidence/r4-candidate-gate-map.json) and its
[binding receipt](../evidence/r4-candidate-gate-map-binding.json) record the
validated review-repair working tree, the focused checks, and explicit
non-claims. Neither is a gate-map instance, neither embeds a self-hash, and
neither grants candidate approval.

## Components

The underlying terminal and managed-attention milestones retain their earlier
qualification receipts. The two-session Milestone 3 workspace (flat manifest,
shared attention queue and guarded carousel) was
[qualified on macOS](../evidence/milestone-three-workspace.json) and then replaced
by this category workspace; its service, Codex and Claude Code work carries over. The category workspace's current checks and remaining
acceptance are recorded in [the evidence](../evidence/agent-workspace.json);
[architecture](architecture.md#architecture-decisions) owns the active boundaries.
The six visual view rows name the tests that cover each part. Their screen
checks are offscreen Qt on this Mac with no native window qualification, and no
tracked daily-use receipt records those runs; the 2026-11-14
[thread-loading integration receipt](../evidence/thread-loading-integration-20261114.json)
covers the same non-documentation source tree as PR-base main
`4ff9c96331f2c8c04564874201907af71218753f`: desktop-enabled
ASan/UBSan passed all 49 enabled tests, while threaded TSan passed 47 of 49
with `next-prompt` and `terminal-input` timeouts that reproduced identically on
the prior main; no sanitizer report was produced. Vendor Qt is uninstrumented,
and the sanitizers inspect only the paths these tests take.

| Component | Exercised | Remaining |
| --- | --- | --- |
| POSIX resources and terminal adapter | Descriptor ownership and 14 Ghostty adapter cases on macOS and Linux ARM64 | Broader terminal compatibility |
| PTY and separate session service | Explicit executable/argv/cwd, shell default, resize/paste/exit, failed launch, detached output and same-child reattachment on macOS; after two simulated power losses, the login helper resumes real Codex/Claude conversations and terminal-checkpoint stand-ins for four other CLIs with durable managed resume arguments ([check](../scripts/check_restore.py)) | PR70's output-pressure admission is implemented to pause reads at 64 KiB, retain bounded FIFO output, recover on the same child and separate bounded final teardown. A whole-message PTY queue refusal now answers with an `overloaded` status that keeps the attachment alive on both the service and the desktop, a resize after the PTY master closed is a no-op instead of a protocol rejection, and retired sockets evict oldest-first. The focused PTY, service-transport and desktop-transport cases pass, but the 2026-11-14 integration receipt's ASan CLI run passed 15/17 cases while real-service `backpressure` and `snapshot-limit` timed out identically on prior main; those two are open baseline failures, not passes. Sustained-output soak and measured memory/headroom, an actual reboot through the login helper, native resume qualification for the four stand-in CLIs, and later Linux qualification also remain; on macOS 27 services share the window's coalition, so surviving a window quit depends on macOS allowing lapis in the background |
| Local transport | Version 6 identity/epoch/generation attachment, correlated history paging and service attention messages, restored-screen input gating, bounded queues and explicit reconnect; stale sockets left by a simulated power loss are replaced | Qualification across an actual reboot |
| Desktop and Vulkan surface | Qt key input through the live PTY, restored state, default/compact captures and cell-grid/font/decoration regression on M4 Max via MoltenVK; mouse selection, copy, wheel history paging, Command-hover destinations and Command-click opening of visible/OSC 8 links and local files; 14-pixel default and direct size controls (macOS background Qt tests, with URL dispatch intercepted) | Cross-cell contextual shaping, rectangular/multi-click selection and accessibility; opening a file at its line in an editor; native Mac selection not yet exercised; Linux GUI port is deferred |
| Responsiveness | Shared publish-to-publish pacing for service snapshots and attention updates, whole-screen local socket buffers with a socket-pair regression, and native input-to-frame p50 13.2 ms / p95 19.9 ms on the M4 Max reference display, gated by `just latency-budget` against the reviewed 20/30/35 ms budget | Frame submission (about 8.5 ms p50) is the next measured target; switch latency and sustained output remain separate unbudgeted workloads |
| History and input lifecycle | Disk quotas, history scrolled by rows as one strip, live-screen retention, same-PID reattach, real disk-full/corruption recovery; Qt and native macOS composition/paste/focus ownership tests | Archived rows keep their original width (cut or padded, not reflowed) |
| UI iteration and attention | Isolated source-QML reload, captures, configurable navigation and appearance; one agent on the stage with a sidebar of colour-coded categories listing their agents, a next/previous agent walk across categories, the opt-in preview strip, and sidebar rows that select, open the agent menu and drag onto categories (offscreen Qt tests on macOS), dragging cards to reorder and between categories with multi-select and text size (Qt tests on the Linux test host); status marks that show what each agent does and never whether it was looked at, a working or done sidebar row showing its title alone with only the rare marks after it (offscreen `ui-preview`), one looking rule (stage agent, window active, input within two minutes) that marks a turn or request unseen once and clears it by any path, with the unseen bookkeeping behind Tab and the chime covered by offscreen state-machine, restart and replay tests (`lapis_workspace_tests --case attention`), a read-only requests dialog (answers go to the agent's terminal) and stale-state gating; live config reload, alert chimes and their quiet rules, the keyboard home list, Command-O resume and the side terminal with its machine picker (Qt tests on the Linux test host); the attention journal's encoder, bounded replay, recovery, rotation and service-side audit-gate policy have focused C++ execution evidence | Automatic carousel and larger session-count qualification; the chimes have not been heard on a Mac by a test; PR69's seen-screen quiet rule has no tracked execution receipt, and the journal still needs native live-agent restart qualification |
| Runtime tool status | Read-only Tools pane over canonical `harness_catalog`; focused catalog/probe, expiry, rerun and production-QML checks use fixture executables, and background shortcut UI passes | Not a real CLI version/auth/attention qualification; native GPU and macOS input evidence and the broader desktop GUI gate remain unexercised |
| Native browser W0 probe | The explicit opt-in CEF 156.0.30 / Chromium 156.0.8078.96 runner pinned and verified the macOS arm64 stable archive, built a hidden Alloy windowless lapis host, and passed twenty consecutive lifecycle-gated local-fixture runs with BGRA paint, trusted mouse/key input, Accessibility/DOM/Runtime inspection, zero scoped TCP listeners, six-process RSS sampling, post-`CefShutdown` completion, and sampled-descendant cleanup ([receipt](../evidence/web-engine-probe.json)) | No product web service, `lapis web` CLI, GUI surface, real-site navigation, credential path, classifier runtime, SDK/redistribution inventory, or multi-view workload; W1 waits for R1/R4 |
| Extension system | Proposed architecture only: `lapis.extension/1`, explicit package consent, literal-argv descriptors, an out-of-process Studio sidecar, negotiated read-only capabilities, and declarative host-rendered slots are recorded in [extensions](extensions.md) and the [research receipt](../evidence/extension-system-research-20261118.json) | No manifest loader, protocol implementation, sidecar process, UI slot, test kit, performance measurement, or package installation path is implemented or exercised |
 | Optional next-prompt suggestions | Plan-backed CLI stand-ins, transcript identity and parsing, bounded helper/log failures, fair Tab navigation, service paste admission and presented-frame submission checks; normal, ASan/UBSan and TSan background Qt input checks; remote agents' turns relayed through their terminal (stand-in ssh, Claude Code and Codex cases), and one live Claude Code 2.1.290 turn on the Linux test host reaching a guess; 2026-10-23 receipts record the ordered private-endpoint/OpenRouter provider chain over 30 paired prompts and a 41-prompt blind system-prompt comparison ([chain](../evidence/deepseek-provider-chain.json), [prompt](../evidence/deepseek-tab-prompt.json)); a 2026-10-26 receipt records the `checks` prompt arm's 60-prompt replay against the current prompt and the live redo baseline, with the live split that decides it ([checks](../evidence/tab-prompt-checks.json)); local OMP turns through lapis's OMP extension (service case with an `omp` stand-in, and the installed OMP 18.12.6 printing the bind, session-start and agent_end sequences in a headless run on 2026-10-25) | Native macOS GPU presentation and ongoing acceptance measurements with real predictions; a live remote Codex TUI turn through lapis; an OMP tab in the desktop reaching a guess, and OMP on another machine; disabled by default; the two 2026-10-23 receipts do not bind a source revision or claim GUI, attention-protocol, long-run or 32-session qualification |
 | Agent state for local tools | The window's owner-only `agent_state.json` and the gateway's `GET /api/deck` (with `?after=` long-poll) and submit routes, which lapis-peers uses, covered by the agent-state test and the gateway suite. Ultra Tab is retired; its show-agent request file and skip route are gone | lapis-peers is qualified in its own repository, not here |
| Runtime diagnostics and support export | Read-only package/runtime shape, version metadata, registry shape/count, explicit 1–8 monotonic connect-only sampling with aggregate/per-classification timings and counters, and aggregate-only redacted-export fixtures; dispatcher help/error wiring and focused quality at dirty baseline `3276b5e` | Installed package/runtime diagnosis, live Unix-socket protocol or health evidence, workload/resource measurement, package release qualification, and packaged support-flow acceptance |
| Custom chime files | Background file loading, descriptor-based cache invalidation, permission recovery, runtime diagnostics, single-cue policy and fallback gain through a recording playback stand-in; both generated WAV cues decoded by native NSSound without playback on macOS | Audible playback, other audio formats and decoded-memory profiling; no claim that every macOS audio format is supported |
| Tab's next waiting agent | Eligibility (requests and observed finished turns only; agents at work or paused on background work never), parking, the plain order with overdue agents first, the owner-only move log and Tab moves in focused ranker and preview-workspace tests; the learned and fixed orders are retired | A measured period of live use with the plain order (a learned order, the default until October 11, was retired after it mostly learned the Command-number walk) |
| Attention core | C++20 single-source reducer; typed IDs, exact retirement, bounded state, explicit decisions, recovery guards and deterministic ordering | Larger-workload profiling |
| Claude Code hooks | Claude Code 2.1.303 fixture pin: the failure-hook probe and the permission and question hooks against the scripted model pass on 2.1.303 ([receipt](../evidence/claude-code-2.1.303-review.json)); the power-loss restore check, with a pending parallel Bash batch, passes on 2.1.302 ([receipt](../evidence/claude-code-2.1.302-review.json)); 2.1.280 permission and structured-input hooks, terminal-only notices, same-child reconnect, `/clear` continuation and actual GUI capture | The permission-hook check has not run on 2.1.303 against a real model provider; no GUI responses or authoritative hook-history reconciliation |
| Visual view readers | One reader per CLI behind `TranscriptModel`: Claude Code (`transcript`, `transcript-keys`), Codex 0.157 rollouts and Antigravity 1.5.5 `transcript_full.jsonl` (`transcript-clis` over synthetic fixtures in `apps/desktop/tests/visual`, covering every record type read, folding, durations, status, bad lines and a half-written last line); steering prompts, subagents and background tasks with their checks and endings, and cleaned, timed thoughts for each CLI (`transcript`, `transcript-clis`); file resolution per CLI with a temporary home, including two agy and two Codex agents in one folder resolved from stand-in processes holding their files, an agy agent following its own new conversation after a stand-in `/clear`, pins through window restart and restore (`lapis_workspace_tests --case visual-files`); the agy process mapping read this Mac's two live agy agents correctly (macOS libproc; Linux `/proc` path unexercised); Codex 0.157.1's and agy 1.5.6's slash commands, agy skills among them, offered in each agent's own bar with panel commands marked for the terminal (`transcript`, `transcript-keys`); `--census` runs over this Mac's own Codex and agy files matched every item to a known step (counts only); `transcript`, `transcript-clis`, `transcript-keys` and `workspace-visual-files` pass under ASan/UBSan and TSan with no report | Codex subagents are read from Codex's source and a synthetic rollout only, never a recorded Codex subagent; `/clear` following against a real agy; Codex's model picker; agents on other machines; rewind branches in Claude Code are not implemented |
| Visual view rendering | Inline code as a faint tint with dimmer text, plain, log, unlabelled and unknown fences left uncoloured beside highlighted languages, inline and display LaTeX math set as text with unsettable math shown as its source, a reply's styled text laid out once and matching a fresh document, and a picture, player or card shown where a reply names its file alone on a line (`transcript`); offscreen captures with `lapis_transcript_capture --format/--work` | Native window checks of the Codex and Antigravity threads; the dialog peek for those CLIs (no captured screens yet); HTML reports inline and decoding images embedded in a transcript are not implemented (an embedded image shows as a placeholder) |
| Factory view | `factory_state.json` parsing and live reload through the folder watch, the stage rules (pending request, work started or finished after a verdict, unjudged fallback, safe to close only when explicit), the agy orchestrator default, a registry pin across restart, `lapis://agent/` and `conversation://` links, `visual.factory` in lapis.json and the `factory`/`setHomeAgent` workspace requests (`factory`); the production window offscreen with eight sample workers in four stages, the Factory button, Command-Shift-F and the Commands entry, the gate strip, a thread link and a card's Inspect showing a worker with Back to Factory, Safe-to-close one-click close versus confirmed close on Keep-parked cards, the board's collapse and Classic view (`factory-ui`, software rendering) | The judge program lives outside this repository (only its `factory_state.json` file is read here); native window, GPU and real input checks; real agy, Codex or Claude Code agents on the board; agents on other machines in the board are exercised only as fields; the phone does not show the board |
| Running turn | The live work box and steering prompts (`transcript`, `transcript-clis` growing each CLI's file line by line, and `transcript-live` offscreen: fixed box height, wheel, step click, diffs only when opened); the running strip of subagents and background tasks over a made-up Claude Code turn; a sent prompt's bubble in the first frame for each CLI idle and working, its record replacing it within a pixel, two kept in order, and the send check against a stand-in input box (one extra Return at most, then the not-sent note); no running turn after the file ends it, at 14 and 21 px for each CLI, with no row overlapping the next and no released row drawing; all of it again in a thread just swapped from its end to the whole and in a kept one (`transcript-live`, also passing under ASan/UBSan and TSan with no report) | Native window checks; the live box, strip and steering against a running Codex or agy turn (only saved files and synthetic fixtures exercised); the strip over a Codex or agy turn; the dimmed thinking's look has no check of its own; hiding rows the list let go of (index -1) passes the checks but is unproven against the overlap first reported; the one retry was added without reproducing a lost Return |
| Media, light mode and Settings | Pictures and file cards that open on a click, drag out as their file (pictures with their pixels) and open a right-click or Control-click menu whose Copy Image, Show in Finder and Copy Path reach injected clipboard and Finder sinks (`transcript-media`, `media-actions`); `visual.appearance` dark, light and system with each kind's own themes and terminal colours unchanged (`config`, offscreen `ui-preview`); the Settings window's sections, search, per-row and section Reset and appearance preview (offscreen `ui-preview`) with each setting it writes checked against a golden file (`config`) | Native window checks; a drag into another app, a pasted Copy Image and Show in Finder are unexercised by hand; Match macOS following a live system change on a Mac |
| Thread loading | Conversations kept within the budget, least recently shown going first, kept ones following their files, read-ahead stopping at the budget, a cold one's end shown first with tails cut at every byte of a Claude Code, Codex and agy file matching the whole, the view's place kept and an offscreen switch check (`transcript-switch`); a prompt sent over a thread's end kept when the whole arrives (`transcript-live`); a model destroyed 36 times while its history load, a read-ahead, a kept thread's catch-up or an untaken queued reading is in flight, the reading threads holding only a mutex-guarded mailbox, never the model (`transcript-switch`); `visual.keepMB` and `visual.keepThreads` parsing with their defaults, limits and bad values (`config`); the workspace's read-ahead of this Mac's known threads, newest first within the budget and never placing an unknown Codex thread, and the Claude Code transcript lookup (named folder first, kept path, 30-second search throttle) (`workspace-visual-files`); `transcript-switch` and `transcript-live` pass under ASan/UBSan and TSan with no report, as `harness-models` and `ui-preview --background` now do under TSan; `lapis_transcript_capture --switch` timing switches offscreen | Switch latency on a native window; `QSG_RENDER_LOOP=threaded` sanitizer runs are not confirmed to use a threaded loop (offscreen software logs no loop choice); a remote agent is not in the read-ahead test; destroying a model still waits for a running read-ahead on its own pool |
| iPhone app (prototype) | Gateway on the Mac over Tailscale or ZeroTier, admitting the owner's iOS devices or members of its private ZeroTier networks; SwiftUI app listing categories and agents, drawing the Mac's cell grid and sending text, paste and keys; the phone joins beside the desktop so both stay in sync (services started by this build); starting an agent in a category from the phone through the Mac's lapis; a terminal on the Mac from the phone, and the resume list; renaming, ordering and removing categories, moving and restarting agents, and the Mac's awake and alert settings from the phone; UI tests in the iOS 26.5 Simulator against real services and the real windowless lapis host with a Mac-side client attached, fake agents, and real Codex and Claude Code on a fake model; installed and used on an iPhone 17 Pro | Agents started before sync are taken over instead; no structured requests or push notifications; starting agents needs a lapis window or the login helper running; PR64's paced newer-history catch-up and PR66's bounded gateway/listing work have no tracked execution receipts and do not extend this older qualification |
| Mac app package | Qt 6.11.2 built with Vulkan (arm64, macOS 14 or later) with MoltenVK loaded directly; v0.5.0 is directly verified as Developer ID signed and stapled/notarized; Sparkle 2.10.0 updates signed with an EdDSA key and fed from the latest release; a restore/start-at-login helper, not an independently supervised process owner; PR65 package-manifest enforcement is implemented on main; earlier release checks cover architecture, minimum macOS, links outside the bundle, identifying strings, the update key, the bundled MoltenVK on an M4 Max, the windowless host and a launchd start taking the login shell's PATH; 0.1.0 opened and used with a live agent by a person | The current signing keychain lacks the Developer ID Application identity and notarytool profile needed for a new signed candidate; a package built through the manifest path, an installed Sparkle update, independent service birth and actual login/reboot qualification; the login helper not yet exercised by a check on a Mac; macOS 14 and 15 untested |
| Codex integration | Ordinary Codex TUI under the service PTY with lapis's notify program (the [Codex route](architecture.md#codex-route)): finished turns, a hook-free screen, the conversation to resume (subagent threads skipped) and the person's effective base/profile notify program, exercised with stand-in `codex` fixtures (`workspace-local-codex`, remote hooks, `attention-service`, and `check_cli_launch.py` notify cases) plus the relay's chain under python3 3.9. The earlier app-server route, its desktop approval responses and `adapters/codex` were removed; their receipts remain under `evidence/` as history | A receipt from an installed Codex build on this route; turn starts, approval requests and interrupted turns (a per-session hook relayed through the terminal); remote Codex resume |

## Evidence

### Current integration receipts

These dated receipts remain exact-head observations at their named sources;
they are not automatically current-main acceptance and do not supersede the
remaining columns above.

- [Supervisor removal](../evidence/supervisor-removal-20261109.json): retired the experimental supervisor path after quality, dev checks and 46 enabled desktop tests.
- [Codex notify profiles](../evidence/codex-notify-profile-20261110.json): qualified base/profile notify chaining with fixture CLIs at its pinned heads; it does not record an installed Codex model-provider turn.
- [Configured model list](../evidence/configured-model-list-20261111.json): qualified configured local and ssh model-name launchability.
- [Agent rename](../evidence/agent-rename-rebase-20261111.json), [wire pin](../evidence/lapis-wire-pin-20261111.json), [AppWindow rename](../evidence/app-window-rename-20261111.json), [Config rename](../evidence/config-rename-rebase-20261112.json) and [agent API rename](../evidence/agent-api-rename-rebase-20261112.json): record the November rename/rebase integration gates and their exact heads.
- [Private-file writer](../evidence/private-file-repair-20261112.json) and [QML null publication](../evidence/qml-null-context-20261112.json): qualify the owner-only atomic writer and explicit QML null service values.
- [Preview delegate reuse](../evidence/preview-delegate-reuse-20261112.json) and [pooled preview pulse](../evidence/preview-pulse-pool-20261113.json): qualify bounded preview reuse and pausing/resuming an unseen pulse around ListView pooling.
- [Factory review repair](../evidence/factory-review-repair-20261113.json) and [Factory restart order](../evidence/factory-restart-order-20261113.json): qualify the repaired Factory state contract and restart ordering.
- [Wide cleanup](../evidence/wide-cleanup-20261113.json): records the applied stale-surface removal and focused checks.
- [Thread-loading integration](../evidence/thread-loading-integration-20261114.json): binds the large visual/UI integration, including its exact non-claims and two baseline CLI timeouts.
- [Native browser W0](../evidence/web-engine-probe.json): pins CEF 156.0.30 / Chromium 156.0.8078.96 and records twenty consecutive hidden local-fixture engine-probe passes with explicit product, model, workload, and redistribution non-claims.
- [Extension-system architecture](../evidence/extension-system-research-20261118.json): records the three read-only worker audits, exact-main source reconciliation, and the selected out-of-process declarative-UI design; it is not an implementation or runtime qualification.

The [first quality repair batch](../evidence/quality-repairs.json) exercises iPhone
history retirement across reconnects, atomic managed-session reopening, and the
expanded verification gates. Remaining repairs use the bounded acceptance in
[architecture](architecture.md#release-gates).
The [follow-up audit and repairs](../evidence/quality-followup.json) cover paste and
gateway ownership, bounded remote discovery, explicit build dependencies, and
focused CLI checks. The receipt distinguishes exercised behavior from remaining
native-input, deferred-history and TSan qualification gaps.
The [adapter-boundary follow-up](../evidence/adapter-boundaries.json) carries typed
observation phases over negotiated v6 IPC, centralizes CLI launch/resume
configuration, persists restart plans before creating connections and cancels
superseded descriptor writers. Legacy peers retain their existing protocol;
the receipt records background UI, compatibility and scoped sanitizer evidence.
The [local consolidation receipt](../evidence/local-consolidation.json) records the
rebased repairs, fresh checks and source hashes after integration with PRs 18–19.

[Desktop evidence](../evidence/desktop-preview.json),
[UI refinement evidence](../evidence/ui-preview.json),
[reconciled UI and test evidence](../evidence/reconciliation.json) and
[adapter evidence](../evidence/terminal-adapter.json) delimit these observations.
The [downloadable Mac app](install.md) carries its own Qt, MoltenVK
and dependency notices; a build from the repository is a developer build.
The old multi-layout preview is no longer the product surface. The explicit
`--ui-preview` developer fixture exercises the same category UI with synthetic
data; it is never added to a normal workspace. See the
[adapter contracts](architecture.md#verified-adapter-contracts)
for the underlying attention route and its acceptance boundary.
The first checkpoint implemented the standalone attention core and exercised real
Codex request round trips. [Milestone 2 evidence](../evidence/milestone-two.json) now
records assembled service/desktop acceptance on macOS. The
[PR #7 review receipt](../evidence/pr7-review.json) covers subsequent lifecycle,
startup, queue-boundary and multi-question fixes. Its
[follow-up receipt](../evidence/pr7-review-followup.json) records request-ID and
reconciliation fixes, order-independent question checks and refreshed validation.
The [thread-repair receipt](../evidence/pr7-thread-repairs.json) records initial-thread
classification, config separator validation, preserved cleanup diagnostics and
the disposition of the remaining review threads.
The [latest PR #7 receipt](../evidence/pr7-classification-repairs.json) records
post-binding thread isolation, transport and fixture cleanup, backend exit
diagnostics, and the evidence-based disposition of the new review batch.
Those receipts qualified the app-server Codex route that lapis has since
replaced with Codex's notify program; every agent now takes its answers in its
own terminal. Request arrival never moves keyboard focus.
Latency and warm-switch targets remain provisional.

Qualification history remains in [Milestone 1](../evidence/milestone-one.json),
[Milestone 2](../evidence/milestone-two.json), the
[PR #7 repairs](../evidence/pr7-classification-repairs.json), and the dated receipts
under [evidence/](../evidence/). These distinguish terminal behavior, native input,
GPU pixel checks, real adapter traffic, and timing measurements.

## Claude Code

Claude Code's permission and input notices appear under **Requests**; answer
them in Claude's terminal. lapis does not change Claude's approval policy or
install global hooks. The [Claude hook receipt](../evidence/claude-code-hooks.json)
records runtime qualification. See the
[adapter contracts](architecture.md#verified-adapter-contracts).
