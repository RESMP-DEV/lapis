#ifndef LAPIS_SESSION_SHELL_ALIAS_SUPPORT_HPP
#define LAPIS_SESSION_SHELL_ALIAS_SUPPORT_HPP
// What the tests of a lapis Shell's aliases share (shell_alias.hpp): the
// settings as the window writes them, the folders and the stand-in CLIs of a
// Shell, a pseudo-terminal, and a process of the test's own to say how work
// ended. None of it is part of the service.
#include "shell_alias.hpp"

#include <QByteArray>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>
#include <chrono>
#include <functional>
#include <optional>
#include <source_location>
#include <stdexcept>

namespace lapis::session::tests {

// The nonce the tests' settings give each CLI.
inline constexpr char nonce[] = "0123456789abcdef0123456789abcdef";
// How long a process of the test's own may take before it is ended.
inline constexpr std::chrono::seconds kChildDeadline{10};

// Fails the test where `value` is false, naming the line that asked.
void require(bool value, std::source_location where = std::source_location::current());

// The approval mode the tests' settings give Codex, and Claude Code.
QString mode();
QString skip();

// The value of `optional`, for a test that has just said it is there.
template <typename T> [[nodiscard]] T& present(std::optional<T>& optional) {
    if (!optional)
        throw std::runtime_error("a value the test expected is missing");
    return *optional;
}

// A folder only its owner can read, as lapis's runtime folder is.
struct Folder {
    QTemporaryDir temporary;
    Folder();
    [[nodiscard]] QString path() const { return temporary.path(); }
    [[nodiscard]] QString file(const QString& name) const;
};

// Whether only the owner can read, write and enter the folder.
[[nodiscard]] bool owner_only(const QString& path);

AliasSettings alias(QStringList mode = {}, QString hooks = {}, QString nonce_value = {});

void write(const QString& path, const QByteArray& text, bool executable = false);
void write_text(const QString& path, const QString& text);
[[nodiscard]] QByteArray read(const QString& path);

// A stand-in for a CLI: an executable script.
QString stand_in(const QString& directory, const QString& name, const QByteArray& body);

// The window's settings, as the desktop writes them for the three CLIs.
QString settings();

// The environment a lapis Shell's alias runs in: the real CLI is on PATH in a
// folder of its own, behind the folder of lapis's links.
struct Shell {
    Folder runtime;
    Folder real;
    QString aliases = runtime.file(QStringLiteral("aliases"));
    QString self;
    QProcessEnvironment environment;
    int tables = 0;
    // The service writes the settings into the alias folder and into no
    // environment (never `LAPIS_ALIASES`, which nothing may inherit); the
    // tests stand in for it, and make the alias folder private as the
    // service's is.
    Shell();
    // A folder holding another table of settings, for a shell whose differ.
    [[nodiscard]] QString table(const QString& text);
    // The plan for `typed`; the test fails where there is none.
    [[nodiscard]] AliasPlan plan(const QString& cli, const QStringList& typed,
                                 const QProcessEnvironment& in) const;
    [[nodiscard]] AliasPlan plan(const QString& cli, const QStringList& typed) const;
};

bool adds(const AliasPlan& plan, const QString& flag);
// The typed words end the command, after everything lapis added.
bool typed_last(const AliasPlan& plan, const QStringList& typed);
// lapis's Codex words come first: its update prompt off, then its notify
// program.
bool lapis_first(const AliasPlan& plan);
bool brings_notify(const AliasPlan& plan);
// lapis's Claude Code words name hooks that report through the terminal.
bool hook_settings(const AliasPlan& plan);

// A pseudo-terminal of the test's, as the service's.
struct Terminal {
    int master{-1};
    int slave{-1};
    QString name;
    Terminal();
    ~Terminal();
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;
    // What reached the terminal, until it is quiet for a moment.
    [[nodiscard]] QByteArray taken();
};

// What `work` ends with, said in a process of the test's own: the CLI may send
// signals, or end by one. A process that outlives `kChildDeadline` is ended
// with all it started, and the test fails instead of waiting for it.
int in_child(const std::function<int()>& work);

// What a shell printed, for the lines typed into it.
QString run_shell(const QString& program, const QStringList& arguments,
                  const QProcessEnvironment& environment, const QString& input);
} // namespace lapis::session::tests
#endif // LAPIS_SESSION_SHELL_ALIAS_SUPPORT_HPP
