# Agents

## Starting one

**New agent** (Command-T) asks three things in turn:

1. **The CLI.** Claude, Codex, Shell, OpenCode, Grok, OMP, Antigravity and Kimi
   appear in that order; one that is not installed is marked unavailable
   (Shell is your login shell, so it always is). Arrows and Return pick one;
   Escape goes back from the folder step.
2. **The folder.** The field starts at your home folder, or at
   `newAgent.folder` when you name one ([config](config.md)). As you type, the
   list offers the subfolders of the folder you have typed, then folders
   anywhere below the searched roots whose path has what you typed, each word
   after the one before: `arch lapis` finds `~/Archives/projects/lapis`
   without your opening each folder. In each group the folders with the most
   recent and frequent agent work come first (work in a folder below counts
   for it), then the rest by name, with `_folders` last. Arrows pick a row:
   Return starts the agent in it, and Tab completes it into the field so you
   can go on from there. The browse button opens the native picker.
3. **The model and approval mode**, as chips under the folder. Models are the
   CLI's own list for your account (its default first; Kimi, OpenCode and OMP
   from their config, recent models and roles), its first eight, or the
   configured replacement list in its written order with no implicit default.
   The lists are asked for again every ten minutes. The approval mode is **Accept
   edits**, **Auto** or **Full access**, each passed as that CLI's own flag: Full
   access the first time, or `newAgent.mode` from [config](config.md). A CLI
   without the chosen mode (OMP, OpenCode and Antigravity have no Auto, Kimi and
   OpenCode no Accept edits) uses the nearest supported mode with less access,
   or adds no mode flag when none exists.

An agent asked for without a mode (from the phone, from a terminal, or a
resumed conversation) uses `newAgent.mode`, or Full access when that setting
is absent. If the CLI
cannot offer a configured mode, lapis can choose a less-permissive mode but does
not automatically grant a higher one; unknown preferences add no mode flag.
Explicit request modes win. Claude Code 2.1.283–2.1.285 changed no-mode defaults
across providers and entry points, so lapis passes the selected supported mode,
unless your `harnessArguments` already choose a mode. For Codex this includes an
explicit `--sandbox`, so a configured `--sandbox read-only` is preserved when a
request omits its mode. Literal arguments after `--` do not choose launch modes
or replace the generated conversation-resume argument.

