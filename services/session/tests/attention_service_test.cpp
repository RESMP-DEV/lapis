#define LAPIS_SESSION_SERVICE_TEST
// White-box fixture: the test TU must compile the service translation unit so
// tests can reach the private attention state through the access class below.
// NOLINTNEXTLINE(bugprone-suspicious-include)
#include "session_service.cpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QThread>
#include <functional>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <utility>

namespace lapis::session {
class AttentionServiceTestAccess final {
  public:
    static void decide(SessionService& service, const wire::AttentionDecision& decision) {
        service.decide_attention(wire::encode_attention_decision(decision));
    }

    static void use_client(SessionService& service, QLocalSocket* client) {
        service.client_ = client;
        service.ready_ = true;
        service.snapshot_in_flight_ = false;
        service.dirty_ = true;
        wire::Attachment attachment;
        attachment.identity.session_id = QByteArray(16, 's');
        attachment.identity.epoch = QByteArray(16, 'e');
        attachment.generation = 1;
        service.attachment_ = std::move(attachment);
    }

    [[nodiscard]] static const QString& diagnostic(const SessionService& service) {
        return service.decision_error_;
    }

    static void configure_notify_only(SessionService& service) {
        service.notify_state_ = std::make_unique<attention::State>(
            service.identity_.session_id.toHex().toStdString(), "codex-notify");
        service.notify_turns_ = std::make_unique<NotifyTurns>(*service.notify_state_);
    }

    static void receive_filtered_only(SessionService& service, const QByteArray& output) {
        service.terminal_hooks_.emplace();
        service.receive_output(output);
    }

    static void receive(SessionService& service, const QByteArray& output) {
        service.receive_output(output);
    }

    // A reporter bound to the service's terminal, as a started CLI's hooks are.
    static void bind_hook(SessionService& service, const char* cli, const QByteArray& nonce) {
        service.terminal_hooks_.emplace();
        if (!service.terminal_hooks_->bind(cli, nonce))
            throw std::runtime_error("the dedicated session's reporter did not bind");
    }

    [[nodiscard]] static const QString& front(const SessionService& service) {
        return service.front_cli_;
    }

    [[nodiscard]] static bool holds_notify(const SessionService& service) {
        return service.notify_turns_ != nullptr;
    }

    [[nodiscard]] static bool notify_turn_completed(const SessionService& service) {
        return service.notify_state_ &&
               service.notify_state_->activity() == attention::Activity::turn_completed;
    }

    [[nodiscard]] static const ResumeRecord& resume(const SessionService& service) {
        return service.resume_;
    }

    static void write_text(SessionService& service, QLocalSocket* source, const QByteArray& bytes) {
        service.write_input(source, wire::Kind::text, bytes);
    }

    static void resize(SessionService& service, TerminalSize size) { service.apply_resize(size); }

    static void enable_claude_rewidth(SessionService& service) { service.claude_ = true; }

    static void set_history_failed(SessionService& service, bool failed) {
        service.history_failed_ = failed;
    }

    static void reject_history_appends(SessionService& service) {
        service.history_.drain([] {});
    }

    static void finish_rewidth(SessionService& service) { service.finish_rewidth(); }

    [[nodiscard]] static qint64 rewidth_wait(SessionService& service) {
        return service.rewidth_wait_ms();
    }

    [[nodiscard]] static bool rewidth_active(const SessionService& service) {
        return service.rewidth_.has_value();
    }

    [[nodiscard]] static bool rewidth_saw_output(const SessionService& service) {
        return service.rewidth_ && service.rewidth_->saw_output;
    }

    [[nodiscard]] static bool pending_rewidth_archive(const SessionService& service) {
        return service.pending_rewidth_archive_ && !service.pending_rewidth_archive_->empty();
    }

    [[nodiscard]] static std::vector<TerminalSnapshot>
    pending_rewidth_pages(const SessionService& service) {
        return service.pending_rewidth_archive_.value_or({});
    }

    [[nodiscard]] static TerminalSnapshot terminal_snapshot(SessionService& service) {
        return service.terminal_.snapshot();
    }

    [[nodiscard]] static TerminalHistory history_metadata(SessionService& service) {
        return service.terminal_.history_metadata();
    }

    static void retire(SessionService& service, QLocalSocket* socket) { service.retire(socket); }

    [[nodiscard]] static bool process_started(const SessionService& service) {
        return service.process_started_;
    }

    [[nodiscard]] static bool terminal_closed(const SessionService& service) {
        return service.pty_.terminalClosed();
    }

    [[nodiscard]] static bool client_attached(const SessionService& service) {
        return service.client_ != nullptr;
    }

    [[nodiscard]] static std::vector<QLocalSocket*> retired_order(const SessionService& service) {
        return {service.retired_.begin(), service.retired_.end()};
    }

