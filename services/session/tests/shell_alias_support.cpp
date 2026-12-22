#include "shell_alias_support.hpp"

#include "platform/posix/executable.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <unistd.h>
#include <util.h>

namespace lapis::session::tests {

void require(bool value, std::source_location where) {
    if (!value)
        throw std::runtime_error("shell-alias check failed at line " +
                                 std::to_string(where.line()));
}

QString mode() { return QStringLiteral("--yolo"); }
QString skip() { return QStringLiteral("--dangerously-skip-permissions"); }

Folder::Folder() : temporary(QStringLiteral("/private/tmp/lapis-alias-XXXXXX")) {
    require(temporary.isValid());
    require(QFile::setPermissions(path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
}

QString Folder::file(const QString& name) const { return QDir(path()).filePath(name); }

bool owner_only(const QString& path) {
    const auto permissions = QFile::permissions(path);
    const auto everyones = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
    const auto others = QFile::ReadGroup | QFile::WriteGroup | QFile::ExeGroup | QFile::ReadOther |
                        QFile::WriteOther | QFile::ExeOther;
    return (permissions & everyones) == everyones && !(permissions & others);
}

AliasSettings alias(QStringList mode, QString hooks, QString nonce_value) {
    return AliasSettings{.arguments = {},
                         .mode = std::move(mode),
                         .mode_options = {},
                         .program = QString(),
                         .overlay = QString(),
                         .hooks = std::move(hooks),
                         .nonce = std::move(nonce_value)};
}

void write(const QString& path, const QByteArray& text, bool executable) {
    require(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile out(path);
    require(out.open(QIODevice::WriteOnly | QIODevice::Truncate) && out.write(text) == text.size());
    out.close();
    if (executable)
        require(out.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
}

void write_text(const QString& path, const QString& text) { write(path, text.toUtf8()); }

QByteArray read(const QString& path) {
    QFile in(path);
    require(in.open(QIODevice::ReadOnly));
    return in.readAll();
}

QString stand_in(const QString& directory, const QString& name, const QByteArray& body) {
    const auto path = QDir(directory).filePath(name);
    write(path, "#!/bin/sh\n" + body, true);
    return path;
}

QString settings() {
    return QStringLiteral(
               R"({"codex":{"mode":["--yolo"],"modeOptions":["--full-auto","--yolo","--sandbox","--ask-for-approval"],"nonce":"%1"},)"
               R"("claude":{"mode":["--dangerously-skip-permissions"],"modeOptions":["--permission-mode","--dangerously-skip-permissions"],"nonce":"%1"},)"
               R"("pi":{"args":["--thinking","high"],"hooks":"omp","overlay":"/lapis/omp.js","modeOptions":["--tools"],"nonce":"%1"}})")
        .arg(QLatin1String(nonce));
}

Shell::Shell()
    : self(lapis::session::posix::executable_path()), environment([this] {
          auto built = QProcessEnvironment::systemEnvironment();
          built.insert(QStringLiteral("LAPIS_ALIAS_DIR"), aliases);
          built.insert(QStringLiteral("LAPIS_HOOK_RELAY"), QStringLiteral("print(1)"));
          built.insert(QStringLiteral("PATH"), real.path() + QStringLiteral(":/usr/bin:/bin"));
          return built;
      }()) {
    require(QDir().mkpath(aliases));
    require(QFile::setPermissions(aliases, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
    write(QDir(aliases).filePath(QStringLiteral("aliases.json")), settings().toUtf8());
}

QString Shell::table(const QString& text) {
    const auto folder = runtime.file(QStringLiteral("table-%1").arg(++tables));
    require(QDir().mkpath(folder));
    write(QDir(folder).filePath(QStringLiteral("aliases.json")), text.toUtf8());
    return folder;
}

AliasPlan Shell::plan(const QString& cli, const QStringList& typed,
                      const QProcessEnvironment& in) const {
    auto planned = lapis::session::plan_alias(cli, typed, in, self);
    if (!planned)
        throw std::runtime_error("no alias for " + cli.toStdString());
    return *planned;
}

AliasPlan Shell::plan(const QString& cli, const QStringList& typed) const {
    return plan(cli, typed, environment);
}

bool adds(const AliasPlan& plan, const QString& flag) { return plan.arguments.contains(flag); }

bool typed_last(const AliasPlan& plan, const QStringList& typed) {
    return plan.arguments.size() >= typed.size() && plan.arguments.last(typed.size()) == typed;
}

bool lapis_first(const AliasPlan& plan) {
    return plan.arguments.size() >= 4 && plan.arguments.at(0) == QStringLiteral("-c") &&
           plan.arguments.at(1) == QStringLiteral("check_for_update_on_startup=false") &&
           plan.arguments.at(2) == QStringLiteral("-c") &&
           plan.arguments.at(3).startsWith(QStringLiteral(R"(notify=["sh","-c","exec python3)"));
}

bool brings_notify(const AliasPlan& plan) {
    return std::any_of(plan.arguments.cbegin(), plan.arguments.cend(), [](const auto& word) {
        return word.startsWith(QStringLiteral(R"(notify=["sh")"));
    });
}

bool hook_settings(const AliasPlan& plan) {
    const auto index = plan.arguments.indexOf(QStringLiteral("--settings"));
    if (index < 0 || index + 1 >= plan.arguments.size())
        return false;
    const auto text = plan.arguments.at(index + 1);
    const auto settings = QJsonDocument::fromJson(text.toUtf8());
    // Every hook is lapis's relay, named for Claude Code.
    return settings.isObject() && settings.object().value(QStringLiteral("hooks")).isObject() &&
           text.contains(QStringLiteral(R"(python3 -c \"$LAPIS_HOOK_RELAY\" claude)"));
}

Terminal::Terminal() {
    char buffer[128];
    require(::openpty(&master, &slave, buffer, nullptr, nullptr) == 0);
    name = QString::fromLocal8Bit(buffer);
    require(::fcntl(master, F_SETFL, O_NONBLOCK) == 0);
}

Terminal::~Terminal() {
    if (master >= 0)
        ::close(master);
    if (slave >= 0)
        ::close(slave);
}

QByteArray Terminal::taken() {
    QByteArray bytes;
    QElapsedTimer elapsed;
    elapsed.start();
    while (elapsed.elapsed() < 5000) {
        struct pollfd ready{};
        ready.fd = master;
        ready.events = POLLIN;
        const auto ready_count = ::poll(&ready, 1, 200);
        if (ready_count < 0 && errno == EINTR)
            continue;
        if (ready_count <= 0)
            break;
        char chunk[4096];
        const auto count = ::read(master, chunk, sizeof(chunk));
        if (count <= 0)
            break;
        bytes += QByteArray(chunk, static_cast<qsizetype>(count));
    }
    return bytes;
}

int in_child(const std::function<int()>& work) {
    std::cout.flush();
    std::cerr.flush();
    const pid_t child = ::fork();
    require(child >= 0);
    if (child == 0) {
        ::setsid();
        std::cout.flush();
        ::_exit(work());
    }
    // The child made a group of its own, so the group is what a hung one takes
    // with it: the alias, the CLI it started, and what the CLI started.
    const auto deadline = std::chrono::steady_clock::now() + kChildDeadline;
    int status = 0;
    pid_t ended = 0;
    for (;;) {
        ended = ::waitpid(child, &status, WNOHANG);
        if (ended > 0 || (ended < 0 && errno != EINTR))
            break;
        if (ended < 0)
            continue;
        if (std::chrono::steady_clock::now() >= deadline) {
            static_cast<void>(::kill(-child, SIGKILL));
            static_cast<void>(::kill(child, SIGKILL));
            while (::waitpid(child, &status, 0) < 0 && errno == EINTR) {
            }
            throw std::runtime_error("a process of the test's own did not end in time");
        }
        ::usleep(2000);
    }
    if (ended < 0)
        throw std::runtime_error("the process of the test's own was not waited for (errno " +
                                 std::to_string(errno) + ")");
    return status;
}

QString run_shell(const QString& program, const QStringList& arguments,
                  const QProcessEnvironment& environment, const QString& input) {
    QProcess process;
    process.setProcessEnvironment(environment);
    process.start(program, arguments);
    require(process.waitForStarted(5000));
    process.write(input.toUtf8());
    process.closeWriteChannel();
    if (!process.waitForFinished(20000)) {
        process.kill();
        throw std::runtime_error("the shell did not end");
    }
    require(process.exitStatus() == QProcess::NormalExit && process.exitCode() == 0);
    return QString::fromUtf8(process.readAllStandardOutput());
}
} // namespace lapis::session::tests
