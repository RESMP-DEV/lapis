# Keys

These are the macOS defaults. On Linux the window's own keys use Control-Shift
in place of Command; the terminal's and the thread's keys keep Meta and list a
Control chord beside it, and closing or minimizing the window stays unbound
because there is no dock to bring a closed window back. Seven keys are the
Mac's alone, since their chords are the terminal's elsewhere: Command-Shift-V,
Command-Shift-A, Command-Shift-R, Command-Option-R, Command-Option-Shift-R,
Command-Option-D and Command-Option-T.
Every binding can be changed in [config](config.md), and Settings lists them
all under Keys. Terminal Control chords stay with the agent.

## Agents and categories

| Keys | Does |
| --- | --- |
| Command-T | New agent |
| Command-N | New category |
| Command-W | Close what is in front: the side terminal's panel, else the agent, else the window when the category is empty |
| Command-Shift-T | Reopen the last agent you closed, resuming its conversation |
| Command-O | Resume a past Claude Code or Codex conversation |
| Command-1 to 9 | Go to one of the first nine categories |
| Command-] / [, Command-Shift-J / K, Command-Shift-Up / Down, Command-Option-Left / Right | Next or previous category |
| Command-Shift-[ / ] | Previous or next agent in the sidebar's order, on into the neighbouring category (empty ones are passed over) and around |
| Command-Shift-P, then a few letters | Commands lists every agent: **Go to …** takes the stage to the one whose name or folder you typed |
| Command-Shift-V | Show the thread, or the terminal, for this agent |
| Command-Shift-A | Review this agent's requests |
| Command-Shift-R | Reload this agent: its CLI starts again and resumes its conversation |
| Command-Option-R | Reload every agent in this category, the same way |
| Command-Option-Shift-R | Reload every agent |

## Stage

| Keys | Does |
| --- | --- |
| Command-` or Control-` | Show or hide the side terminal |
| Command-~ | Pick the side terminal's machine |
| Command-B | Hide or show the sidebar of categories and their agents |

## Terminal

| Keys | Does |
| --- | --- |
| Command-C / Command-V | Copy the selection / paste; selecting text (a drag or a double-click) copies it too |
| Command-plus, minus, zero | Text size bigger, smaller, reset |
| Command-Left / Right | Start or end of the line |
| Command-Backspace / Command-Delete | Delete to the line's start / end |
| Command-hover, Command-click | Show, then open, a link, file or folder |
| Option-Tab | Fill the bar with the suggestion, when Tab flow is on and one is offered |

## Visual view

These are the thread's own keys and are not configurable. See
[the visual view](workspace.md#visual-view) for what each CLI does with them.

| Keys | Does |
| --- | --- |
| Return | Send; while the agent works, queue (Claude Code, agy) or steer (Codex) |
| Command-Return | While the agent works, send now: Claude Code reads it within the turn, agy at its next step, and Codex interrupts and sends it as a new turn; with nothing typed, the same for the prompts already waiting; when the agent is idle, send |
| Shift-Return | New line |
| Escape | With nothing typed while the agent works, stop the turn; otherwise show this agent's terminal (as turning off its **Thread** switch does; the switch in the terminal's corner, or **Show thread for this agent** in Commands, brings the thread back) |
| Tab | Take lapis's suggestion; again, with it unchanged, send it; on an empty bar, the next agent that needs you, its bar ready for Tab again. A held Tab repeats nothing |
| Command-Left / Right, Control-A / E | Move to the line's start / end |
| Command-Up / Down | Move to the text's start / end |
| Option-Left / Right | Move back / forward one word |
| Command-Backspace, Control-U | Delete back to the line's start |
| Command-Delete, Control-K | Delete forward to the line's end |
| Option-Backspace, Control-W | Delete back one word |
| Option-Delete | Delete forward one word |
| Command-C | Copy the selected text |

## Window

| Keys | Does |
| --- | --- |
| Command-Shift-P | Commands |
| Command-Option-D | Dark or light |
| Command-Option-T | Tools |
| Command-comma | Settings |
| Command-R | Reload `lapis.json` |
| No key by default | Show or hide the agent previews (`togglePreviews`; bind it in [config](config.md)) |
| Command-M | Minimize |
| Command-Shift-W | Close the window (lapis keeps running; `detachWindow` is an older name for the same action) |
| Command-Q | Quit, leaving agents running |