    [[nodiscard]] static quint64 pty_read_ns(const SessionService& service) {
        return service.timing_.pty_read_ns;
    }

    [[nodiscard]] static qsizetype sync_limit(const QByteArray& output) {
        return SessionService::synchronized_output_limit(output);
    }

    static void feed_output(SessionService& service, const QByteArray& output) {
        service.pending_output_ = output;
        service.process_output();
    }

    static void process_output(SessionService& service) { service.process_output(); }

    [[nodiscard]] static bool in_sync(const SessionService& service) { return service.in_sync_; }

    [[nodiscard]] static qint64 settle_wait(SessionService& service) {
        return service.settle_wait_ms();
    }

    static void defer_next_snapshot(SessionService& service) {
        service.snapshot_pace_.published(service.snapshot_clock_.elapsed());
    }

    static void mark_process_started(SessionService& service) { service.process_started_ = true; }

    [[nodiscard]] static bool publish_timer_active(const SessionService& service) {
        return service.timer_.isActive();
    }

    [[nodiscard]] static bool settle_timer_active(const SessionService& service) {
        return service.settle_timer_.isActive();
    }

    [[nodiscard]] static const QByteArray& pending_output(const SessionService& service) {
        return service.pending_output_;
    }

    [[nodiscard]] static quint64 snapshot_sequence(const SessionService& service) {
        return service.snapshot_sequence_;
    }

    static void publish_paced_output(SessionService& service) { service.publish_paced_output(); }

    [[nodiscard]] static bool write_pty(SessionService& service, const QByteArray& bytes) {
        return service.pty_.writeBytes(bytes);
    }
};
} // namespace lapis::session

namespace {
void require(bool value, std::source_location where = std::source_location::current()) {
    if (!value)
        throw std::runtime_error("Attention service check failed at line " +
                                 std::to_string(where.line()));
}

bool wait_for(const std::function<bool()>& condition) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!condition()) {
        if (elapsed.elapsed() >= 5000)
            return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    return true;
}

void drain_output(SessionService& service) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!AttentionServiceTestAccess::pending_output(service).isEmpty()) {
        require(elapsed.elapsed() < 5000);
        QCoreApplication::processEvents(QEventLoop::AllEvents | QEventLoop::WaitForMoreEvents, 1);
    }
}

QString row_text(const TerminalSnapshot& snapshot, std::size_t row) {
    std::u32string text;
    const std::size_t columns = snapshot.size.columns;
    for (std::size_t column = 0; column < columns; ++column)
        text += snapshot.text(row * columns + column);
    return QString::fromStdU32String(text).trimmed();
}

QByteArray conversation_line(int item) {
    return QStringLiteral("  conversation item %1 with enough text to wrap at eighty columns but "
                          "fit at one hundred")
        .arg(item)
        .toUtf8();
}

QByteArray alignment_line(int item) {
    return QStringLiteral("  conversation item %1 has unique text for alignment")
        .arg(item)
        .toUtf8();
}

