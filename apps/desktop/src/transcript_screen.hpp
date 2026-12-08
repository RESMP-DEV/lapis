#ifndef LAPIS_DESKTOP_TRANSCRIPT_SCREEN_HPP
#define LAPIS_DESKTOP_TRANSCRIPT_SCREEN_HPP

// What a CLI's terminal screen says: its live tail, input box, queues and
// model or effort choices. Read from screen rows, independent of the saved
// conversation readers (transcript.cpp).
#include <QString>
#include <QStringList>
#include <cstdint>
#include <vector>

namespace lapis::desktop::transcript {
enum class Format : std::uint8_t;

// The live tail: what a running turn shows on Claude Code's screen that the
// thread does not show yet. The thread never draws it (the running turn's
// steps come from the transcript); the view watches it change to tell when a slash
// command with no turn has gone quiet. Claude Code draws, above its input box (the last
// box-rule pair from the bottom), the conversation so far: echoed prompts
// ("❯ text" at column 0), each message or step as a block led by "●" (or
// "⏺") at column 0 with its output under it, and status rows led by a
// spinner glyph ("✻ Thinking…"). The tail is only the part in progress: the
// rows after the last echoed prompt, from the last block on, so earlier
// replies, tables and steps the thread already renders never repeat in it.
// A last block that is a reply the thread already shows (its first row
// starts like one of `shown`, compared by letters and digits) is dropped,
// keeping only the status rows after it. While Claude Code compacts the
// conversation (see compacting_shown) the tail is empty. Blank rows at
// either end are dropped.
[[nodiscard]] QStringList live_lines(const QStringList& screen, const QStringList& shown = {});
// Whether the lowest status row above Claude Code's input box says it is
// compacting the conversation ("✻ Compacting conversation… (1m 3s)"), as a
// /compact or an automatic compaction does.
[[nodiscard]] bool compacting_shown(const QStringList& screen);

// Whether Claude Code's screen shows a dialog (a picker, settings, a search)
// in place of its input box: a full-width rule (a row of at least 20 U+2500
// from column 0) with no input box, which is the lowest two such rules 1 to
// 12 rows apart, the first row between them empty or led by ❯, >, ! or #.
// A screen with no full rule (startup, a shell) shows none.
[[nodiscard]] bool dialog_showing(const QStringList& screen);

// Whether the CLI's input box still holds `text` after it was sent: the
// lowest row led by the input box's mark (Claude Code ❯, Codex ›, agy >)
// in the 16 rows up from the screen's lowest row with text (agy's box sits
// high on a short conversation) starts with the text's first line (at most
// its first 40 characters, spaces collapsed). For agy the row counts only
// when a rule closes the box under it; its echoed prompts have none. A sent
// prompt the CLI took leaves an empty box (or its placeholder) there;
// earlier copies of the text above it, as the CLI shows what was sent, do
// not count.
enum class Format : std::uint8_t;
[[nodiscard]] bool composer_holds(const QStringList& screen, const QString& text, Format format);
// What the CLI's input box holds, or empty: the same marked row, then the
// rows under it that continue it (indented, up to a rule, Codex's hint row,
// or after a blank row Codex's status line or the screen's last two rows),
// lines kept: a blank line in a Codex or agy draft is a blank row. A
// placeholder (Codex's "Ask Codex to do anything", "Ask a follow-up
// question"; agy's "<Mode> mode: ... (shift+tab to cycle)", drawn in a
// colour rather than faint) counts as empty. A long line the CLI wraps reads
// as several. Heuristic, observed against the CLIs' real screens under tmux
// (see transcript.cpp); a layout they change can be misread.
[[nodiscard]] QString composer_text(const QStringList& screen, Format format);
// Whether the CLI's input box shows at all (the marked row composer_text
// reads): false while the CLI is still starting or a screen of its own
// (a trust, login or update prompt) stands in its place. Same heuristic,
// except a marked row that is a numbered choice ("› 1. Yes", the CLIs'
// menus mark their chosen line with the input box's glyph) is a menu.
[[nodiscard]] bool input_box_showing(const QStringList& screen, Format format);
// Whether Codex shows a steering message waiting ("Messages to be submitted
// after next tool call"), which Escape then sends at once as a new turn.
[[nodiscard]] bool steer_waiting(const QStringList& screen);

// Whether `record` (a prompt as the CLI saved it, or text it gave back)
// holds `sent`: the sent text's non-empty lines, spaces collapsed and @path
// mentions left out, appear in the record's lines as one run in order.
[[nodiscard]] bool holds_prompt(const QString& record, const QString& sent);

// How a CLI takes a message sent while it works (TranscriptModel::queueMode):
// Claude Code queues it and reads it at its next step ("queue"); Codex steers
// the turn with it once the running step ends ("steer"); agy holds it until
// the turn ends ("turn-end", its default) or reads it at its next step
// ("immediate") as its settings' `queuedMessages` says.
[[nodiscard]] QString queue_mode(Format format, bool agy_immediate);
// Whether agy's settings file (settings.json in its home) sets
// `queuedMessages` to "send-immediately"; absent, unreadable or any other
// value is agy's default, Queue.
[[nodiscard]] bool antigravity_sends_immediately(const QString& settings_path);
// FALLBACK effort levels for a CLI by its id, used only when the CLI's own
// model listing gives none (Claude Code's initialize lists
// supportedEffortLevels, Codex's model/list supportedReasoningEfforts, agy's
// `agy models` one id per model and level); empty for one whose effort the
// bar does not change.
[[nodiscard]] QStringList efforts(const QString& harness);

// "Gemini 4 Argon (Medium)" as the model and its effort, the way agy names a
// model with its level: {"Gemini 4 Argon", "medium"}; "Extra High" and
// "XHigh" are "xhigh". A name with no level in brackets is the model alone.
struct Choice {
    QString model;
    QString effort;
};
[[nodiscard]] Choice split_level(const QString& shown);

// What a CLI's screen says after a /model or /effort the bar typed, each
// line that says one thing, top to bottom:
//   Claude Code  "Set model to Opus 5.5", "Set effort level to high"
//   agy 1.5      "Model set to X", "Model already set to X", "Effort set to
//                high"; refused: "X has no "xhigh" effort (available: ...)",
//                "Invalid model "x"", "Unknown model ID: x", "unknown model"
//   Codex 0.157  "Model changed to gpt-6-sol high" (after its own picker)
// Taken from the CLIs' own message strings (agy 1.5.7 and Codex 0.157.1
// binaries, Claude Code's recorded command output); a decoration before the
// text (⎿, •, ✓) is skipped. A layout or wording they change is not read.
struct ScreenChoice {
    enum class Kind : std::uint8_t { model, effort, refused };
    Kind kind{};
    QString model;  // as the CLI names it (Claude Code: its API id)
    QString effort; // a level, when the line gives one
    QString text;   // the line, trimmed
};
[[nodiscard]] std::vector<ScreenChoice> screen_choices(const QStringList& screen, Format format);
// The model agy saves as its default (settings.json `model`, "Gemini 4
// Argon (Medium)"), which its /model <name> also writes, or empty.
[[nodiscard]] QString antigravity_model_setting(const QString& settings_path);
// The model (and effort) a CLI's start screen names, for an agent lapis
// started without a model, or empty when no line says it:
//   Claude Code  its welcome box's "Opus 5.5 (1M context) · Claude Max"
//                (a model name, then " · " and a plan or "API ..."), as the
//                API id ("claude-opus-5-5[1m]")
//   Codex        its header's "model: gpt-6-codex high  /model to change"
// Written from the CLIs' layouts as they were known, not checked against
// every version: a line that does not fit is not read, and nothing is
// guessed. agy's start screen names no model; its settings do.
[[nodiscard]] Choice screen_model(const QStringList& screen, Format format);
// Whether `reported` (what a conversation file says) is the model `named`
// (an alias or id lapis started the agent with, `resolved` the API id the
// CLI's list gives for it): the same id, the alias's API id, or either
// without a context suffix ("claude-opus-5-5" for "opus[1m]") when the
// report carries none. Then the name it was started with keeps showing.
[[nodiscard]] bool same_model(const QString& named, const QString& resolved,
                              const QString& reported);

} // namespace lapis::desktop::transcript
#endif
