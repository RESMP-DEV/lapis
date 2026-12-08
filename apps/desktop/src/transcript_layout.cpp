#include "transcript.hpp"

#include <QSet>
#include <QString>
#include <QStringList>

#include <utility>
#include <vector>

namespace lapis::desktop::transcript {
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
QString work_summary(const std::vector<Item>& items, int first, int last, int except) {
    int commands = 0, searches = 0, web = 0, agents = 0, tools = 0;
    QSet<QString> edited, read;
    for (int i = first; i <= last; ++i) {
        if (i == except)
            continue;
        const auto& item = items[static_cast<size_t>(i)];
        // A check folded into the task it checks is not work of its own.
        if (item.kind != Kind::tool || item.quiet)
            continue;
        const auto& verb = item.title;
        if (verb == QLatin1String("Ran") || verb == QLatin1String("Started in background"))
            ++commands;
        else if (verb == QLatin1String("Edited") || verb == QLatin1String("Wrote") ||
                 verb == QLatin1String("Deleted")) // Deleted: Codex's patches
            edited.insert(item.body);
        else if (verb == QLatin1String("Read"))
            read.insert(item.body);
        else if (verb == QLatin1String("Searched for") || verb == QLatin1String("Listed"))
            ++searches;
        else if (verb.startsWith(QLatin1String("Searched the web")) ||
                 verb == QLatin1String("Fetched"))
            ++web;
        else if (verb == QLatin1String("Subagent"))
            ++agents;
        else
            ++tools;
    }
    const auto counted = [](int n, const char* one, const char* many) {
        return n == 1 ? QString::fromUtf8(one) : QString::fromUtf8(many).arg(n);
    };
    QStringList parts;
    if (commands > 0)
        parts << counted(commands, "ran a command", "ran %1 commands");
    if (!edited.isEmpty())
        parts << counted(static_cast<int>(edited.size()), "edited a file", "edited %1 files");
    if (!read.isEmpty())
        parts << counted(static_cast<int>(read.size()), "read a file", "read %1 files");
    if (searches > 0)
        parts << counted(searches, "searched once", "searched %1 times");
    if (web > 0)
        parts << QStringLiteral("used the web");
    if (agents > 0)
        parts << counted(agents, "started an agent", "started %1 agents");
    if (tools > 0)
        parts << counted(tools, "called a tool", "called %1 tools");
    return parts.join(QStringLiteral(", "));
}

int expand_from(const Layout& layout) {
    if constexpr (expanded_finished_turns <= 0)
        return expand_none;
    int finished = 0;
    for (auto t = layout.turns.size(); t-- > 0;) {
        // A turn with no end recorded may still be running, whether or not
        // the view knows the agent works yet.
        // A turn with no steps (a plain answer) has nothing to show.
        // Another agent's exchange is not the turn the person comes back to.
        if (layout.turns[t].live || !layout.turns[t].closed || layout.turns[t].steps == 0 ||
            layout.turns[t].peer)
            continue;
        if (++finished >= expanded_finished_turns)
            return layout.turns[t].start;
    }
    return 0;
}

int person_anchor(const Layout& layout) {
    auto row = layout.rows.size();
    // Back over the folded peer rows at the end...
    while (row > 0 && layout.rows[row - 1].peer && !layout.rows[row - 1].expanded)
        --row;
    if (row == layout.rows.size() || row == 0)
        return -1;
    // ...to the last row of a turn the person started.
    const auto& last = layout.rows[row - 1];
    if (last.turn < 0 || layout.turns[static_cast<size_t>(last.turn)].peer)
        return -1;
    return static_cast<int>(row - 1);
}

// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
Layout lay_out(const std::vector<Item>& items, const QSet<int>& toggled, bool live, int expand_from,
               const QSet<int>& peers_open, bool request_waiting) {
    Layout out;
    const int count = static_cast<int>(items.size());
    std::vector<int> turn_of(items.size(), -1);
    int open = -1;
    for (int i = 0; i < count; ++i) {
        const auto& item = items[static_cast<size_t>(i)];
        if (item.dropped)
            continue;
        if (item.kind == Kind::turn) {
            // The CLI's own "turn took" record ends the turn and times it.
            if (open >= 0) {
                auto& turn = out.turns[static_cast<size_t>(open)];
                turn.duration_ms = item.duration_ms;
                turn.last = i;
                turn.closed = true;
                turn_of[static_cast<size_t>(i)] = open;
                open = -1;
            }
            continue;
        }
        if (item.between_turns && open >= 0) {
            out.turns[static_cast<size_t>(open)].closed = true;
            open = -1;
        }
        // Text and an image sent together are one prompt in two items.
        const bool same_prompt = open >= 0 && item.kind == Kind::prompt && i > 0 &&
                                 items[static_cast<size_t>(i - 1)].kind == Kind::prompt &&
                                 items[static_cast<size_t>(i - 1)].record == item.record;
        if (item.starts_turn && !same_prompt) {
            if (open >= 0)
                out.turns[static_cast<size_t>(open)].closed = true;
            Turn turn;
            turn.start = i;
            out.turns.push_back(turn);
            open = static_cast<int>(out.turns.size()) - 1;
        }
        if (open >= 0) {
            turn_of[static_cast<size_t>(i)] = open;
            out.turns[static_cast<size_t>(open)].last = i;
        }
    }

    // The end of the prompt that starts at `at`: text and an image sent
    // together are one prompt in several items of one record.
    const auto prompt_end = [&items](int at, int last) {
        int end = at;
        while (end + 1 <= last && items[static_cast<size_t>(end) + 1].kind == Kind::prompt &&
               items[static_cast<size_t>(end) + 1].record == items[static_cast<size_t>(at)].record)
            ++end;
        return end;
    };
    const auto at_of = [&items](int i) { return items[static_cast<size_t>(i)].at_ms; };
    // Each turn's prompt, its parts (split at the prompts it read mid-turn),
    // its final reply, and how much folds between.
    std::vector<int> header_end(out.turns.size());
    for (size_t t = 0; t < out.turns.size(); ++t) {
        auto& turn = out.turns[t];
        const int end = prompt_end(turn.start, turn.last);
        header_end[t] = end;
        turn.live = live && t + 1 == out.turns.size() && !turn.closed;
        Part first_part;
        first_part.lead = turn.start;
        first_part.first = end + 1;
        turn.parts.push_back(first_part);
        for (int i = end + 1; i <= turn.last; ++i) {
            const auto& item = items[static_cast<size_t>(i)];
            if (item.kind != Kind::prompt || item.queued || item.dropped)
                continue;
            // A steering prompt (its first item) leads the next part.
            const int lead = i;
            turn.parts.back().last = i - 1;
            i = prompt_end(i, turn.last);
            Part steered;
            steered.lead = lead;
            steered.first = i + 1;
            turn.parts.push_back(steered);
        }
        turn.parts.back().last = turn.last;
        // The final reply is the last part's last reply; a running turn's
        // replies so far are interim, listed with its steps.
        for (int i = turn.last; !turn.live && i >= turn.parts.back().first; --i)
            if (items[static_cast<size_t>(i)].kind == Kind::reply &&
                !items[static_cast<size_t>(i)].dropped) {
                turn.final_reply = i;
                break;
            }
        if (turn.duration_ms <= 0) {
            const auto first = at_of(turn.start);
            const auto last = at_of(turn.last);
            if (first > 0 && last > first)
                turn.duration_ms = last - first;
        }
        for (size_t p = 0; p < turn.parts.size(); ++p) {
            auto& part = turn.parts[p];
            for (int i = part.first; i <= part.last; ++i) {
                const auto& item = items[static_cast<size_t>(i)];
                // A prompt sent mid-turn stays in view, not folded with the
                // work; a check folded into its task is not a step.
                if (i != turn.final_reply && item.kind != Kind::turn && item.kind != Kind::prompt &&
                    !item.dropped && !item.quiet)
                    ++part.steps;
            }
            turn.steps += part.steps;
            const bool running = turn.live && p + 1 == turn.parts.size();
            if (part.steps > 0 && !running)
                part.summary = work_summary(items, part.first, part.last, turn.final_reply);
            // A part lasts from its prompt to the next one; the last, to the
            // turn's end.
            if (turn.parts.size() == 1) {
                part.duration_ms = turn.duration_ms;
            } else if (p + 1 < turn.parts.size()) {
                const auto from = at_of(part.lead), to = at_of(turn.parts[p + 1].lead);
                part.duration_ms = from > 0 && to > from ? to - from : 0;
            } else {
                const auto start = at_of(turn.start), from = at_of(part.lead);
                part.duration_ms = start > 0 && from >= start && turn.duration_ms > from - start
                                       ? turn.duration_ms - (from - start)
                                       : 0;
            }
        }
        if (turn.closed && turn.steps > 0)
            turn.summary = work_summary(items, end + 1, turn.last, turn.final_reply);
        // Another agent's message starts a peer turn, which folds to one row
        // unless something in it is for the person: a prompt of theirs it
        // read mid-turn, a question to them with no answer yet, or (the last
        // turn) a request waiting in the terminal.
        const auto& lead = items[static_cast<size_t>(turn.start)];
        turn.peer = lead.kind == Kind::prompt && lead.peer;
        if (!turn.peer)
            continue;
        turn.held = request_waiting && t + 1 == out.turns.size();
        for (int i = end + 1; i <= turn.last && !turn.held; ++i) {
            const auto& item = items[static_cast<size_t>(i)];
            if (item.dropped)
                continue;
            turn.held =
                (item.kind == Kind::prompt && !item.queued && !item.peer) ||
                (item.kind == Kind::tool && !item.answered && item.title == QLatin1String("Asked"));
        }
        turn.folded = !turn.held && !peers_open.contains(turn.start);
    }

    out.rows.reserve(items.size());
    for (int i = 0; i < count; ++i) {
        const int t = turn_of[static_cast<size_t>(i)];
        const auto kind = items[static_cast<size_t>(i)].kind;
        if (items[static_cast<size_t>(i)].dropped)
            continue;
        if (t < 0) {
            if (kind != Kind::turn)
                out.rows.push_back({.item = i, .turn = -1});
            continue;
        }
        if (i != out.turns[static_cast<size_t>(t)].start)
            continue; // a turn's rows are made at its start, below
        const auto& turn = out.turns[static_cast<size_t>(t)];
        const auto shown = [&items](int at) {
            const auto& item = items[static_cast<size_t>(at)];
            // A background task's wake-up starts a turn but is not worth a line.
            return !item.dropped && !item.quiet && item.kind != Kind::turn;
        };
        // Prompts still waiting in the CLI's queue come last, in order.
        const auto queued_rows = [&] {
            for (int at = header_end[static_cast<size_t>(t)] + 1; at <= turn.last; ++at) {
                const auto& item = items[static_cast<size_t>(at)];
                if (item.kind == Kind::prompt && item.queued && !item.dropped)
                    out.rows.push_back({.item = at, .turn = t});
            }
        };
        if (turn.peer && !turn.held) {
            out.rows.push_back(
                {.item = turn.start, .turn = t, .expanded = !turn.folded, .peer = true});
            if (turn.folded) {
                queued_rows();
                continue;
            }
        }
        for (int at = turn.start; at <= header_end[static_cast<size_t>(t)]; ++at)
            if (shown(at))
                out.rows.push_back({.item = at, .turn = t});
        for (size_t p = 0; p < turn.parts.size(); ++p) {
            const auto& part = turn.parts[p];
            const int number = static_cast<int>(p);
            if (p > 0)
                for (int at = part.lead; at < part.first; ++at)
                    if (shown(at))
                        out.rows.push_back({.item = at, .turn = t});
            const bool running = turn.live && p + 1 == turn.parts.size();
            if (part.steps == 0 && !running)
                continue;
            const bool expanded = (part.lead >= expand_from) != toggled.contains(part.lead);
            out.rows.push_back(
                {.item = -1, .turn = t, .part = number, .live = running, .expanded = expanded});
            if (!expanded)
                continue;
            // A running part's replies so far are interim: final_reply is
            // -1, so they list with its steps.
            for (int at = part.first; at <= part.last; ++at) {
                const auto& item = items[static_cast<size_t>(at)];
                if (at != turn.final_reply && item.kind != Kind::prompt && shown(at))
                    out.rows.push_back({.item = at, .turn = t, .in_work = true});
            }
        }
        // The final reply closes the turn, after any work shown above it.
        if (turn.final_reply >= 0 && !turn.live)
            out.rows.push_back({.item = turn.final_reply, .turn = t});
        queued_rows();
    }
    return out;
}

std::vector<int> live_items(const std::vector<Item>& items, const Layout& layout, int turn) {
    std::vector<int> out;
    if (turn < 0 || std::cmp_greater_equal(turn, layout.turns.size()))
        return out;
    const auto& part = layout.turns[static_cast<size_t>(turn)].parts.back();
    for (int at = part.first; at <= part.last; ++at) {
        const auto& item = items[static_cast<size_t>(at)];
        if (!item.dropped && !item.quiet && item.kind != Kind::turn && item.kind != Kind::prompt)
            out.push_back(at);
    }
    return out;
}
} // namespace lapis::desktop::transcript