// A stand-in for Codex's TUI in `directory`: the arguments lapis adds come
// first, then it behaves like cat.
QString codex_stand_in(const QTemporaryDir& directory, const QByteArray& body = "exec /bin/cat\n") {
    const auto path = directory.filePath(QStringLiteral("codex"));
    QFile script(path);
    require(script.open(QIODevice::WriteOnly) && script.write("#!/bin/sh\n" + body) > 0);
    script.close();
    require(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    return path;
}

void notify_only_rejection_names_codex() {
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-asvc-XXXXXX")};
    require(directory.isValid());
    require(QFile::setPermissions(directory.path(),
                                  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = codex_stand_in(directory),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::codex};
    const QByteArray session_id = QByteArray::fromHex(QByteArray(32, '1'));
    const QByteArray session_epoch = QByteArray::fromHex(QByteArray(32, '2'));
    SessionService service{endpoint, session_id, launch, session_epoch};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    lapis::session::AttentionServiceTestAccess::configure_notify_only(service);
    lapis::session::AttentionServiceTestAccess::use_client(service, &client);

    lapis::session::AttentionServiceTestAccess::decide(service, {.source_epoch = 1,
                                                                 .request_id = std::int64_t{19},
                                                                 .revision = 1,
                                                                 .choice = QStringLiteral("allow"),
                                                                 .answers = {}});
    QCoreApplication::processEvents();

    require(lapis::session::AttentionServiceTestAccess::diagnostic(service) ==
            QStringLiteral("Answer Codex requests in the terminal"));
}

void filtered_output_still_records_pty_timing() {
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-asvc-XXXXXX")};
    require(directory.isValid());
    require(QFile::setPermissions(directory.path(),
                                  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = codex_stand_in(directory),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::codex};
    const QByteArray session_id = QByteArray::fromHex(QByteArray(32, '1'));
    const QByteArray session_epoch = QByteArray::fromHex(QByteArray(32, '2'));
    SessionService service{endpoint, session_id, launch, session_epoch};

    lapis::session::AttentionServiceTestAccess::receive_filtered_only(
        service, "\x1b]7717;lapis-init;codex;not-bound\x07");
    require(lapis::session::AttentionServiceTestAccess::pty_read_ns(service) != 0);
}

// A local Codex agent runs as its own TUI with lapis's notify program. Each
// finished turn reaches the service through the agent's terminal, invisible
// on screen, and names the conversation to resume. A subagent's turn does
// not replace it.
// A lapis Shell's lifecycle word is a Shell's alone: in a dedicated session a
// bound reporter's "end" retires nothing the service owns.
void a_shell_lifecycle_word_retires_nothing_in_a_dedicated_session() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-dedicated-XXXXXX")};
    require(directory.isValid());
    require(QFile::setPermissions(directory.path(),
                                  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = codex_stand_in(directory),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::codex};
    SessionService service{endpoint, QByteArray::fromHex(QByteArray(32, '1')), launch,
                           QByteArray::fromHex(QByteArray(32, '2'))};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::configure_notify_only(service);
    Access::use_client(service, &client);
    const QByteArray nonce(32, 'c');
    Access::bind_hook(service, "codex", nonce);
    const QByteArray end = "\x1b]7717;lapis-event;" + nonce + ";" +
                           QJsonDocument(QJsonObject{{"event", "start"}, {"type", "lapis-alias"}})
                               .toJson(QJsonDocument::Compact)
                               .toBase64() +
                           "\x07";
    Access::receive(service, end);
    // With the word taken, the service retired its own state and rebuilt it
    // under a front that is no CLI of this session: the front stays empty.
    require(Access::front(service).isEmpty() && Access::holds_notify(service));
}

void local_codex_turns_arrive_through_notify() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-codex-XXXXXX")};
    require(directory.isValid());
    require(QFile::setPermissions(directory.path(),
                                  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const QString main_thread = QStringLiteral("019a0000-0000-7000-8000-000000000001");
    const QString subagent = QStringLiteral("019a0000-0000-7000-8000-000000000002");
    const QDir day(directory.filePath(QStringLiteral("codex-home/sessions/2026/11/09")));
    require(QDir().mkpath(day.path()));
    for (const auto& [thread, meta] :
         {std::pair{main_thread, QJsonObject{{"source", "cli"}}},
          std::pair{subagent, QJsonObject{{"parent_thread_id", main_thread}}}}) {
        QFile rollout(
            day.filePath(QStringLiteral("rollout-2026-11-09T12-00-00-%1.jsonl").arg(thread)));
        require(
            rollout.open(QIODevice::WriteOnly) &&
            rollout.write(QJsonDocument(QJsonObject{{"type", "session_meta"}, {"payload", meta}})
                              .toJson(QJsonDocument::Compact) +
                          "\n") > 0);
    }
    const auto previous_home = qgetenv("CODEX_HOME");
    qputenv("CODEX_HOME", QFile::encodeName(directory.filePath(QStringLiteral("codex-home"))));
    const auto restore_home = qScopeGuard([&previous_home] {
        if (previous_home.isNull())
            qunsetenv("CODEX_HOME");
        else
            qputenv("CODEX_HOME", previous_home);
    });
    // Codex runs the notify program it was given; this stand-in runs the same
    // command for each line it reads, as if a turn had finished.
    const auto program = codex_stand_in(directory,
                                        R"sh([ "$1" = -c ] || exit 3
case "$2" in notify=*LAPIS_HOOK_RELAY*) ;; *) exit 4 ;; esac
[ -n "$LAPIS_HOOK_NONCE" ] && [ "$LAPIS_HOOK_TTY" = "$(tty)" ] || exit 5
stty -echo
echo "codex ready"
while read -r thread; do
  sh -c 'exec python3 -c "$LAPIS_HOOK_RELAY" codex "$1" 2>/dev/null' lapis \
    "{\"type\":\"agent-turn-complete\",\"thread-id\":\"$thread\",\"turn-id\":\"t1\"}"
  echo "turn done"
done
)sh");
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = program,
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::codex};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    const auto screen = [&service] {
        const auto snapshot = Access::terminal_snapshot(service);
        QString text;
        for (std::size_t row = 0; row < snapshot.size.rows; ++row)
            text += row_text(snapshot, row) + QLatin1Char('\n');
        return text;
    };
    require(wait_for([&] { return screen().contains(QStringLiteral("codex ready")); }));
    require(!Access::notify_turn_completed(service));

    require(Access::write_pty(service, subagent.toUtf8() + "\n"));
    require(wait_for([&] { return Access::notify_turn_completed(service); }));
    require(Access::resume(service).session_id.isEmpty());

    require(Access::write_pty(service, main_thread.toUtf8() + "\n"));
    require(wait_for([&] { return Access::resume(service).session_id == main_thread; }));
    require(Access::resume(service).agent == QStringLiteral("codex") &&
            Access::resume(service).source == ResumeSource::observer);
    const auto saved = read_resume_record(endpoint);
    require(saved && saved->session_id == main_thread && saved->source == ResumeSource::observer);
    require(wait_for([&] { return screen().count(QStringLiteral("turn done")) == 2; }));
    require(!screen().contains(QStringLiteral("7717")) &&
            !screen().contains(QStringLiteral("lapis-event")));
}

// A local OMP agent's extension reports a finished turn and its session id
// through the terminal; submitted input starts the next turn.
void omp_turns_arrive_through_the_terminal() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-omp-XXXXXX")};
    require(directory.isValid());
    require(QFile::setPermissions(directory.path(),
                                  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    const auto program = directory.filePath(QStringLiteral("omp"));
    require(QFile::link(QStringLiteral("/bin/cat"), program));
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = program,
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};

    const QByteArray nonce("0123456789abcdef0123456789abcdef");
    const auto frame = [&nonce](const char* type) {
        const QJsonObject source{{"type", type},
                                 {"session_id", "01a00000-0000-7000-8000-000000000001"}};
        return "\x1b]7717;lapis-event;" + nonce + ";" +
               QJsonDocument(source).toJson(QJsonDocument::Compact).toBase64() + "\x07";
    };
    Access::receive(service, "\x1b]7717;lapis-init;omp;" + nonce + "\x07" + frame("session_start"));
    require(!Access::notify_turn_completed(service));
    require(Access::resume(service).agent == QStringLiteral("omp") &&
            Access::resume(service).session_id ==
                QStringLiteral("01a00000-0000-7000-8000-000000000001"));
    // A subagent's printed checkpoint names a session `omp --resume` cannot find.
    const QJsonObject subagent{
        {"version", 1}, {"agent", "omp"}, {"session_id", "01a00000-0000-7000-8000-000000000002"}};
    Access::receive(service, "\x1b]1337;SetUserVar=agent_checkpoint=" +
                                 QJsonDocument(subagent).toJson(QJsonDocument::Compact).toBase64() +
                                 "\x07");
    require(Access::resume(service).session_id ==
            QStringLiteral("01a00000-0000-7000-8000-000000000001"));
    Access::receive(service, frame("agent_end"));
    require(Access::notify_turn_completed(service));
}

// A Claude Code agent on another machine reports its session through hooks
// relayed in its terminal. The service records it as `relayed`, follows a
// /clear (SessionEnd, then a new SessionStart), and printed checkpoints cannot
// replace it.
void remote_claude_sessions_are_recorded_as_relayed() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-relayed-XXXXXX")};
    require(directory.isValid());
    require(QFile::setPermissions(directory.path(),
                                  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    // The transport is recognised by its program's name: ssh.
    const auto program = directory.filePath(QStringLiteral("ssh"));
    require(QFile::link(QStringLiteral("/bin/cat"), program));
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = program,
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    const QByteArray nonce("0123456789abcdef0123456789abcdef");
    const auto frame = [&nonce](const char* event, const QString& session) {
        const QJsonObject source{
            {"hook_event_name", event}, {"session_id", session}, {"source", "startup"}};
        return "\x1b]7717;lapis-event;" + nonce + ";" +
               QJsonDocument(source).toJson(QJsonDocument::Compact).toBase64() + "\x07";
    };
    const auto first = QStringLiteral("5e550000-0000-4000-8000-000000000001");
    const auto cleared = QStringLiteral("5e550000-0000-4000-8000-000000000002");
    Access::receive(service,
                    "\x1b]7717;lapis-init;claude;" + nonce + "\x07" + frame("SessionStart", first));
    // The observer publishes after the transport callback returns.
    require(wait_for([&] { return Access::resume(service).session_id == first; }));
    require(Access::resume(service).agent == QStringLiteral("claude") &&
            Access::resume(service).source == ResumeSource::relayed);
    auto saved = read_resume_record(endpoint);
    require(saved && saved->session_id == first && saved->source == ResumeSource::relayed);
    Access::receive(service, frame("SessionEnd", first) + frame("SessionStart", cleared));
    require(wait_for([&] { return Access::resume(service).session_id == cleared; }));
    saved = read_resume_record(endpoint);
    require(saved && saved->session_id == cleared && saved->source == ResumeSource::relayed);
    // A checkpoint printed into the terminal cannot replace it.
    const QJsonObject printed{{"version", 1},
                              {"agent", "claude"},
                              {"session_id", "5e550000-0000-4000-8000-0000000000ff"}};
    Access::receive(service, "\x1b]1337;SetUserVar=agent_checkpoint=" +
                                 QJsonDocument(printed).toJson(QJsonDocument::Compact).toBase64() +
                                 "\x07");
    QCoreApplication::processEvents();
    require(Access::resume(service).session_id == cleared &&
            Access::resume(service).source == ResumeSource::relayed);
}

void parser_carries_a_split_synchronized_marker() {
    using Access = lapis::session::AttentionServiceTestAccess;
    const QByteArray begin = QByteArrayLiteral("\x1b[?2026h");
    const QByteArray end = QByteArrayLiteral("\x1b[?2026l");
    require(Access::sync_limit(QByteArrayLiteral("plain output")) == 12);
    require(Access::sync_limit(begin + QByteArrayLiteral("frame")) == begin.size());
    require(Access::sync_limit(begin + QByteArrayLiteral("frame") + end +
                               QByteArrayLiteral("next")) == begin.size());
    require(Access::sync_limit(begin.left(4)) == -begin.size());
    require(Access::sync_limit(QByteArrayLiteral("x") + begin.left(4)) == -begin.size());
}

void adjacent_updates_do_not_hide_a_finished_frame() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-sync-XXXXXX")};
    require(directory.isValid());
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);

    const QByteArray begin = QByteArrayLiteral("\x1b[?2026h");
    const QByteArray end = QByteArrayLiteral("\x1b[?2026l");
    Access::feed_output(service,
                        begin + QByteArrayLiteral("ONE") + end + begin + QByteArrayLiteral("TWO"));
    require(client.bytesToWrite() > 0);
    require(!Access::in_sync(service));
    QCoreApplication::processEvents();
    require(Access::in_sync(service));
}

