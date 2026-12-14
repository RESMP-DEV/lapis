#include "launch_options.hpp"

#include <QCommandLineParser>

namespace lapis::desktop {

void add_options(QCommandLineParser& parser) {
    parser.addHelpOption();
    parser.addOption({QStringLiteral("development-shell"),
                      QStringLiteral("Enable an explicit terminal qualification session")});
    parser.addOption(
        {session::agent_mode_option(session::AgentMode::codex),
         QStringLiteral("Use managed Codex attention (requires an explicit Codex executable)")});
    parser.addOption({session::agent_mode_option(session::AgentMode::claude),
                      QStringLiteral("Use Claude Code hook attention (requires an explicit "
                                     "Claude executable)")});
    parser.addOption({session::agent_mode_option(session::AgentMode::shell),
                      QStringLiteral("Start a lapis Shell: typing a CLI's name in it runs lapis's "
                                     "alias of that CLI (requires an explicit shell executable)")});
    parser.addOption({QStringLiteral("restore-agents"),
                      QStringLiteral("Without a window, restart agents whose services are gone "
                                     "(after a reboot), wait until they answer, and exit.")});
    parser.addOption({QStringLiteral("serve"),
                      QStringLiteral("Without a window, host the workspace for the phone (after "
                                     "--restore-agents, if given) until a lapis window opens.")});
    parser.addOption({QStringLiteral("registry"),
                      QStringLiteral("Workspace registry for --restore-agents or --serve (tests)."),
                      QStringLiteral("path")});
    parser.addOption({QStringLiteral("new-session"),
                      QStringLiteral("Explicitly start a new session on an unused endpoint")});
    parser.addOption({QStringLiteral("discover"),
                      QStringLiteral("Explicitly discover and remember an existing session")});
    parser.addOption({QStringLiteral("no-harness-updates"),
                      QStringLiteral("Do not run a supported CLI update before a new session")});
    parser.addOption({QStringLiteral("socket"),
                      QStringLiteral("Session service socket path (required for explicit launch)"),
                      QStringLiteral("path")});
    parser.addOption({QStringLiteral("cwd"),
                      QStringLiteral("Working directory for the live terminal"),
                      QStringLiteral("directory")});
    parser.addOption({QStringLiteral("ui-preview"),
                      QStringLiteral("Isolated UI fixture; never connects to a shell")});
    parser.addOption({QStringLiteral("qml"),
                      QStringLiteral("Development QML source (requires --ui-preview)"),
                      QStringLiteral("path")});
    parser.addOption(
        {QStringLiteral("compact"), QStringLiteral("Open at the minimum review size")});
    parser.addOption({QStringLiteral("screen"),
                      QStringLiteral("Open on the QScreen whose name contains this text, "
                                     "for example built-in or ultrawide "
                                     "(defaults to LAPIS_SCREEN when unset)"),
                      QStringLiteral("name")});
    parser.addOption({QStringLiteral("reduced-motion"),
                      QStringLiteral("Preview steady attention markers without motion")});
    parser.addOption({QStringLiteral("scenario"),
                      QStringLiteral("Preview scenario: none, arrival or two"),
                      QStringLiteral("name"), QStringLiteral("none")});
    parser.addOption({QStringLiteral("capture"),
                      QStringLiteral("Capture a rendered window and exit"),
                      QStringLiteral("path")});
    parser.addOption({QStringLiteral("capture-delay"),
                      QStringLiteral("Milliseconds after first rendered frame/scenario"),
                      QStringLiteral("ms"), QStringLiteral("2000")});
    parser.addOption({QStringLiteral("trace"),
                      QStringLiteral("Write bounded frame observations with --capture"),
                      QStringLiteral("path")});
    parser.addOption(
        {QStringLiteral("smoke-input"),
         QStringLiteral("Send a test command to the live shell (never allowed in UI preview)")});
    parser.addPositionalArgument(
        QStringLiteral("folder"),
        QStringLiteral("The folder to open an agent in, before --; a program and its literal "
                       "arguments after --"),
        QStringLiteral("[FOLDER] [-- PROGRAM ARG...]"));
}

QStringList asked_agent_flags(const QCommandLineParser& parser) {
    QStringList flags;
    for (const auto& identity : session::agent_mode_identities) {
        const auto option = QString::fromUtf8(identity.option);
        if (!option.isEmpty() && parser.isSet(option))
            flags << QString::fromUtf8(identity.flag);
    }
    return flags;
}

QStringList agent_mode_flags() {
    QStringList flags;
    for (const auto& identity : session::agent_mode_identities)
        if (const auto flag = QString::fromUtf8(identity.flag); !flag.isEmpty())
            flags << flag;
    return flags;
}

session::AgentMode selected_agent_mode(const QCommandLineParser& parser) {
    for (const auto& identity : session::agent_mode_identities) {
        const auto option = QString::fromUtf8(identity.option);
        if (!option.isEmpty() && parser.isSet(option))
            return identity.mode;
    }
    return session::AgentMode::terminal;
}

} // namespace lapis::desktop
