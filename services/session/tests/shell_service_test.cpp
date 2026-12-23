#define LAPIS_SESSION_SERVICE_TEST
// White-box fixture, as attention_service_test.cpp: the test TU compiles the
// service translation unit so the access class below can reach the private
// state of a lapis Shell's service.
// NOLINTNEXTLINE(bugprone-suspicious-include)
#include "session_service.cpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>

#include <functional>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <utility>

namespace lapis::session {
// The service admits this class (attention_service_test.cpp); here it holds
// only what a lapis Shell's test reads.
class AttentionServiceTestAccess final {
  public:
    // The CLI an alias of a lapis Shell has in front; empty for none.
    [[nodiscard]] static const QString& front_cli(const SessionService& service) {
        return service.front_cli_;
    }

    // The attention snapshot the window gets for the state as it is now; none
    // while no attention source exists.
    [[nodiscard]] static std::optional<wire::AttentionSnapshot>
    attention_snapshot(const SessionService& service) {
        const auto* state = service.attention_state();
        if (!state)
            return std::nullopt;
        return service.attention_snapshot(*state);
    }

    [[nodiscard]] static const ResumeRecord& resume(const SessionService& service) {
        return service.resume_;
    }

    // The resume record on disk, as a restart of the service would read it.
    [[nodiscard]] static std::optional<ResumeRecord> resume_record(const SessionService& service) {
        return read_resume_record(service.resume_endpoint_);
    }

    // Whether a Claude Code state exists beside whatever CLI is in front.
    [[nodiscard]] static bool claude_started(const SessionService& service) {
        return service.claude_observer_ != nullptr;
    }

    [[nodiscard]] static TerminalSnapshot terminal_snapshot(SessionService& service) {
        return service.terminal_.snapshot();
    }

    [[nodiscard]] static bool write_pty(SessionService& service, const QByteArray& bytes) {
        return service.pty_.writeBytes(bytes);
    }

    // Bytes the service read from the terminal, as the alias's frame is.
    static void receive(SessionService& service, const QByteArray& output) {
        service.receive_output(output);
    }
};
} // namespace lapis::session