The next agent starts with the same CLI, mode and model. Everything else stays
in each CLI's own config, apart from documented launch defaults (Grok
`--fullscreen` and Codex's update prompt off) and the per-session Codex notify
override below. To add arguments to every new agent of a CLI, set
`harnessArguments` (see [config](config.md)). Shell aliases do not apply,
because lapis starts the executable directly; a [Shell](#shell) is the
exception, since it is your shell.

The form's **Machine** row offers this Mac and the hosts in your ssh config (left
and right arrows, while up and down choose the CLI). On another machine the agent
runs over ssh in that machine's `newAgent` folder, else its home, in its login
shell. When such a Claude Code agent's connection drops (the Mac changed
networks or slept), lapis reconnects it and it resumes its conversation: the
one its hooks last reported, so after a `/clear` or `/resume` there it is the
new one, not the one the agent started with (a restart or reload does the
same). Its thread shows in the visual view, copied from that machine
([agents on other machines](workspace.md#agents-on-other-machines)). It
keeps retrying while the machine is unreachable, retries at once when the Mac
joins a network, and an agent restored at login before the network is up
connects when it can. A window that loses its own attachment to a running
agent (as when every agent restores at once after login) attaches again.
The agent strip's **+** opens the same form, machines included. The sidebar's
**+** creates a category instead.

A new agent shows the CLI's mark and a home-relative folder such as `~/dev/lapis`;
agents in the same folder are numbered. An agent still named after its folder
takes its conversation's title: Claude Code's own title, Codex's thread name,
else the first message typed. A name you choose stays.

Every agent gets its own session service, identity and endpoint. Agents always
start as top-level sessions: if lapis itself was opened from inside another
agent's terminal, that agent's session markers (Claude Code's child-session and
transcript flags, and Grok, OpenCode, OMP and Codex sandbox markers) are removed
first. No approval settings or global hooks are changed; a Claude agent's hooks
are passed to that one process by its service. An agent on another machine
gets its hooks (Claude Code) or notify program (Codex) on its command line, and
reports its turns through its own terminal, so its finished turns ping and get
suggestions as a local agent's do; that needs `python3` there.

**From a terminal.** With lapis running, `lapis .` in a folder brings the
window forward on the agent already open there, or starts one as the form
does with nothing chosen: `newAgent.harness` when it is installed, else the
first CLI offered that is, the CLI's own model and `newAgent.mode`. `lapis`
alone brings the window forward. With no window open, the `lapis` you typed
opens one with that folder; when only the windowless host is running, it
takes the workspace over first. Only agents on this Mac are matched. A folder
that is not one ends the command with its reason. Options come before the
folder, and no folder is named together with `--socket`, `--cwd`, `--serve` or
the other options that change what lapis starts. The command is the app's own
executable; link it where your shell looks, once:

```sh
ln -s "/Applications/Lapis.app/Contents/MacOS/lapis" /usr/local/bin/lapis
```

In a checkout, `python3 scripts/lapis.py run .` does the same.

## Shell

**Shell** is an agent that is your login shell (`$SHELL`, a login shell in the
folder you chose) with lapis's aliases in front of it. Type `codex`, `claude`
or `omp` there and lapis's alias of that CLI runs: the program you have
installed, started as a new agent of that CLI is, so its turns and requests
reach lapis as a started agent's do. The agent's sidebar mark follows the CLI
in front, and returns to the Shell's when the CLI exits and the prompt comes
back. The Shell stays open; each CLI you start there takes its turn in front.

lapis's words go first: your `harnessArguments` for the CLI, then the approval
mode (`newAgent.mode`, or Full access), and then what you typed. No model, an
effort or a conversation is added. The mode goes only to the CLI's own screen:
a command typed with flags alone or with an opening prompt, `codex resume`,
`codex fork`. A subcommand (`codex exec`, `claude mcp`) or a run that answers
and exits (`claude -p`) keeps its own arguments, and a command that names a
mode of its own (`codex --yolo`, `claude --permission-mode plan`, a configured
`approval_policy`) keeps that one. Your flags pass through as typed, so
`claude --model opus` starts with that model.

The hooks are the ones a started agent gets, for that one process and by its
command line (see [What lapis knows about an agent](#what-lapis-knows-about-an-agent)):
Claude Code's by `--settings`, Codex's notify program, which runs your own
`notify` after it, and OMP's by lapis's overlay, beside your own. A command
that brings its own (`--settings`, `--bare` or `--safe-mode` for Claude Code, a
`notify` or `check_for_update_on_startup` setting for Codex) keeps it, and
lapis then sees none of that Claude Code run's turns. This needs `python3`, as
for a started agent.

Nothing else in the shell is lapis's. bash and zsh read your own startup files
(a login shell's, for bash) and keep your aliases and functions: an alias of
yours that runs the CLI under its own flags, as `command claude --model …`,
runs lapis's alias inside it, with your flags. The real CLI is looked up on
your `PATH` without the alias folder, and where lapis looks for a started
agent's when it is not there, so a CLI that calls its own name (a script it
runs, a shell it opens) starts the plain program, and those turns are not the
agent's. One lapis cannot find ends at once with exit status 127, as an
unknown command. A name with a slash, or one a CLI cannot have (`Codex`,
`codex.js`), is the shell's own to find: lapis looks nowhere for it.

bash and zsh put the alias folder back in front of `PATH` before every prompt,
so a tool that reorders `PATH` at each prompt (nvm, mise, direnv) does not hide
the aliases. Another shell gets them when it starts only. The aliases are
links to the agent's session service in a folder lapis keeps beside that
agent's endpoint, private to your account; lapis writes them when the Shell
starts and leaves them, as a link an earlier start made is reused, and removes
a link to a CLI it no longer aliases. The settings the aliases read, with the
nonces that let a CLI's hooks speak for it, are a file in that folder that
only your account can read; nothing you start in the Shell inherits them.

A Shell starts with the arguments you configured for `shell`
(`harnessArguments`), after the flags that make it a login shell. On another
machine (the form's **Machine** row) a Shell is that machine's login shell,
with those arguments and without lapis's aliases, as it has no session service
there. A Shell has
no model, approval mode or Thread view of its own, and nothing to update or to
resume.

## What lapis knows about an agent

Claude Code reports its turns through the session service's hook adapter,
which also reports permission prompts and questions. Codex reports finished
turns through its notify program: lapis starts Codex with `-c notify=[...]`
(unless your arguments set `notify`), and lapis's relay runs your own effective
`notify` from `config.toml` and the selected `<profile>.config.toml` after it,
so that keeps working; this needs `python3`.
Between finished turns a Codex agent's status is estimated from its output,
and its approval prompts are not reported. OMP on this Mac reports finished
turns through an extension lapis's OMP overlay loads; between turns its status
is estimated. That extension names the main conversation once it reports its
session id; before that, a printed checkpoint can still become the saved
resume identity. Other CLIs show an estimate from their output, **Output
active** or **Quiet**, rather than guessing at turns. **Turn finished** means a
turn ended, not that the task or the process did. Claude Code's idle reminder
after a turn is not a request.

A request (a permission prompt, a question) shows as **Needs your answer** with
a diamond mark until it is resolved. Tab can return to it until then, even after
you view and leave the agent, while the chime sounds only when it first arrives.
Answer it in the agent's terminal; lapis never changes a CLI's approval policy.
**Requests** (and **Review requests** in Commands) lists what the agent is
asking; opening or selecting one never approves it.

A Claude agent gets one lapis hook per event, and it only reports: it never
prints a decision or blocks a tool, so Claude Code's own permission rules and
dialogs decide every approval. The hooks keep Claude Code's default failure
behavior (not `onFailure: "block"`), so an agent keeps working while lapis's
service is down or restarting. Claude Code raises one permission prompt at a
time, so a batch of parallel tool calls shows as one request, then the next.
Idle compaction, mods, fork subagents and other Claude Code behaviors stay as
your Claude Code settings choose; lapis does not override them.

One hook is left out when your login shell sets
`CLAUDE_CODE_EVEN_MORE_DANGEROUSLY_SKIP_PERMISSIONS` (to `1`, `true`, `yes` or
`on`, trimmed and in any case), which lets dangerous `rm` commands run without
a prompt in Full access.
Claude Code ignores that variable while any PermissionRequest hook is
configured, so an agent on this Mac then gets no lapis PermissionRequest hook,
and Claude Code's permission notice still reports the prompt; lapis carries the
observed tool name from the preceding PreToolUse event. A PermissionRequest
hook configured outside lapis can still suppress the waiver. An agent on
another machine keeps the lapis hook, so the variable has no effect there.

## Full-screen CLIs

lapis runs Claude Code with its classic renderer (`CLAUDE_CODE_NO_FLICKER=0`,
also over ssh, which overrides Claude Code's own `"tui"` setting), so its
conversation is kept in lapis's history and the wheel scrolls it there. For a
locally launched Claude agent, when its width changes (the phone, the window) Claude Code draws the end of its conversation again at the new width
but never reprints older lines, so lapis holds the screen until that redraw is
done and keeps each part of the conversation once: older rows keep the width
they were drawn at, and a repeated passage is dropped. Remote SSH agents still
reflow and redraw as their terminal does; their initial launch size is
coordinated, but width-change deduplication is not yet applied to them. After
widening, the prompt can sit above some
blank rows until more output fills them. Agents restarted as lapis opens start
at the stage's width. A resumed conversation is printed in one burst; lapis
shows a CLI's first text only once its output has been quiet for 150 ms (at
most 2 seconds), so an agent opens at the end of its conversation rather than
showing it run past. Set `CLAUDE_CODE_NO_FLICKER=1` in your login shell for
Claude Code's full-screen renderer. Grok runs full screen with `--fullscreen`;
Codex and OpenCode are full screen already. Every CLI starts at the stage's
size.

A full-screen program repaints its whole screen for every scroll step and
streamed line. Claude Code's full-screen renderer brackets each repaint in a synchronized update (DEC
mode 2026); lapis shows only the finished frame, as iTerm2 and Ghostty do, so
scrolling never shows a screen half painted. An update that never ends is
shown after 250 ms.

OMP and Kimi keep their main transcript on the primary screen, so a resize
makes them rebuild their scrollback: the renderer erases every kept row
(`ESC [3J`) and replays the whole conversation, which reads as the transcript
scrolling past. OMP does this by default (`tui.resizeScrollback: rebuild`).
New OMP agents on this Mac get a lapis-owned overlay through `PI_CONFIG_FILES`
(`runtime/omp-lapis.yml`) that sets `tui.resizeScrollback: preserve`, so a
resize repaints only the viewport. A user's own `PI_CONFIG_FILES` is kept and
the lapis overlay is appended. OMP agents on another machine keep that
machine's own configuration; lapis does not copy its local overlay over ssh.
Kimi has no equivalent setting; its
experimental full-screen mode avoids the rebuild if you set
`KIMI_CODE_TUI_FULL_SCREEN=1` (or `tui_mode = "fullscreen"` in its config),
and its transcript then repaints like the other full-screen programs.

## Keeping CLIs current

A new agent's CLI updates itself first (`claude update`, `omp update`, `grok
update`, `kimi upgrade`, `opencode upgrade`, `agy update`), at most every 30
minutes per CLI. The card reads **Updating Claude…** until the agent starts on
the new version, and results go to `runtime/harness-updates.log`. Codex is the
exception: lapis starts Codex with its update prompt off
(`check_for_update_on_startup=false`). Starting a supported CLI explicitly
uses the same update queue; reconnecting and discovering agents do not. Pass
`--no-harness-updates` to keep every installation unchanged. Queued agents
wait until the updater and its installer have stopped, and restarting a queued
agent cannot skip that wait.

To keep one CLI on a version you chose, install that version and turn off its
updates in `lapis.json` ([config](config.md#cli-updates)). For OMP:

```sh
bun add -g @oh-my-pi/pi-coding-agent@<version>
```

```json
"harnessUpdates": {"omp": false}
```

New OMP agents then start on that version and other CLIs keep updating.

A running agent keeps the version it started with; reloading it after an
update starts it on the new one.

## Long jobs

Claude Code 2.1.285 introduced a 30-minute limit on shell commands Claude runs
in the background. Versions through 2.1.287 apply that limit in terminal
sessions; `BASH_MAX_TIMEOUT_MS` raises its ceiling and
`BASH_DEFAULT_TIMEOUT_MS` changes the foreground default. Upstream 2.1.288
scopes the background limit to unattended sessions (`-p`, the Agent SDK, CI and
cloud), so agents in lapis running 2.1.288 or newer have no background limit in
their terminal. A job that must outlive the agent still belongs detached
(`nohup`, `setsid` or `tmux`, writing to a log the agent reads), which also
outlives restarts and reloads.

## Restart, reload, reopen

An agent that has ended or cannot be reached keeps its last screen, with a bar
giving the reason and the key that closes it. **Restart agent** in Commands
starts it again in the same card, resuming its conversation.

**Reload agent**, **Reload category** and **Reload window** do the same for running
agents: each CLI ends and starts again in its card, resuming its conversation,
so it rereads settings such as Claude Code's permissions. An agent on another
machine that started before lapis knew its conversation is left running, since
reloading it would start a new one.

Command-Shift-T reopens the last agent you closed, resuming its conversation
where its CLI can. Command-O resumes any past Claude Code or Codex conversation
from this Mac as a new agent in its folder.

## After a reboot

If an agent's session service is gone when lapis opens (after a restart, a
crash or a power cut), lapis restarts it in its card, like a restored terminal
tab. Codex, Claude, Grok, OpenCode, OMP, Kimi and Antigravity resume their saved
conversation with their own resume option; other CLIs, or a conversation with no
saved transcript yet, start fresh in the same folder. Resume arguments you gave
explicitly win; lapis adds one only when none is present.

Each service records its conversation beside its endpoint (`<endpoint>.resume`),
from Codex's notify events (each finished turn names its thread, so `/new` and
`/resume` are followed from their first finished turn; subagent threads are
skipped), the Claude hook adapter, or the `agent_checkpoint` sequence that
iTerm2 restore hooks print. A Codex conversation is known once its first turn
finishes. Codex transcript lookup stays within the `sessions/YYYY/MM/DD`
layout and does not follow symlinks. The [visual view](workspace.md#visual-view)
reads the same conversation. Antigravity never names its conversation and
Codex does so only after the first turn, so for them lapis looks at the
agent's own process: agy holds its conversation's
`presence/<conversation>.lock` open (Codex its rollout), so the agent gets the
conversation its own process is writing, follows its `/clear`, and never gets
another agent's, even with several in one folder. lapis pins that choice in
the agent's record in `runtime/workspace.json` (`conversation`); it outlasts a
window restart, an outside `agy` run in the folder and the process ending, and
a restart after a reboot resumes it (`agy --conversation`). Before the process
holds one, lapis takes the earliest conversation started in the agent's folder
since its service started, only when no other running agent of that CLI in the
folder, still without one, could have started it.

To have agents come back at login without opening a window, install the login
helper once:

```sh
uv run --no-project python scripts/restore_at_login.py install
```

It runs `lapis_desktop --restore-agents --serve`, restarts the agents whose
services died with the Mac, then keeps the workspace without a window so the
phone can start agents; opening lapis takes the workspace over and the helper
exits. It leaves running agents alone and needs a logged-in user session. It
keeps custom `CODEX_HOME`, `CLAUDE_CONFIG_DIR` and `LAPIS_HISTORY_ROOT` values
from the shell that installed it; reinstall it after changing those.
