#include "terminal_hooks.hpp"

#include <QJsonDocument>
#include <cstdint>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <vector>

namespace lapis::session {
class NotifyTurnsTestAccess final {
  public:
    [[nodiscard]] static std::uint64_t sequence(const NotifyTurns& turns) {
        return turns.sequence_;
    }
};
} // namespace lapis::session

namespace {
using lapis::session::NotifyTurns;
using lapis::session::NotifyTurnsTestAccess;
using lapis::session::TerminalHookChannel;
using lapis::session::TerminalHookEvent;
namespace attention = lapis::session::attention;

void require(bool value, std::source_location where = std::source_location::current()) {
    if (!value)
        throw std::runtime_error("terminal-hooks check failed at line " +
                                 std::to_string(where.line()));
}

constexpr char nonce[] = "0123456789abcdef0123456789abcdef";
QByteArray init(const QByteArray& cli = "claude", const QByteArray& value = nonce) {
    return "\x1b]7717;lapis-init;" + cli + ";" + value + "\x07";
}
QByteArray event(const QJsonObject& source, const QByteArray& value = nonce,
                 const char* terminator = "\x07") {
    return "\x1b]7717;lapis-event;" + value + ";" +
           QJsonDocument(source).toJson(QJsonDocument::Compact).toBase64() + terminator;
}

// Sequences vanish from the output at any read boundary, with either
// terminator, and an authenticated event arrives once.
void removes_sequences_across_reads() {
    const QJsonObject stop{{"hook_event_name", "Stop"}, {"session_id", "s"}};
    const QByteArray whole =
        "login\r\n" + init() + "\x1b[1mbold\x1b[0m" + event(stop, nonce, "\x1b\\") + "after\x1b";
    const QByteArray visible = "login\r\n\x1b[1mbold\x1b[0mafter\x1b";
    for (qsizetype split = 1; split < whole.size(); ++split) {
        TerminalHookChannel channel;
        std::vector<TerminalHookEvent> events;
        auto shown = channel.filter(QByteArrayView(whole).first(split), events);
        shown += channel.filter(QByteArrayView(whole).sliced(split), events);
        shown += channel.filter("x", events);
        require(shown == visible + "x");
        require(events.size() == 1 && events.front().cli == QStringLiteral("claude") &&
                events.front().source == stop);
    }
}

// Only the first init binds; events need its nonce; other OSC text and
// broken sequences reach the terminal untouched.
void authenticates_events() {
    TerminalHookChannel channel;
    std::vector<TerminalHookEvent> events;
    const QJsonObject done{{"type", "agent-turn-complete"}};
    require(channel.filter(event(done), events).isEmpty() && events.empty());
    require(channel.filter(init("other"), events).isEmpty() && !channel.bound());
    require(channel.filter(init("codex", "short"), events).isEmpty() && !channel.bound());
    require(channel.filter(init("codex", "0123456789ABCDEF0123456789ABCDEF"), events).isEmpty() &&
            !channel.bound());
    require(channel.filter(init("codex"), events).isEmpty() && channel.bound());
    const QByteArray forged("ffffffffffffffffffffffffffffffff");
    require(channel.filter(init("claude", forged), events).isEmpty());
    require(channel.cli() == QStringLiteral("codex"));
    require(channel.filter(event(done, forged), events).isEmpty() && events.empty());
    require(channel.filter(QByteArray("\x1b]7717;lapis-event;") + nonce + ";!!\x07", events)
                .isEmpty() &&
            events.empty());
    require(channel.filter(event(done), events).isEmpty() && events.size() == 1);
    const QByteArray title = "\x1b]0;title\x07";
    require(channel.filter(title, events) == title);
    const QByteArray broken = "\x1b]7717;lapis-event;x\x1b[31m";
    require(channel.filter(broken, events) == broken);
    QByteArray endless = "\x1b]7717;lapis-event;";
    endless += QByteArray(TerminalHookChannel::max_sequence + 21, 'a');
    require(channel.filter(endless, events).isEmpty() && events.size() == 1);
    // The oversized candidate is quarantined through its terminator; a later
    // authenticated event still passes instead of being bypassed as raw output.
    require(channel.filter(event(done), events).isEmpty() && events.size() == 1);
    require(channel.filter(event(done), events).isEmpty() && events.size() == 2);
    const QByteArray oversized_done = init("codex") + endless + "\x07";
    for (qsizetype split = 1; split < oversized_done.size(); ++split) {
        TerminalHookChannel split_channel;
        std::vector<TerminalHookEvent> split_events;
        auto quarantined =
            split_channel.filter(QByteArrayView(oversized_done).first(split), split_events);
        quarantined +=
            split_channel.filter(QByteArrayView(oversized_done).sliced(split), split_events);
        quarantined += split_channel.filter(event(done), split_events);
        require(quarantined.isEmpty() && split_events.size() == 1);
    }
}

// lapis's OMP extension binds as "omp", and its events carry that name.
void binds_omp() {
    TerminalHookChannel channel;
    std::vector<TerminalHookEvent> events;
    const QJsonObject end{{"type", "agent_end"}, {"session_id", "s"}};
    require(channel.filter(init("omp") + event(end), events).isEmpty() && channel.bound());
    require(events.size() == 1 && events.front().cli == QStringLiteral("omp") &&
            events.front().source == end);
}

// A local Codex agent's channel is bound by the service with a nonce it made
// itself. A printed init can neither replace it nor bind a second CLI, a CLI
// and a nonce are each bound once, and a notify event's thread identity
// arrives with the event.
void binds_service_nonce() {
    TerminalHookChannel channel;
    require(!channel.bind("codex", "short") && !channel.bound());
    require(channel.bind("codex", nonce) && channel.bound());
    require(!channel.bind("codex", QByteArray(32, '0')) &&
            channel.cli() == QStringLiteral("codex"));
    require(!channel.bind("claude", nonce));
    std::vector<TerminalHookEvent> events;
    const QByteArray forged("ffffffffffffffffffffffffffffffff");
    const QJsonObject done{{"type", "agent-turn-complete"},
                           {"thread-id", "019a0000-0000-7000-8000-000000000001"},
                           {"turn-id", "t1"}};
    require(channel.filter("a" + init("claude", forged) + "b", events) == "ab");
    require(channel.filter(event(done, forged), events).isEmpty() && events.empty());
    require(channel.cli() == QStringLiteral("codex"));
    require(channel.filter(event(done), events).isEmpty() && events.size() == 1);
    require(events.front().cli == QStringLiteral("codex") &&
            events.front().source.value("thread-id") ==
                QStringLiteral("019a0000-0000-7000-8000-000000000001"));
}

// A lapis Shell's channel is bound by the service for every CLI its aliases
// may run, each with a nonce of its own: an event arrives under the CLI its
// nonce was bound for, a printed init adds nothing, and a ninth CLI is one
// too many.
void binds_many_clis() {
    TerminalHookChannel channel;
    const QByteArray claude(32, 'e');
    const QByteArray pi(32, 'f');
    require(channel.bind("codex", nonce) && channel.bind("claude", claude) &&
            channel.bind("pi", pi));
    require(channel.cli() == QStringLiteral("codex"));
    for (int index = 3; index < 8; ++index)
        require(channel.bind(QByteArray("c") + QByteArray::number(index),
                             QByteArray(32, static_cast<char>('0' + index))));
    require(!channel.bind("one-too-many", QByteArray(32, '9')));
    std::vector<TerminalHookEvent> events;
    const QJsonObject done{{"type", "agent-turn-complete"}};
    require(
        channel.filter(init("omp") + event(done) + event(done, claude) + event(done, pi), events)
            .isEmpty());
    require(events.size() == 3);
    require(events.at(0).cli == QStringLiteral("codex") &&
            events.at(1).cli == QStringLiteral("claude") &&
            events.at(2).cli == QStringLiteral("pi") && events.at(2).source == done);
}

// An oversized incomplete hook never erases terminal output that arrived
// before it, a bare backslash does not end quarantine, and quarantine itself
// cannot suppress later output indefinitely.
void bounds_oversized_quarantine() {
    const QByteArray prefix = "login\r\n";
    const QByteArray marker = "\x1b]7717;lapis-event;" + QByteArray(nonce) + ";";
    QByteArray oversized_first = prefix + marker;
    oversized_first += QByteArray(TerminalHookChannel::max_sequence + 1, 'a');
    const QByteArray resumed = "\x07"
                               "after\r\n";

    TerminalHookChannel channel;
    std::vector<TerminalHookEvent> events;
    require(channel.filter(oversized_first, events) == prefix);
    require(channel.filter(resumed, events) == "after\r\n");
    require(events.empty());

    TerminalHookChannel backslash_channel;
    require(backslash_channel.filter(oversized_first, events) == prefix);
    require(backslash_channel.filter("\\hidden\x07shown\r\n", events) == "shown\r\n");
    require(events.empty());

    TerminalHookChannel recovery_channel;
    require(recovery_channel.filter(oversized_first, events) == prefix);
    const QByteArray silent(TerminalHookChannel::max_sequence, 'q');
    while (true) {
        const auto shown = recovery_channel.filter(silent, events);
        if (!shown.isEmpty())
            break;
        require(events.empty());
    }
    require(recovery_channel.filter("recovered\r\n", events) == "recovered\r\n");
    require(events.empty());
}

// Codex reports only finished turns: a finished turn is observed, submitted
// input returns the activity to unknown, and a repeat changes nothing.
void notify_turns() {
    attention::State state("session", "codex-notify");
    NotifyTurns turns(state);
    require(!turns.submitted());
    require(!turns.completed({{"type", "other"}}, 1));
    require(turns.completed({{"type", "agent-turn-complete"}}, 1));
    require(state.ready() && state.activity() == attention::Activity::turn_completed);
    require(!turns.completed({{"type", "agent-turn-complete"}}, 2));
    require(turns.submitted() && state.activity() == attention::Activity::unknown);
    require(!turns.submitted());
    require(!turns.completed({{"type", "agent-turn-complete"}}, 3));
    require(state.activity() == attention::Activity::unknown);
    require(turns.completed({{"type", "agent-turn-complete"}}, 3));
    require(state.activity() == attention::Activity::turn_completed);
    // A failed transition must not consume an adapter sequence.
    state.overflow();
    require(!turns.completed({{"type", "agent-turn-complete"}}, 4));
    require(NotifyTurnsTestAccess::sequence(turns) == 4);

    // A finished turn, then a lost stream, keeps the loss visible: the adapter
    // never re-synchronizes on its own, and its sequence stays where it was.
    attention::State lost("session", "codex-notify");
    NotifyTurns reported(lost);
    require(reported.completed({{"type", "agent-turn-complete"}}, 5));
    require(lost.ready() && lost.activity() == attention::Activity::turn_completed);
    lost.disconnect();
    require(!reported.completed({{"type", "agent-turn-complete"}}, 6));
    require(NotifyTurnsTestAccess::sequence(reported) == 2);
    require(!reported.submitted());
    require(NotifyTurnsTestAccess::sequence(reported) == 2);
}

// Return during an in-flight turn must consume the next completion, and a
// rejected initial observation retries without reusing its source epoch.
void notify_turn_recovery() {
    attention::State state("session", "codex-notify");
    NotifyTurns turns(state);
    require(turns.completed({{"type", "agent-turn-complete"}}, 1));
    require(turns.submitted() && state.activity() == attention::Activity::unknown);
    require(!turns.submitted());
    require(!turns.completed({{"type", "agent-turn-complete"}}, 2));
    require(state.activity() == attention::Activity::unknown);
    require(turns.completed({{"type", "agent-turn-complete"}}, 3));
    require(state.activity() == attention::Activity::turn_completed);
    require(turns.diagnostic().contains(QStringLiteral("synchronized=true")));

    attention::State rejected("session", "codex-notify");
    rejected.connect(1, {false, false, false});
    NotifyTurns retry(rejected);
    require(!retry.completed({{"type", "agent-turn-complete"}}, 1));
    require(!retry.completed({{"type", "agent-turn-complete"}}, 1));
    require(!rejected.ready() && rejected.epoch() == 1);
    require(NotifyTurnsTestAccess::sequence(retry) == 0);
    require(retry.diagnostic().contains(QStringLiteral("synchronized=false")));
}
} // namespace

int main() {
    try {
        removes_sequences_across_reads();
        authenticates_events();
        binds_omp();
        binds_service_nonce();
        binds_many_clis();
        bounds_oversized_quarantine();
        notify_turns();
        notify_turn_recovery();
        std::cout << "terminal-hooks: ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