namespace {
using lapis::session::AgentMode;
using lapis::session::LaunchSpec;
using lapis::session::ResumeSource;
using lapis::session::TerminalSnapshot;

void require(bool value, std::source_location where = std::source_location::current()) {
    if (!value)
        throw std::runtime_error("Shell service check failed at line " +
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

QString row_text(const TerminalSnapshot& snapshot, std::size_t row) {
    std::u32string text;
    const std::size_t columns = snapshot.size.columns;
    for (std::size_t column = 0; column < columns; ++column)
        text += snapshot.text(row * columns + column);
    return QString::fromStdU32String(text).trimmed();
}

// A stand-in for Codex's TUI in `directory`.
QString codex_stand_in(const QTemporaryDir& directory, const QByteArray& body) {
    const auto path = directory.filePath(QStringLiteral("codex"));
    QFile script(path);
    require(script.open(QIODevice::WriteOnly) && script.write("#!/bin/sh\n" + body) > 0);
    script.close();
    require(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    return path;
}

// A lapis Shell is a login shell in which the CLIs' names run lapis's aliases
// (shell_alias.hpp). The service binds a nonce per CLI from the settings the
// window passed, and an alias's frames say which CLI is in front; the service
// keeps then the attention state it would for an agent it launched itself, and
// names the CLI in each attention snapshot. When the CLI ends nothing of it
// remains, and nothing a shell prints says a CLI is in front in its place.
// The environment a lapis Shell's service is given, and the process's own
// put back afterwards. Started from inside a CLI that an alias ran, the Shell
// would inherit the marker that makes an alias stand aside: it must not keep it.
auto shell_environment(const QTemporaryDir& directory) {
    const auto previous_path = qgetenv("PATH");
    const auto previous_aliases = qgetenv("LAPIS_ALIASES");
    const auto previous_codex_home = qgetenv("CODEX_HOME");
    const auto previous_active = qgetenv("LAPIS_ALIAS_ACTIVE");
    qputenv("LAPIS_ALIAS_ACTIVE", "1");
    qputenv("PATH", QFile::encodeName(directory.path()) + ":/usr/bin:/bin");
    qputenv("CODEX_HOME", QFile::encodeName(directory.filePath(QStringLiteral("codex-home"))));
    qputenv(
        "LAPIS_ALIASES",
        R"({"codex":{"mode":["--yolo"]},"claude":{"mode":["--dangerously-skip-permissions"]}})");
    return qScopeGuard([previous_path, previous_aliases, previous_codex_home, previous_active] {
        qputenv("PATH", previous_path);
        if (previous_aliases.isNull())
            qunsetenv("LAPIS_ALIASES");
        else
            qputenv("LAPIS_ALIASES", previous_aliases);
        if (previous_codex_home.isNull())
            qunsetenv("CODEX_HOME");
        else
            qputenv("CODEX_HOME", previous_codex_home);
        if (previous_active.isNull())
            qunsetenv("LAPIS_ALIAS_ACTIVE");
        else
            qputenv("LAPIS_ALIAS_ACTIVE", previous_active);
    });
}

// A Shell of the same workspace has a folder of its own, named for its
// endpoint: the two services never write each other's nonces.
void a_second_shell_keeps_its_own_nonces(const QTemporaryDir& directory, const LaunchSpec& launch,
                                         const QString& alias_folder,
                                         const QByteArray& first_nonce) {
    using Access = lapis::session::AttentionServiceTestAccess;
    const auto second_endpoint = lapis::session::posix::prepare_endpoint(
        directory.filePath(QStringLiteral("service-two.sock")));
    // A service reads LAPIS_ALIASES once and unsets it, as each has its own.
    qputenv(
        "LAPIS_ALIASES",
        R"({"codex":{"mode":["--yolo"]},"claude":{"mode":["--dangerously-skip-permissions"]}})");
    SessionService second{second_endpoint, QByteArray(32, '3'), launch, QByteArray(32, '4')};
    require(wait_for([&] { return Access::terminal_snapshot(second).size.rows > 0; }));
    const auto second_folder =
        QDir(QFileInfo(second_endpoint).absolutePath())
            .filePath(QFileInfo(second_endpoint).fileName() + QStringLiteral(".aliases"));
    require(second_folder != alias_folder);
    QFile second_settings(QDir(second_folder).filePath(QStringLiteral("aliases.json")));
    require(second_settings.open(QIODevice::ReadOnly));
    const auto second_nonce = QJsonDocument::fromJson(second_settings.readAll())
                                  .object()
                                  .value(QStringLiteral("codex"))
                                  .toObject()
                                  .value(QStringLiteral("nonce"))
                                  .toString()
                                  .toLatin1();
    require(second_nonce.size() == 32 && second_nonce != first_nonce);
}

void shell_aliases_report_the_cli_in_front() {
    using Access = lapis::session::AttentionServiceTestAccess;
    namespace wire = lapis::session::wire;
    QTemporaryDir directory{QStringLiteral("/private/tmp/lapis-shell-XXXXXX")};
    require(directory.isValid());
    require(QFile::setPermissions(directory.path(),
                                  QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    // A stand-in for the login shell: it runs each line typed, as a shell told
    // to. The real CLIs are in the folder of the test, on PATH behind the
    // folder of lapis's links the service puts first.
    const auto shell = directory.filePath(QStringLiteral("shell"));
    QFile script(shell);
    require(script.open(QIODevice::WriteOnly) &&
            script.write("#!/bin/sh\nstty -echo\n"
                         // The alias settings, with their nonces, reach no environment.
                         "[ -z \"$LAPIS_ALIASES\" ] && echo \"shell ready\" || "
                         "echo \"the settings are in the shell's environment\"\n"
                         "while read -r line; do $line; done\n") > 0);
    script.close();
    require(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    codex_stand_in(directory,
                   R"sh([ "$1" = -c ] && [ "$2" = check_for_update_on_startup=false ] ||
  { echo "stand-in: lapis's words are not first: $*"; exit 3; }
case "$*" in *--yolo*) ;; *) echo "stand-in: no approval mode"; exit 7 ;; esac
[ "$LAPIS_ALIAS_ACTIVE" = 1 ] && [ "$LAPIS_HOOK_TTY" = "$(tty)" ] ||
  { echo "stand-in: $LAPIS_ALIAS_ACTIVE, $LAPIS_HOOK_TTY, $(tty)"; exit 5; }
stty -echo
echo "codex ready $LAPIS_INVOCATION"
while read -r thread; do
  sh -c 'exec python3 -c "$LAPIS_HOOK_RELAY" codex "$1" 2>/dev/null' lapis \
    "{\"type\":\"agent-turn-complete\",\"thread-id\":\"$thread\",\"turn-id\":\"t1\"}"
done
)sh");
    // Claude Code as its hooks report it: a session starts when it does.
    const auto claude = directory.filePath(QStringLiteral("claude"));
    script.setFileName(claude);
    require(
        script.open(QIODevice::WriteOnly) &&
        script.write("#!/bin/sh\n"
                     "[ \"$1\" = --settings ] && [ \"$3\" = --dangerously-skip-permissions ] || "
                     "exit 3\n"
                     "case \"$2\" in *LAPIS_HOOK_RELAY*) ;; *) exit 4 ;; esac\n"
                     "echo '{\"hook_event_name\":\"SessionStart\",\"session_id\":"
                     "\"5e550000-0000-4000-8000-00000000000a\",\"source\":\"startup\"}' | "
                     "python3 -c \"$LAPIS_HOOK_RELAY\" claude 2>/dev/null\n"
                     "echo \"claude ready\"\n"
                     "while read -r line; do :; done\n") > 0);
    script.close();
    require(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    // The thread the stand-in reports is a conversation of its own: its rollout
    // exists, as Codex writes one.
    const QString main_thread = QStringLiteral("019a0000-0000-7000-8000-000000000001");
    const QDir day(directory.filePath(QStringLiteral("codex-home/sessions/2026/11/09")));
    require(QDir().mkpath(day.path()));
    QFile rollout(
        day.filePath(QStringLiteral("rollout-2026-11-09T12-00-00-%1.jsonl").arg(main_thread)));
    require(rollout.open(QIODevice::WriteOnly) &&
            rollout.write(QJsonDocument(QJsonObject{{"type", "session_meta"},
                                                    {"payload", QJsonObject{{"source", "cli"}}}})
                              .toJson(QJsonDocument::Compact) +
                          "\n") > 0);
    rollout.close();
    const auto restore = shell_environment(directory);
    const auto endpoint =
        lapis::session::posix::prepare_endpoint(directory.filePath(QStringLiteral("service.sock")));
    const LaunchSpec launch{.program = shell,
                            .arguments = {},
                            .directory = directory.path(),
                            .size = {80, 24},
                            .agent = AgentMode::shell};
    SessionService service{endpoint, QByteArray(32, '1'), launch, QByteArray(32, '2')};
    const auto screen = [&service] {
        const auto snapshot = Access::terminal_snapshot(service);
        QString text;
        for (std::size_t row = 0; row < snapshot.size.rows; ++row)
            text += row_text(snapshot, row) + QLatin1Char('\n');
        return text;
    };
    const auto frame = [](const char* event, const QByteArray& value) {
        return "\x1b]7717;lapis-event;" + value + ";" +
               QJsonDocument(QJsonObject{{"event", event}, {"type", "lapis-alias"}})
                   .toJson(QJsonDocument::Compact)
                   .toBase64() +
               "\x07";
    };
    require(wait_for([&] { return screen().contains(QStringLiteral("shell ready")); }));
    require(Access::front_cli(service).isEmpty() && !Access::attention_snapshot(service));
    // Printed bytes cannot say a CLI is in front: the nonce is the alias's own.
    Access::receive(service, frame("start", QByteArray(32, 'f')));
    require(Access::front_cli(service).isEmpty());

    require(Access::write_pty(service, "codex\n"));
    // A failed wait says what the terminal shows.
    const auto shows = [&](const QString& text) {
        if (wait_for([&] { return screen().contains(text); }))
            return true;
        std::cerr << "the shell's terminal shows:\n" << screen().toStdString() << '\n';
        return false;
    };
    require(shows(QStringLiteral("codex ready")));
    if (!wait_for([&] { return Access::front_cli(service) == QStringLiteral("codex"); }))
        std::cerr << "the shell's terminal shows:\n" << screen().toStdString() << '\n';
    require(Access::front_cli(service) == QStringLiteral("codex"));
    // The run of the alias in front names itself on start, and its hooks carry it.
    const auto run =
        QRegularExpression(QStringLiteral("codex ready ([0-9a-f]{32})")).match(screen());
    require(run.hasMatch());
    const auto front_inv = run.captured(1).toLatin1();
    const auto run_frame = [](const char* event, const QByteArray& nonce, const QByteArray& inv) {
        return "\x1b]7717;lapis-event;" + nonce + ";" +
               QJsonDocument(QJsonObject{{"event", event},
                                         {"type", "lapis-alias"},
                                         {"inv", QString::fromLatin1(inv)}})
                   .toJson(QJsonDocument::Compact)
                   .toBase64() +
               "\x07";
    };
    const auto started = Access::attention_snapshot(service);
    require(started && started->available && !started->ready &&
            wire::shell_front(started->diagnostic) == std::optional(QStringLiteral("codex")));
    require(Access::write_pty(service, main_thread.toUtf8() + "\n"));
    require(wait_for([&] { return Access::resume(service).session_id == main_thread; }));
    require(Access::resume_record(service).has_value()); // Saved, as a restart reads it
    // A hook of a CLI that is not in front (a process an earlier CLI left
    // running) opens no state beside the front CLI's.
    const auto alias_folder =
        QDir(QFileInfo(endpoint).absolutePath())
            .filePath(QFileInfo(endpoint).fileName() + QStringLiteral(".aliases"));
    const auto nonce_of = [&alias_folder](const QString& cli) {
        QFile settings(QDir(alias_folder).filePath(QStringLiteral("aliases.json")));
        require(settings.open(QIODevice::ReadOnly));
        return QJsonDocument::fromJson(settings.readAll())
            .object()
            .value(cli)
            .toObject()
            .value(QStringLiteral("nonce"))
            .toString()
            .toLatin1();
    };
    require(nonce_of(QStringLiteral("codex")).size() == 32 &&
            nonce_of(QStringLiteral("claude")).size() == 32);
    Access::receive(service, "\x1b]7717;lapis-event;" + nonce_of(QStringLiteral("claude")) + ";" +
                                 QJsonDocument(QJsonObject{{"hook_event_name", "SessionStart"},
                                                           {"session_id",
                                                            "5e550000-0000-4000-8000-00000000000a"},
                                                           {"source", "startup"},
                                                           {"inv", QString::fromLatin1(front_inv)}})
                                     .toJson(QJsonDocument::Compact)
                                     .toBase64() +
                                 "\x07");
    require(!Access::claude_started(service) &&
            Access::front_cli(service) == QStringLiteral("codex"));
    const auto finished = Access::attention_snapshot(service);
    require(finished && finished->ready &&
            finished->activity == lapis::session::attention::Activity::turn_completed &&
            wire::shell_front(finished->diagnostic) == std::optional(QStringLiteral("codex")));
    require(!screen().contains(QStringLiteral("7717")) &&
            !screen().contains(QStringLiteral("lapis-")));

    // An older run of the same CLI ends: the run in front is not ended by
    // it, and what it had is kept.
    Access::receive(service,
                    run_frame("end", nonce_of(QStringLiteral("codex")), QByteArray(32, '0')));
    QThread::msleep(50);
    require(Access::front_cli(service) == QStringLiteral("codex") &&
            Access::attention_snapshot(service));
    // The CLI ends: the shell is in front again, and nothing of it remains.
    require(Access::write_pty(service, QByteArray(1, '\x04')));
    require(wait_for([&] { return Access::front_cli(service).isEmpty(); }));
    require(!Access::attention_snapshot(service) && Access::resume(service).session_id.isEmpty());
    // And its saved conversation is gone too: a restart resumes none of it.
    require(!Access::resume_record(service));
    // A late event of the CLI that is gone is not a turn of anything in front.
    Access::receive(service, "\x1b]7717;lapis-event;" + nonce_of(QStringLiteral("codex")) + ";" +
                                 QJsonDocument(QJsonObject{{"type", "agent-turn-complete"},
                                                           {"thread-id", main_thread},
                                                           {"turn-id", "late"}})
                                     .toJson(QJsonDocument::Compact)
                                     .toBase64() +
                                 "\x07");
    QThread::msleep(50);
    require(!Access::attention_snapshot(service) && !Access::resume_record(service));

    // Another CLI of the same shell, reporting as one on another machine does.
    require(Access::write_pty(service, "claude\n"));
    require(shows(QStringLiteral("claude ready")));
    require(wait_for([&] {
        return Access::resume(service).session_id ==
               QStringLiteral("5e550000-0000-4000-8000-00000000000a");
    }));
    require(Access::resume(service).agent == QStringLiteral("claude") &&
            Access::resume(service).source == ResumeSource::relayed);
    // Its snapshot is ready and says which CLI is in front.
    const auto in_front = [&](const QString& cli) {
        const auto snapshot = Access::attention_snapshot(service);
        return snapshot && snapshot->ready &&
               wire::shell_front(snapshot->diagnostic) == std::optional(cli);
    };
    require(wait_for([&] { return in_front(QStringLiteral("claude")); }));
    require(Access::write_pty(service, QByteArray(1, '\x04')));
    require(wait_for([&] { return Access::front_cli(service).isEmpty(); }));
    require(!Access::attention_snapshot(service));
    a_second_shell_keeps_its_own_nonces(directory, launch, alias_folder,
                                        nonce_of(QStringLiteral("codex")));
}

} // namespace

int main(int argc, char** argv) {
    // The aliases of a lapis Shell are links to this binary, which stands in
    // for the service's: reached through one, it runs that CLI.
    if (const auto status = lapis::session::alias_invocation(argc, argv))
        return *status;
    QCoreApplication application{argc, argv};
    try {
        shell_aliases_report_the_cli_in_front();
        std::cout << "shell-service: ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