// A program's first text waits for its output to go quiet, so a resumed
// conversation printed in one burst opens at its end; a blank screen does not
// wait, and once settled the screen is never held again.
void a_first_burst_of_text_settles_before_it_is_shown() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-settle-XXXXXX")};
    require(directory.isValid());
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    Access::feed_output(service, QByteArrayLiteral("\x1b[?25l\x1b]0;title\x07"));
    require(Access::settle_wait(service) == 0);
    Access::feed_output(service, QByteArrayLiteral("first line of a long transcript\r\n"));
    require(Access::settle_wait(service) > 0);
    QThread::msleep(80);
    Access::feed_output(service, QByteArrayLiteral("more of it\r\n"));
    const auto still = Access::settle_wait(service);
    require(still > 100 && still <= 150);
    QThread::msleep(170);
    require(Access::settle_wait(service) == 0);
    Access::feed_output(service, QByteArrayLiteral("a later line\r\n"));
    require(Access::settle_wait(service) == 0);
}

// Settling is a hold on publication, never a hold on parsing: a large resume
// burst must drain while the first visible frame waits for quiet.
void startup_settling_does_not_block_the_parser() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-settle-parse-XXXXXX")};
    require(directory.isValid());
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    Access::defer_next_snapshot(service);
    Access::mark_process_started(service);

    // A pass is bounded by wall clock, so the first burst may parse whole.
    Access::feed_output(service, QByteArray(32 * 1024LL, 'x'));
    require(Access::publish_timer_active(service));
    Access::publish_paced_output(service);
    require(Access::settle_timer_active(service));
    require(!Access::publish_timer_active(service));
    for (int pass = 0; !Access::pending_output(service).isEmpty(); ++pass) {
        require(pass < 64);
        Access::process_output(service);
    }
    // More of the burst arrives while the first frame settles.
    Access::feed_output(service, QByteArray(32 * 1024LL, 'y'));
    // Drive the parser directly in bounded passes. The settle timer cannot
    // fire during a synchronous call, so sanitizer scheduling cannot turn this
    // into a race between parser progress and the settle cap.
    for (int pass = 0; !Access::pending_output(service).isEmpty(); ++pass) {
        require(pass < 64);
        Access::process_output(service);
    }
    require(Access::pending_output(service).isEmpty());
    require(Access::settle_timer_active(service));
}

