#include "launch_options.hpp"

#include <QCommandLineParser>

namespace lapis::desktop {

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
