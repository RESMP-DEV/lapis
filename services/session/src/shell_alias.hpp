#ifndef LAPIS_SHELL_ALIAS_HPP
#define LAPIS_SHELL_ALIAS_HPP
#include <QByteArray>
#include <QHash>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>
#include <optional>

namespace lapis::session {
// A lapis Shell agent is a login shell in which `codex`, `claude` and lapis's
// other CLIs name lapis's aliases: links to this binary, on PATH ahead of the
// real programs. Run that way the binary starts the real CLI with lapis's turn
// reporting and tells the agent's session service which CLI is in front, with
// the frames terminal_hooks.hpp documents. The window passes each alias's
// settings in LAPIS_ALIASES to the agent's session service, which adds its
// nonce and keeps the table in the alias folder's private file for the
// aliases to read: one JSON object keyed by CLI name,
//
//   args          the person's configured arguments for that CLI, as a started
//                 agent gets them; added first to every run of it
//   mode          lapis's approval mode as that CLI's flags; added after them
//                 when the typed command is the CLI's interactive screen and
//                 chooses no mode of its own
//   modeOptions   option names (before any =) by which a command chooses one
//   program       the real CLI as lapis resolved it, for a PATH that lacks it
//   hooks         the adapter whose turns a CLI reports (codex, claude, omp):
//                 the key itself, unless a CLI goes by another name (pi)
//   overlay       OMP only: lapis's config overlay, appended to PI_CONFIG_FILES
//   nonce         made by the service; this alias's frames carry it
//
// Nothing here changes a CLI's own configuration.
struct AliasSettings {
    QStringList arguments;
    QStringList mode;
    QStringList mode_options;
    QString program;
    QString overlay;
    QString hooks;
    QString nonce;
    bool operator==(const AliasSettings&) const = default;
};
using AliasTable = QHash<QString, AliasSettings>;

// A CLI name an alias may have: lowercase letters, digits and dashes.
[[nodiscard]] bool valid_alias_name(const QString& name);
// Removes the markers a harness sets for its own children from this process's
// environment, before a CLI lapis starts inherits them.
void clear_child_session_markers();
// LAPIS_ALIASES as read; none for text that is not such an object, within its
// bounds (shell_alias.cpp), so drift is refused rather than guessed.
[[nodiscard]] std::optional<AliasTable> parse_alias_settings(const QString& text);
// The same table as one line of JSON.
[[nodiscard]] QString alias_settings_text(const AliasTable& table);

// What running one alias does with the command typed.
struct AliasPlan {
    // Empty when the CLI cannot be found.
    QString program;
    QStringList arguments;
    QHash<QString, QString> environment;
    // This CLI is the one in front of the shell, and its frames carry `nonce`.
    bool front{};
    QString nonce;
    // This run of the alias: two runs of one CLI in a shell are told apart by
    // it, in the frames and in what its hooks report.
    QString invocation;
    // Lapis's notify program was put in front of the CLI's own.
    bool notify{};
};

// Where the real CLI behind an alias is looked up: the PATH as typed, the
// folder of lapis's links (skipped), and this binary (never the real one).
struct ProgramSearch {
    QString path;
    QString alias_directory;
    QString self;
};

// The settings the config keys a Codex command line sets with -c/--config
// before `--` name.
[[nodiscard]] QStringList codex_config_keys(const QStringList& arguments);
// The profile a Codex command line selects, or empty.
[[nodiscard]] QString codex_profile(const QStringList& arguments);
// The first executable named `cli` on that search, else `fallback` when that
// is an executable file.
[[nodiscard]] QString real_program(const QString& cli, const ProgramSearch& search,
                                   const QString& fallback);
// How `cli` runs when typed as an alias with `arguments`; none when nothing
// aliases that name in `environment`.
[[nodiscard]] std::optional<AliasPlan> plan_alias(const QString& cli, const QStringList& arguments,
                                                  const QProcessEnvironment& environment,
                                                  const QString& self);
// One frame for the service, as terminal_hooks.hpp documents.
[[nodiscard]] QByteArray alias_frame(const QString& nonce, bool started,
                                     const QString& invocation = {}, bool notify = false);
// This binary reached through a link named after a CLI, or started as
// `--lapis-alias CLI ARGS...`: the status that run_alias ends with. Nullopt for
// any other start of the binary.
[[nodiscard]] std::optional<int> alias_invocation(int argc, char** argv);
// Writes `frame` to the agent's terminal device, when `terminal` is one.
// `wait`: an end frame waits a bounded moment for a full terminal to be read,
// as the CLI is gone and nothing else will say so; a start frame does not wait.
[[nodiscard]] bool write_alias_frame(const QString& terminal, const QByteArray& frame,
                                     bool wait = false);

// How lapis starts the login shell of a lapis Shell, asked for with `asked`
// words (`-l -i`), so that it reads the person's own startup files and then
// lapis's env.sh, which puts the aliases first on PATH whatever those did
// with it.
struct ShellStart {
    QStringList arguments; // the words after the shell's program
    QHash<QString, QString> environment;
};
[[nodiscard]] ShellStart shell_start(const QString& program, const QStringList& asked,
                                     const QString& alias_directory);
// Runs the plan: the real CLI in this process's place, this process waiting
// behind it so the service hears when the CLI is gone. Returns the exit
// status to end with.
[[nodiscard]] int run_alias(const QString& cli, const QStringList& arguments,
                            const QProcessEnvironment& environment, const QString& self);

// Makes `directory` (inside lapis's private runtime folder) hold a link named
// after each aliased CLI to `self`, the startup files a lapis Shell reads (see
// shell_alias.cpp) and the zsh folder those refer to. False, with `error`
// saying why, leaves nothing half-made that a shell would read.
[[nodiscard]] bool prepare_alias_directory(const QString& directory, const AliasTable& table,
                                           const QString& self, QString* error);
} // namespace lapis::session
#endif