void a_marker_crossing_the_chunk_boundary_feeds_as_one_unit() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-sync-XXXXXX")};
    require(directory.isValid());
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    const QByteArray padding(100, 'x');
    Access::feed_output(service, padding + QByteArrayLiteral("\x1b[?2026hWHOLE\x1b[?2026lNEXT"));
    require(Access::pending_output(service) == QByteArrayLiteral("NEXT"));
    require(client.bytesToWrite() > 0);
}

void a_completed_frame_waits_for_the_paced_publication() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-sync-XXXXXX")};
    require(directory.isValid());
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    const quint64 before_snapshot = Access::snapshot_sequence(service);
    Access::defer_next_snapshot(service);

    Access::feed_output(service, QByteArrayLiteral("\x1b[?2026hWHOLE\x1b[?2026l"));
    require(Access::publish_timer_active(service));
    require(client.bytesToWrite() == 0);
    Access::publish_paced_output(service);
    require(Access::snapshot_sequence(service) > before_snapshot);
    require(!Access::publish_timer_active(service));
}

void a_completed_frame_waits_for_an_in_flight_snapshot() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-sync-XXXXXX")};
    require(directory.isValid());
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    const QByteArray large(static_cast<qsizetype>(1024 * 1024), '0');
    require(client.write(large) > 0);
    require(client.bytesToWrite() > 0);

    const QByteArray begin = QByteArrayLiteral("\x1b[?2026h");
    Access::feed_output(service, begin + QByteArrayLiteral("WHOLE\x1b[?2026l") + begin +
                                     QByteArrayLiteral("NEXT"));
    QCoreApplication::processEvents();
    require(Access::pending_output(service) == begin + QByteArrayLiteral("NEXT"));
    require(!Access::in_sync(service));
}

