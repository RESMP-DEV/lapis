#include "transcript_screen.hpp"

#include "transcript_parts.hpp"

#include <QFile>
#include <QIODevice>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>
#include <utility>
#include <vector>

namespace lapis::desktop::transcript {
namespace {
// The rows above Claude Code's input box, trailing spaces trimmed.
QStringList above_input_box(const QStringList& screen) {
    // A row that is mostly a horizontal box rule: an input box's edge.
    const auto rule = [](const QString& row) {
        const auto trimmed = row.trimmed();
        if (trimmed.size() < 20)
            return false;
        qsizetype box = 0;
        for (const auto c : trimmed)
            if (c.unicode() >= 0x2500 && c.unicode() <= 0x257F)
                ++box;
        return box * 10 >= trimmed.size() * 8;
    };
    qsizetype cut = screen.size();
    // The input box: the lowest rule, then the rule above it (its top edge).
    qsizetype found = 0;
    for (qsizetype row = screen.size() - 1; row >= 0 && found < 2; --row) {
        if (rule(screen.at(row))) {
            cut = row;
            ++found;
        }
    }
    QStringList out = screen.mid(0, cut);
    for (auto& row : out) {
        while (!row.isEmpty() && row.back().isSpace())
            row.chop(1);
    }
    return out;
}

// An echoed prompt: "❯ text" (or the older "> text") at column 0.
bool prompt_row(const QString& row) {
    return (row.startsWith(QChar(0x276F)) || row.startsWith(QLatin1Char('>'))) &&
           (row.size() == 1 || row.at(1).isSpace());
}

// A message or step: led by "●" or "⏺" at column 0.
bool block_row(const QString& row) {
    return row.startsWith(QChar(0x25CF)) || row.startsWith(QChar(0x23FA));
}

// A status row: a spinner glyph at column 0, then a space ("✻ Thinking…").
bool status_row(const QString& row) {
    if (row.size() < 3 || !row.at(1).isSpace())
        return false;
    static const QString glyphs = QStringLiteral("✻✶✳✢✽✺✹✸✷·*∗");
    return glyphs.contains(row.at(0));
}

// Letters and digits only, lowercased: text as the screen and the markdown
// both show it, whatever the markup.
QString letters(QStringView text, qsizetype limit) {
    QString out;
    for (const auto c : text) {
        if (c.isLetterOrNumber())
            out += c.toLower();
        if (out.size() >= limit)
            break;
    }
    return out;
}
} // namespace

bool compacting_shown(const QStringList& screen) {
    const auto rows = above_input_box(screen);
    for (auto row = rows.size() - 1; row >= 0; --row) {
        if (rows.at(row).trimmed().isEmpty())
            continue;
        if (status_row(rows.at(row)))
            return rows.at(row).contains(QLatin1String("Compacting conversation"));
        // Claude Code draws hints under its spinner; look a few rows up.
        if (rows.size() - row > 4)
            break;
    }
    return false;
}

// Positional contract; callers and tests pin the order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
QStringList live_lines(const QStringList& screen, const QStringList& shown) {
    if (compacting_shown(screen))
        return {};
    QStringList out = above_input_box(screen);
    // What came before the last echoed prompt is earlier turns'.
    qsizetype start = 0;
    for (auto row = out.size() - 1; row >= 0; --row)
        if (prompt_row(out.at(row))) {
            start = row + 1;
            break;
        }
    // Of this turn's, only the last block is still being written; the
    // blocks above it are finished and already in the thread.
    qsizetype block = -1;
    for (auto row = out.size() - 1; row >= start && block < 0; --row)
        if (block_row(out.at(row)))
            block = row;
    if (block >= 0) {
        start = block;
        // A reply the thread already shows in full: keep only what follows.
        const auto head = letters(QStringView(out.at(block)).mid(1), 24);
        const bool rendered =
            head.size() >= 8 && std::any_of(shown.begin(), shown.end(), [&head](const auto& text) {
                return letters(text, head.size()) == head;
            });
        if (rendered) {
            // Only the live status row: earlier ones ("Waiting for 3
            // background agents") ended with the reply.
            for (auto row = out.size() - 1; row >= block; --row)
                if (status_row(out.at(row)))
                    return {out.at(row)};
            return {};
        }
    }
    out = out.mid(start);
    while (!out.isEmpty() && out.front().trimmed().isEmpty())
        out.removeFirst();
    while (!out.isEmpty() && out.back().trimmed().isEmpty())
        out.removeLast();
    return out;
}

bool dialog_showing(const QStringList& screen) {
    // Only the input box and a dialog's top edge span the screen from column
    // 0; boxes, sliders and code samples inside a dialog are indented or drawn
    // with other characters.
    const auto full_rule = [](const QString& row) {
        qsizetype end = row.size();
        while (end > 0 && row[end - 1].isSpace())
            --end;
        if (end < 20)
            return false;
        for (qsizetype i = 0; i < end; ++i)
            if (row[i] != QChar(0x2500))
                return false;
        return true;
    };
    qsizetype lowest = -1, above = -1;
    for (qsizetype row = screen.size() - 1; row >= 0 && above < 0; --row) {
        if (!full_rule(screen.at(row)))
            continue;
        (lowest < 0 ? lowest : above) = row;
    }
    if (lowest < 0)
        return false;
    // The input box: its first row is the prompt (or a blank start), and a
    // draft of several lines keeps it under a dozen rows.
    const auto between = lowest - above - 1;
    if (above >= 0 && between >= 1 && between <= 12) {
        const auto first = screen.at(above + 1).trimmed();
        if (first.isEmpty() || first.startsWith(QChar(0x276F)) ||
            first.startsWith(QLatin1Char('>')) || first.startsWith(QLatin1Char('!')) ||
            first.startsWith(QLatin1Char('#')))
            return false;
    }
    return true;
}

namespace {
// The CLI's input box as its screen rows show it: the marked row and the
// lines it holds (blank lines kept), or row -1 when none shows.
struct InputBox {
    qsizetype row = -1;
    QStringList lines;
};

// Observed under tmux against Claude Code 2.1.322, Codex 0.157.1 and agy
// 1.5.7 (apps/desktop/tests/transcript_test.cpp, input_boxes_are_read):
// - Claude Code: "❯" between two rules, continued lines indented.
// - Codex: "›" with continued lines indented, a blank row, then its status
//   line ("model · folder · title") and hint row at the screen's foot. A
//   blank line in a draft is a blank row too. Its echoed prompts' "›" and
//   its placeholder are faint, so a typed screen drops them.
// - agy: ">" between two rules (its echoed prompts have a rule above but
//   none under), blank lines in a draft kept as blank rows. Its placeholder
//   ("Auto mode: ... (shift+tab to cycle)") is a colour, not faint.
// agy draws inline, so on a short conversation its box sits high on the
// screen: the search starts at the lowest row with text, not the screen's
// last row.
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
InputBox input_box(const QStringList& screen, Format format) {
    const QChar mark = format == Format::claude  ? QChar(0x276F) // ❯
                       : format == Format::codex ? QChar(0x203A) // ›
                                                 : QLatin1Char('>');
    // Codex's hint row under its box ("? for shortcuts", "esc to interrupt",
    // "42% context left") is indented as a continued line would be.
    static const QRegularExpression hint(
        QStringLiteral(R"(for shortcuts|context left|esc to |tab to |ctrl\s*\+|enter to )"),
        QRegularExpression::CaseInsensitiveOption);
    const auto rule = [](const QString& row) {
        const auto trimmed = row.trimmed();
        return !trimmed.isEmpty() && trimmed.at(0) == QChar(0x2500);
    };
    auto last = screen.size() - 1;
    while (last >= 0 && screen.at(last).trimmed().isEmpty())
        --last;
    // Codex's footer after a blank row: its hint row, its status line
    // (items joined by " · "), or anything on the screen's last two rows,
    // where Codex keeps them.
    const auto codex_footer = [&](qsizetype at) {
        const auto& text = screen.at(at);
        return hint.match(text).hasMatch() || text.contains(QStringLiteral(" · ")) ||
               at >= screen.size() - 2;
    };
    for (qsizetype row = last; row >= std::max<qsizetype>(0, last - 15); --row) {
        const auto line = screen.at(row).trimmed();
        if (!line.startsWith(mark))
            continue;
        QStringList lines{line.mid(1).trimmed()};
        qsizetype blanks = 0;
        bool closed = false;
        for (auto next = row + 1; next < screen.size(); ++next) {
            const auto& below = screen.at(next);
            if (below.trimmed().isEmpty()) {
                // Claude Code's box ends at its rule; a blank row is past it.
                if (format == Format::claude)
                    break;
                ++blanks;
                continue;
            }
            if (rule(below)) {
                closed = true;
                break;
            }
            if (!below.startsWith(QLatin1Char(' ')) ||
                (format == Format::codex &&
                 (blanks > 0 ? codex_footer(next) : hint.match(below).hasMatch())))
                break;
            for (; blanks > 0; --blanks)
                lines << QString();
            lines << below.trimmed();
        }
        // agy's box is closed by a rule; a marked row without one is a
        // prompt it echoed, and its box is not showing.
        if (format == Format::antigravity && !closed)
            continue;
        return {row, lines};
    }
    return {};
}

// A CLI's placeholder in an empty input box, which the screen may not draw
// faint.
bool placeholder(const QString& text, Format format) {
    static const QRegularExpression agy_mode(
        QStringLiteral(R"(^[A-Z][A-Za-z-]* mode: .*(?:\(shift\+tab to cycle\)|\.\.\.|…)$)"));
    const auto truncated = [&](QLatin1StringView full) {
        if (text == full)
            return true;
        const auto strip = text.endsWith(QLatin1String("...")) ? 3
                           : text.endsWith(QChar(0x2026))      ? 1
                                                               : 0;
        if (strip == 0 || text.size() - strip < 8)
            return false;
        return full.startsWith(QStringView(text).left(text.size() - strip));
    };
    switch (format) {
    case Format::codex:
        return truncated(QLatin1StringView("Ask Codex to do anything")) ||
               truncated(QLatin1StringView("Ask a follow-up question"));
    case Format::antigravity:
        return agy_mode.match(text).hasMatch();
    case Format::claude:
        break;
    }
    return false;
}
} // namespace

bool composer_holds(const QStringList& screen, const QString& text, Format format) {
    const auto first_line = text.trimmed().section(QLatin1Char('\n'), 0, 0).simplified();
    if (first_line.isEmpty())
        return false;
    const auto box = input_box(screen, format);
    if (box.row < 0)
        return false;
    // The box's row: what follows the mark, as typed.
    const auto held = box.lines.first().simplified();
    // Claude Code 2.1.323 shows a long or many-line paste as one
    // "[Pasted text #1 +16 lines]", counting the paste's line breaks.
    if (format == Format::claude) {
        static const QRegularExpression pasted(
            QStringLiteral(R"(^\[Pasted text #\d+(?: \+(\d+) lines?)?\])"));
        const auto match = pasted.match(held);
        if (match.hasMatch()) {
            if (!match.hasCaptured(1))
                return true;
            const auto breaks = match.captured(1).toLongLong();
            return breaks == text.count(QLatin1Char('\n')) ||
                   breaks == text.trimmed().count(QLatin1Char('\n'));
        }
    }
    const auto n = std::min<qsizetype>({first_line.size(), held.size(), 40});
    return n > 0 && (n == first_line.size() || n >= 8) &&
           QStringView(held).left(n) == QStringView(first_line).left(n);
}

QString composer_text(const QStringList& screen, Format format) {
    const auto box = input_box(screen, format);
    auto text = box.lines.join(QLatin1Char('\n')).trimmed();
    return placeholder(text, format) ? QString() : text;
}

bool input_box_showing(const QStringList& screen, Format format) {
    // The CLIs' own menus (trust, login, update, theme) mark their chosen
    // line with the same glyph: "› 1. Yes, allow Codex ...", "❯ 1. Claude
    // account". A marked numbered choice is a menu, not the input box.
    static const QRegularExpression choice(QStringLiteral(R"(^\d{1,2}[.)]\s)"));
    const auto box = input_box(screen, format);
    return box.row >= 0 && !choice.match(box.lines.first()).hasMatch();
}

bool steer_waiting(const QStringList& screen) {
    return std::any_of(screen.begin(), screen.end(), [](const QString& row) {
        return row.contains(QLatin1String("Messages to be submitted after next tool call"));
    });
}

QString queue_mode(Format format, bool agy_immediate) {
    switch (format) {
    case Format::codex:
        return QStringLiteral("steer");
    case Format::antigravity:
        return agy_immediate ? QStringLiteral("immediate") : QStringLiteral("turn-end");
    case Format::claude:
        break;
    }
    return QStringLiteral("queue");
}

bool antigravity_sends_immediately(const QString& settings_path) {
    QFile file(settings_path);
    // A settings file is a few kilobytes; a larger one is not agy's.
    constexpr qint64 most_bytes = qint64{1024} * 1024;
    if (!file.open(QIODevice::ReadOnly) || file.size() > most_bytes)
        return false;
    const auto value = QJsonDocument::fromJson(file.readAll())
                           .object()
                           .value(QLatin1String("queuedMessages"))
                           .toString();
    return value == QLatin1String("send-immediately");
}

QStringList efforts(const QString& harness) {
    // FALLBACK only: the bar uses each model's own levels from its CLI's
    // listing and comes here when that listing is empty (not yet answered,
    // or the CLI failed to answer).
    if (harness == QLatin1String("claude"))
        return {QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high"),
                QStringLiteral("xhigh"), QStringLiteral("max")};
    if (harness == QLatin1String("agy"))
        return {QStringLiteral("low"), QStringLiteral("medium"), QStringLiteral("high")};
    return {};
}

Choice split_level(const QString& shown) {
    static const QRegularExpression level(QStringLiteral(R"(^(.*?)\s*\(([^()]+)\)$)"));
    const auto text = shown.trimmed();
    const auto split = level.match(text);
    if (!split.hasMatch() || split.captured(1).isEmpty())
        return {.model = text, .effort = {}};
    auto effort = split.captured(2).toLower().remove(QLatin1Char(' '));
    if (effort == QLatin1String("extrahigh"))
        effort = QStringLiteral("xhigh");
    return {.model = split.captured(1), .effort = effort};
}

std::vector<ScreenChoice> screen_choices(const QStringList& screen, Format format) {
    // A decoration the CLIs draw before a message: ⎿ • ● ✓ ✗ ! and spaces.
    static const QRegularExpression lead(QStringLiteral(R"(^[^\p{L}]*)"));
    static const QRegularExpression claude_model(
        QStringLiteral(R"(^Set model to (.+?)(?: and saved.*| for this session.*)?$)"));
    static const QRegularExpression claude_effort(QStringLiteral(R"(^Set effort level to (\S+))"));
    static const QRegularExpression agy_model(
        QStringLiteral(R"(^Model (?:already )?set to (.+?)\.?$)"));
    static const QRegularExpression agy_effort(QStringLiteral(R"(^Effort set to (\S+?)\.?$)"));
    static const QRegularExpression agy_refused(QStringLiteral(
        R"re((?: has no ".+" effort \(available: |^Invalid model |^Unknown model ID: |^unknown model ))re"));
    static const QRegularExpression codex_model(
        QStringLiteral(R"(^Model changed to (\S+)(?: (\S+))?(?: for this conversation)?$)"));
    std::vector<ScreenChoice> found;
    for (const auto& row : screen) {
        const auto text = QString(row).remove(lead).trimmed();
        if (text.isEmpty())
            continue;
        ScreenChoice choice{
            .kind = ScreenChoice::Kind::model, .model = {}, .effort = {}, .text = text};
        switch (format) {
        case Format::claude:
            if (const auto set = claude_model.match(text); set.hasMatch()) {
                const auto id = detail::model_id(set.captured(1));
                choice.model = id.isEmpty() ? set.captured(1).trimmed() : id;
            } else if (const auto level = claude_effort.match(text); level.hasMatch()) {
                choice.kind = ScreenChoice::Kind::effort;
                choice.effort = level.captured(1);
            } else {
                continue;
            }
            break;
        case Format::antigravity:
            if (agy_refused.match(text).hasMatch()) {
                choice.kind = ScreenChoice::Kind::refused;
            } else if (const auto set = agy_model.match(text); set.hasMatch()) {
                const auto split = split_level(set.captured(1));
                choice.model = split.model;
                choice.effort = split.effort;
            } else if (const auto level = agy_effort.match(text); level.hasMatch()) {
                choice.kind = ScreenChoice::Kind::effort;
                choice.effort = level.captured(1).toLower();
            } else {
                continue;
            }
            break;
        case Format::codex:
            if (const auto set = codex_model.match(text); set.hasMatch()) {
                choice.model = set.captured(1);
                choice.effort = set.captured(2);
            } else {
                continue;
            }
            break;
        }
        found.push_back(std::move(choice));
    }
    return found;
}

Choice screen_model(const QStringList& screen, Format format) {
    // Box edges and the CLIs' marks before the text.
    static const QRegularExpression lead(QStringLiteral(R"(^[^\p{L}]*)"));
    static const QRegularExpression trail(QStringLiteral(R"([\s│|╮╯]*$)"));
    static const QRegularExpression claude_line(QStringLiteral(
        R"(^((?:[A-Z][a-z]+) \d+(?:\.\d+)?(?: \(1M context\))?) · (?:Claude|API)\b)"));
    static const QRegularExpression codex_line(QStringLiteral(
        R"(^model:\s+([A-Za-z0-9][A-Za-z0-9._:/-]*)(?:\s+(minimal|low|medium|high|xhigh|max))?(?:\s|$))"));
    for (const auto& row : screen) {
        const auto text = QString(row).remove(lead).remove(trail);
        if (text.isEmpty())
            continue;
        if (format == Format::claude) {
            if (const auto match = claude_line.match(text); match.hasMatch())
                if (const auto id = detail::model_id(match.captured(1)); !id.isEmpty())
                    return {.model = id, .effort = {}};
        } else if (format == Format::codex) {
            if (const auto match = codex_line.match(text); match.hasMatch())
                return {.model = match.captured(1), .effort = match.captured(2)};
        }
    }
    return {};
}

bool same_model(const QString& named, const QString& resolved, const QString& reported) {
    if (named.isEmpty() || reported.isEmpty())
        return false;
    if (reported == named || (!resolved.isEmpty() && reported == resolved))
        return true;
    // "claude-opus-5-5[1m]" is "claude-opus-5-5" with its context suffix.
    static const QRegularExpression suffix(QStringLiteral(R"(\[[^\[\]]*\]$)"));
    if (suffix.match(reported).hasMatch())
        return false;
    const auto bare = [](QString id) { return id.remove(suffix); };
    return bare(named) == reported || (!resolved.isEmpty() && bare(resolved) == reported);
}

QString antigravity_model_setting(const QString& settings_path) {
    QFile file(settings_path);
    constexpr qint64 most_bytes = qint64{1024} * 1024; // as antigravity_sends_immediately
    if (!file.open(QIODevice::ReadOnly) || file.size() > most_bytes)
        return {};
    return QJsonDocument::fromJson(file.readAll())
        .object()
        .value(QLatin1String("model"))
        .toString();
}

} // namespace lapis::desktop::transcript
