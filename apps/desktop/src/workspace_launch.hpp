#ifndef LAPIS_DESKTOP_WORKSPACE_LAUNCH_HPP
#define LAPIS_DESKTOP_WORKSPACE_LAUNCH_HPP

#include "harness_catalog.hpp"
#include "launch_spec.hpp"

#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVariantList>

#include <optional>
#include <utility>

namespace lapis::desktop {

struct AgentRequest;

// Saved launch bounds shared by remote startup defaults and registry restore.
constexpr qsizetype max_saved_arguments = 64;
constexpr qsizetype max_saved_argument_chars = qsizetype{64} * 1024;

// One CLI's launch arguments, remote command adapters, and saved-launch
// restoration helpers. Workspace owns agent lifecycle; these functions own
// only the stateless translation from its request or saved record to a
// session launch.
[[nodiscard]] QString launch_mode(const AgentRequest& request, const QStringList& configured,
                                  const QString& fallback);
[[nodiscard]] QStringList modeArguments(const QString& harness, const QString& mode);
[[nodiscard]] QStringList effortArguments(const QString& harness, const QString& effort);
[[nodiscard]] QVariantList harnessModes(const QString& harness);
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