void a_split_marker_waits_when_the_client_snapshot_is_in_flight() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-sync-XXXXXX")};
    require(directory.isValid());
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    const QByteArray large(static_cast<qsizetype>(1024 * 1024), '0');
    require(client.write(large) > 0);
    require(client.bytesToWrite() > 0);

    const QByteArray output = QByteArrayLiteral("x\x1b[?202");
    Access::feed_output(service, output);
    require(Access::pending_output(service) == QByteArrayLiteral("\x1b[?202"));
}

void input_backpressure_preserves_attachment() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-input-XXXXXX")};
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    require(wait_for([&] { return Access::process_started(service); }));

    Access::write_text(service, &client, QByteArray(qsizetype{2} * 1024 * 1024, 'q'));
    require(Access::client_attached(service));
}

void width_hold_waits_for_pty_redraw_bytes() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-rewidth-wait-XXXXXX")};
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    Access::enable_claude_rewidth(service);
    Access::feed_output(service, QByteArrayLiteral("conversation before resize"));

    Access::resize(service, {100, 24});
    require(Access::rewidth_active(service));
    QThread::msleep(125);
    require(Access::rewidth_wait(service) > 0);
    require(!Access::rewidth_saw_output(service));

    Access::feed_output(service, QByteArrayLiteral("conversation redraw"));
    require(Access::rewidth_saw_output(service));
    require(Access::rewidth_wait(service) > 0);
    Access::finish_rewidth(service);
    require(!Access::rewidth_active(service));
}

void width_hold_does_not_start_inside_a_synchronized_frame() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-rewidth-sync-XXXXXX")};
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    Access::enable_claude_rewidth(service);
    Access::feed_output(service, QByteArrayLiteral("\x1b[?2026hopen frame"));
    require(Access::in_sync(service));

    Access::resize(service, {100, 24});
    require(!Access::rewidth_active(service));
    Access::feed_output(service, QByteArrayLiteral("\x1b[?2026l"));
    require(!Access::in_sync(service));
}

void widening_leading_chrome_stays_above_the_cut() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-rewidth-chrome-wide-XXXXXX")};
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 20},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    Access::enable_claude_rewidth(service);

    QByteArray old_output(QByteArray(80, '-'));
    old_output += "\r\n\r\n";
    for (int item = 22; item <= 30; ++item) {
        old_output += conversation_line(item);
        if (item != 30)
            old_output += "\r\n";
    }
    Access::feed_output(service, old_output);

    Access::resize(service, {100, 20});
    require(Access::rewidth_active(service));
    QByteArray redraw(QByteArray(100, '-'));
    redraw += "\r\n\r\n";
    for (int item = 13; item <= 30; ++item) {
        redraw += conversation_line(item);
        if (item != 30)
            redraw += "\r\n";
    }
    Access::feed_output(service, redraw);
    drain_output(service);
    Access::finish_rewidth(service);

    const auto screen = Access::terminal_snapshot(service);
    require(row_text(screen, 0).startsWith(QString(20, QLatin1Char('-'))));
    require(row_text(screen, 1).isEmpty());
    require(row_text(screen, 2).startsWith(QStringLiteral("conversation item 22")));
    require(row_text(screen, 10).startsWith(QStringLiteral("conversation item 30")));
    require(row_text(screen, 11).isEmpty());
}

