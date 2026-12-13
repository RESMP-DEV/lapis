// What a lapis Shell starts with, here and on another machine, and what the
// window shows for it: its words, the settings its aliases are made from for
// an agent the window starts without the new-agent form, and the mark of the
// CLI its alias has in front.
#include "shell_alias.hpp"
#include "workspace.hpp"
#include "workspace_launch.hpp"
#include "workspace_test_support.hpp"

#include <QColor>
#include <QDir>
#include <QFileInfo>
#include <QTemporaryDir>

#include <exception>
#include <iostream>
#include <optional>
#include <stdexcept>

using lapis::desktop::Agent;
using lapis::desktop::AgentRequest;
using lapis::desktop::Workspace;
using lapis::desktop::WorkspaceMode;
using lapis::desktop::WorkspaceOptions;
using lapis::desktop::tests::require;

namespace {

// The value of `optional`, for a test that has just said it is there.
template <typename T>
[[nodiscard]] const T& present(const std::optional<T>& optional, const char* message) {
    if (!optional)
        throw std::runtime_error(message);
    return *optional;
}

// A Shell on another machine starts with its words as here: the login and
// interactive flags, then the configured arguments, each one shell word.
void a_remote_shell_takes_its_configured_words() {
    AgentRequest request;
    request.harness = QStringLiteral("shell");
    request.machine = QStringLiteral("box");
    request.directory = QStringLiteral("~/work space");
    std::optional<lapis::session::LaunchSpec> launch;
    const auto refusal = lapis::desktop::remoteLaunch(
        request, QString(),
        {QStringLiteral("-l"), QStringLiteral("-i"), QStringLiteral("--rcfile"),
         QStringLiteral("/the/other.rc"), QStringLiteral("--"), QStringLiteral("two words")},
        launch);
    require(refusal.isEmpty(), "a Shell on another machine launches");
    require(present(launch, "a Shell on another machine has a launch").arguments.last() ==
                QStringLiteral("cd ~/'work space' && exec \"${SHELL:-/bin/sh}\" -l -i --rcfile "
                               "/the/other.rc -- 'two words'"),
            "the remote Shell is asked for the login and interactive flags, then the configured "
            "arguments");
}

// An agent the window starts without the new-agent form (an explicit `--shell`
// launch, one restored at startup) has the configured words in its aliases
// too; and before it has a private folder it writes nothing into the folder
// lapis was started from.
void a_shell_the_window_starts_itself_knows_the_configured_words() {
    QTemporaryDir directory(QStringLiteral("/tmp/lapis-shell-launch-XXXXXX"));
    require(directory.isValid(), "the folder of an explicit Shell launch");
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    WorkspaceOptions options;
    options.endpoint = root.filePath(QStringLiteral("agent.sock"));
    options.launch = lapis::session::LaunchSpec{QStringLiteral("/usr/bin/true"),
                                                {},
                                                root.path(),
                                                {80, 24},
                                                lapis::session::AgentMode::shell};
    options.mode = lapis::session::wire::AttachMode::create;
    options.harnessArguments = {
        {QStringLiteral("codex"), {QStringLiteral("-p"), QStringLiteral("work")}},
        {QStringLiteral("shell"), {QStringLiteral("--rcfile"), QStringLiteral("/the/other.rc")}}};
    options.agentDefaults.mode = QStringLiteral("edits");
    const auto written = [] {
        return QDir().entryList({QStringLiteral("omp-lapis*")}, QDir::Files | QDir::Hidden);
    };
    const auto before = written();
    {
        Workspace workspace(WorkspaceMode::live, options);
        const auto* agent = workspace.focusedAgent();
        require(agent != nullptr && agent->harnessId() == QStringLiteral("shell"),
                "an explicit Shell launch is the Shell agent");
        const auto table = lapis::session::parse_alias_settings(
            agent->serviceEnvironment().value(QStringLiteral("LAPIS_ALIASES")));
        const auto& settings = present(table, "the service's parser accepts the aliases of a "
                                              "Shell started before the window");
        const auto& codex = settings.value(QStringLiteral("codex"));
        require(codex.arguments == QStringList({QStringLiteral("-p"), QStringLiteral("work")}),
                "the configured words reach a Shell the window starts itself");
        require(codex.mode == lapis::desktop::modeArguments(QStringLiteral("codex"),
                                                            QStringLiteral("edits")) &&
                    !codex.mode.isEmpty(),
                "and the configured approval mode, not the built-in one");
        require(settings.value(QStringLiteral("omp")).overlay.isEmpty(),
                "no OMP overlay is named before there is a private folder");
    }
    require(written() == before, "nothing was written into the folder lapis was started from");
}

// A lapis Shell's mark is the CLI its alias has in front, a CLI lapis knows,
// read from the first line of each snapshot. A line that names none, or none
// lapis knows, leaves the shell's own mark; setting the same harness again
// keeps the CLI in front, and another harness has none.
void the_mark_follows_the_cli_in_front() {
    namespace wire = lapis::session::wire;
    Agent agent(QStringLiteral("shell"), QString(), QString(), QColor(), "");
    agent.setHarnessId(QStringLiteral("shell"));
    agent.setFrontHarness(QStringLiteral("codex"));
    require(agent.markHarness() == QStringLiteral("codex"), "the mark is the CLI in front");
    agent.setHarnessId(QStringLiteral("shell"));
    require(agent.frontHarness() == QStringLiteral("codex"),
            "setting the same harness again keeps the CLI in front");
    agent.setHarnessId(QStringLiteral("codex"));
    require(agent.frontHarness().isEmpty() && agent.markHarness() == QStringLiteral("codex"),
            "another harness has no CLI in front");
    agent.setHarnessId(QStringLiteral("shell"));

    wire::AttentionSnapshot snapshot;
    for (const auto& [front, expected] : std::initializer_list<std::pair<QString, QString>>{
             {QStringLiteral("codex"), QStringLiteral("codex")},
             {QStringLiteral("no-such-cli"), QString()},
             {QString(), QString()},
             {QStringLiteral("claude"), QStringLiteral("claude")}}) {
        snapshot.diagnostic = wire::shell_diagnostic(front, QStringLiteral("a diagnostic"));
        agent.applyAttention(snapshot);
        require(agent.frontHarness() == expected &&
                    agent.markHarness() ==
                        (expected.isEmpty() ? QStringLiteral("shell") : expected),
                "the mark follows the CLI in front, and returns to the shell's");
    }
    // No line of the Shell's at all.
    snapshot.diagnostic = QStringLiteral("a diagnostic of another kind");
    agent.applyAttention(snapshot);
    require(agent.frontHarness().isEmpty(), "a snapshot without the line leaves no CLI in front");
    // Another agent's diagnostic is not read as one.
    Agent other(QStringLiteral("agent"), QString(), QString(), QColor(), "");
    other.setHarnessId(QStringLiteral("codex"));
    snapshot.diagnostic = wire::shell_diagnostic(QStringLiteral("claude"), QString());
    other.applyAttention(snapshot);
    require(other.frontHarness().isEmpty() && other.markHarness() == QStringLiteral("codex"),
            "a line of the Shell's is not read for another agent");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    try {
        a_remote_shell_takes_its_configured_words();
        a_shell_the_window_starts_itself_knows_the_configured_words();
        the_mark_follows_the_cli_in_front();
    } catch (const std::exception& error) {
        std::cerr << "shell_launch_test: " << error.what() << '\n';
        return 1;
    }
    std::cout << "shell_launch_test: all cases passed\n";
    return 0;
}
