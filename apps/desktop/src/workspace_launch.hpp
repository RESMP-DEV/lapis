#ifndef LAPIS_DESKTOP_WORKSPACE_LAUNCH_HPP
#define LAPIS_DESKTOP_WORKSPACE_LAUNCH_HPP

#include "agent_request.hpp"
#include "harness_catalog.hpp"
#include "launch_spec.hpp"

#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVariantList>

#include <array>
#include <optional>
#include <string_view>
#include <utility>

namespace lapis::desktop {

// One approval mode and the label its pickers show.
struct ApprovalModeEntry {
    const char* id;
    const char* name;
};
// The mode an unspecified request starts with, before a CLI's own support.
constexpr std::string_view default_approval_mode{"full"};

// Saved launch bounds shared by remote startup defaults and registry restore.
constexpr qsizetype max_saved_arguments = 64;
constexpr qsizetype max_saved_argument_chars = qsizetype{64} * 1024;

// The approval modes, least permissive to most. QML reads
// approvalModeChoices() and Workspace::defaultApprovalMode, and config reads
// validApprovalMode(), so they need no separate mode list.
[[nodiscard]] const std::array<ApprovalModeEntry, 3>& approvalModeTable();
[[nodiscard]] QVariantList approvalModeChoices();
[[nodiscard]] bool validApprovalMode(const QString& mode);

// One CLI's launch arguments, remote command adapters, and saved-launch
// restoration helpers. Workspace owns agent lifecycle; these functions own
// only the stateless translation from its request or saved record to a
// session launch.
[[nodiscard]] QString launch_mode(const AgentRequest& request, const QStringList& configured,
                                  const QString& fallback);
[[nodiscard]] QStringList modeArguments(const QString& harness, const QString& mode);
// Every option by which a command typed for that CLI chooses its own approval
// mode; a lapis Shell's alias adds none beside them.
[[nodiscard]] QStringList modeOptions(const QString& harness);
[[nodiscard]] QStringList effortArguments(const QString& harness, const QString& effort);
[[nodiscard]] QVariantList harnessModes(const QString& harness);

// What a lapis Shell's aliases are made of: the settings its service receives
// (LAPIS_ALIASES, the session service's shell_alias.hpp) name, for each CLI
// lapis can report, the words lapis starts an agent of that CLI with and the
// program as this Mac has it.
struct AliasSources {
    // Each CLI's installed program, when found.
    QHash<QString, QString> programs;
    // The person's configured arguments for each CLI.
    QHash<QString, QStringList> configured;
    // The approval mode an unspecified new agent starts with.
    QString fallback_mode;
    // OMP's config overlay, when lapis wrote one.
    QString omp_overlay;
};

// The turn extension lapis's OMP overlay loads, as it is written to disk: it
// names the run of the alias its events belong to, which the service checks.
[[nodiscard]] QByteArray omp_turns_extension();
// One line of JSON for LAPIS_ALIASES. A typed `codex` then starts as a new
// Codex agent would, without a model, an effort or a conversation: the
// person's configured words, then the approval mode, and only when the typed
// command is the CLI's own screen and names no mode.
[[nodiscard]] QString alias_settings(const AliasSources& sources);
[[nodiscard]] session::AgentMode launchMode(const HarnessDescriptor& harness);
[[nodiscard]] QString harness_id(session::AgentMode mode);
[[nodiscard]] QString resumeOption(const QString& harness);
[[nodiscard]] bool managedResumeMatches(const QStringList& arguments, qsizetype index,
                                        const QString& option, const QString& identity);
[[nodiscard]] bool validConversation(const QString& id);
[[nodiscard]] const QRegularExpression& remoteConversation();
bool followRemoteConversation(QString& command, const QString& conversation);
[[nodiscard]] std::optional<std::pair<QString, QString>>
remoteCommand(const session::LaunchSpec& launch);
[[nodiscard]] const QRegularExpression& retiredPlanPreamble();
[[nodiscard]] QString remoteCommandFolder(const QString& command);
void addRemoteHooks(session::LaunchSpec& launch, const QString& harness);
[[nodiscard]] QStringList launchWords(const session::LaunchSpec& launch);
void addRemoteOptions(session::LaunchSpec& launch);
void applyCodexStartupDefault(session::LaunchSpec& launch, int& managed_resume_index);
[[nodiscard]] QString remoteLaunch(const AgentRequest& request, const QString& command,
                                   QStringList arguments,
                                   std::optional<session::LaunchSpec>& launch);

} // namespace lapis::desktop
#endif