void narrowing_leading_chrome_shifts_the_archive_window() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-rewidth-chrome-narrow-XXXXXX")};
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {100, 20},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    Access::enable_claude_rewidth(service);

    QByteArray old_output(QByteArray(100, '-'));
    old_output += "\r\n\r\n";
    for (int item = 13; item <= 30; ++item) {
        old_output += alignment_line(item);
        if (item != 30)
            old_output += "\r\n";
    }
    Access::feed_output(service, old_output);

    Access::resize(service, {60, 20});
    require(Access::rewidth_active(service));
    QByteArray redraw(QByteArray(60, '-'));
    redraw += "\r\n\r\n";
    for (int item = 22; item <= 30; ++item) {
        redraw += alignment_line(item);
        if (item != 30)
            redraw += "\r\n";
    }
    Access::feed_output(service, redraw);
    drain_output(service);
    Access::reject_history_appends(service);
    Access::finish_rewidth(service);

    const auto pages = Access::pending_rewidth_pages(service);
    require(pages.size() == 1);
    require(pages[0].size.columns == 100);
    require(pages[0].size.rows == 9);
    for (int item = 13; item <= 21; ++item) {
        const auto row = static_cast<std::size_t>(item - 13);
        require(
            row_text(pages[0], row).startsWith(QStringLiteral("conversation item %1").arg(item)));
    }
}

void width_archive_backpressure_keeps_the_terminal_copy() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-rewidth-backpressure-XXXXXX")};
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    Access::enable_claude_rewidth(service);
    Access::feed_output(service, QByteArrayLiteral("conversation before resize"));
    Access::resize(service, {100, 24});
    require(Access::rewidth_active(service));

    QByteArray redraw;
    for (int row = 0; row < 40; ++row)
        redraw += QStringLiteral("redraw row %1\r\n").arg(row).toUtf8();
    Access::feed_output(service, redraw);
    Access::reject_history_appends(service);
    Access::finish_rewidth(service);

    require(Access::pending_rewidth_archive(service));
    const auto history = Access::history_metadata(service);
    require(history.primary_available && history.total_rows > history.viewport_rows);
}

void failed_history_preserves_the_terminal_reflow_path() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-rewidth-failed-XXXXXX")};
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    Access::enable_claude_rewidth(service);
    Access::feed_output(service, QByteArrayLiteral("conversation before failure"));
    Access::set_history_failed(service, true);

    Access::resize(service, {60, 24});
    require(!Access::rewidth_active(service));
}

// A wide terminal parses a bulk burst at the parser's own speed. A pass is
// bounded by wall clock, not by a count of row-bounded chunks: 16 chunks at
// 200 columns were 640 bytes, about 38 KB/s at one pass per frame.
void bulk_output_parses_fast_at_two_hundred_columns() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-bulk-parse-XXXXXX")};
    require(directory.isValid());
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {200, 50},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QByteArray burst;
    for (int line = 0; burst.size() < qsizetype{512} * 1024; ++line)
        burst += QStringLiteral("line %1 of a bulk transcript burst, wide enough to matter at two "
                                "hundred columns: the quick brown fox jumps over the lazy dog\r\n")
                     .arg(line)
                     .toUtf8();
    const auto total = burst.size();
    QElapsedTimer pass;
    pass.start();
    Access::feed_output(service, burst);
    const auto first_pass_ns = pass.nsecsElapsed();
    const auto first_pass_bytes = total - Access::pending_output(service).size();
    // The old cap: 16 chunks of 32768 / (4 * 200) = 40 bytes.
    require(first_pass_bytes > qsizetype{4} * 16 * 40);
    require(first_pass_ns < qint64{50} * 1000 * 1000); // the event loop gets control back
    QElapsedTimer drain;
    drain.start();
    for (int passes = 0; !Access::pending_output(service).isEmpty(); ++passes) {
        require(passes < 100000 && drain.elapsed() < 10000);
        Access::process_output(service);
        QCoreApplication::processEvents(QEventLoop::AllEvents, 1);
    }
    const auto drain_ns = std::max<qint64>(1, pass.nsecsElapsed());
    const double per_frame_kbps =
        (static_cast<double>(first_pass_bytes) / 1024.0) / (static_cast<double>(16) / 1000.0);
    const double drain_mbps =
        (static_cast<double>(total) / (1024.0 * 1024.0)) / (static_cast<double>(drain_ns) / 1e9);
    std::cout << "bulk parse at 200 columns: first pass " << first_pass_bytes << " bytes in "
              << static_cast<double>(first_pass_ns) / 1e6 << " ms (" << per_frame_kbps
              << " KB/s at one pass per 16 ms frame; was 39 KB/s); " << total << " bytes in "
              << static_cast<double>(drain_ns) / 1e6 << " ms (" << drain_mbps << " MB/s)\n";
    require(drain_mbps > 0.5);
}

// Every harness but Claude Code holds a resize's redraw too: the frames
// between SIGWINCH and a quiet screen are never published.
void other_harnesses_hold_a_resize_until_the_redraw_is_quiet() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-resize-hold-XXXXXX")};
    require(directory.isValid());
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    Access::mark_process_started(service);
    // Synchronous throughout, as in the tests above: this socket stands in
    // for an attached client, and the event loop would let the service's
    // end of it read the frames written to it.
    Access::feed_output(service, QByteArrayLiteral("screen before resize"));
    for (int waits = 0; Access::settle_wait(service) > 0; ++waits) { // startup settling
        require(waits < 100);
        QThread::msleep(10);
    }

    Access::resize(service, {100, 30});
    require(Access::rewidth_active(service));
    const quint64 held_at = Access::snapshot_sequence(service);
    // Half-drawn redraw frames arrive, a little apart.
    Access::feed_output(service, QByteArrayLiteral("\x1b[H\x1b[Jhalf of the redraw"));
    require(Access::rewidth_saw_output(service));
    Access::publish_paced_output(service);
    require(Access::settle_timer_active(service));
    require(Access::snapshot_sequence(service) == held_at);
    QThread::msleep(60);
    Access::feed_output(service, QByteArrayLiteral("\r\nthe rest of the redraw"));
    require(Access::rewidth_wait(service) > 0);
    Access::publish_paced_output(service);
    require(Access::snapshot_sequence(service) == held_at);
    // Quiet: the whole redraw is shown once.
    QThread::msleep(140);
    require(Access::rewidth_wait(service) == 0);
    require(!Access::rewidth_active(service));
    Access::publish_paced_output(service);
    require(Access::snapshot_sequence(service) == held_at + 1);
    const auto shown = Access::terminal_snapshot(service);
    require(shown.size.columns == 100 && shown.size.rows == 30);

    // A program that does not redraw at all is not held for long.
    Access::resize(service, {90, 30});
    require(Access::rewidth_active(service) && Access::rewidth_wait(service) > 0);
    QThread::msleep(320);
    require(Access::rewidth_wait(service) == 0 && !Access::rewidth_active(service));
}

void resize_after_terminal_close_is_ignored_during_final_drain() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-drain-resize-XXXXXX")};
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/sh"),
                            .arguments = {QStringLiteral("-c"), QStringLiteral("exit 0")},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    QLocalSocket client;
    client.connectToServer(endpoint);
    require(client.waitForConnected(5000));
    Access::use_client(service, &client);
    require(wait_for([&] { return Access::terminal_closed(service); }));
    Access::resize(service, {100, 30});
    require(Access::client_attached(service));
}

void retired_sockets_evict_in_arrival_order() {
    using Access = lapis::session::AttentionServiceTestAccess;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-retired-XXXXXX")};
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = QStringLiteral("/bin/cat"),
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::terminal};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    std::vector<QLocalSocket*> sockets;
    sockets.reserve(9);
    for (int index = 0; index < 9; ++index) {
        sockets.push_back(new QLocalSocket());
        Access::retire(service, sockets.back());
    }
    const auto retired = Access::retired_order(service);
    require(retired.size() == 8 && retired.front() == sockets[1] && retired.back() == sockets[8]);
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application{argc, argv};
    try {
        notify_only_rejection_names_codex();
        a_shell_lifecycle_word_retires_nothing_in_a_dedicated_session();
        filtered_output_still_records_pty_timing();
        local_codex_turns_arrive_through_notify();
        omp_turns_arrive_through_the_terminal();
        remote_claude_sessions_are_recorded_as_relayed();
        parser_carries_a_split_synchronized_marker();
        adjacent_updates_do_not_hide_a_finished_frame();
        a_first_burst_of_text_settles_before_it_is_shown();
        startup_settling_does_not_block_the_parser();
        a_marker_crossing_the_chunk_boundary_feeds_as_one_unit();
        a_completed_frame_waits_for_the_paced_publication();
        a_completed_frame_waits_for_an_in_flight_snapshot();
        a_split_marker_waits_when_the_client_snapshot_is_in_flight();
        input_backpressure_preserves_attachment();
        width_hold_waits_for_pty_redraw_bytes();
        width_hold_does_not_start_inside_a_synchronized_frame();
        widening_leading_chrome_stays_above_the_cut();
        narrowing_leading_chrome_shifts_the_archive_window();
        width_archive_backpressure_keeps_the_terminal_copy();
        failed_history_preserves_the_terminal_reflow_path();
        bulk_output_parses_fast_at_two_hundred_columns();
        other_harnesses_hold_a_resize_until_the_redraw_is_quiet();
        resize_after_terminal_close_is_ignored_during_final_drain();
        retired_sockets_evict_in_arrival_order();
        std::cout << "attention-service: ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
