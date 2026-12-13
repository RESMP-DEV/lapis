#include "launch_options.hpp"

#include <QCommandLineParser>

namespace lapis::desktop {

session::AgentMode selected_agent_mode(const QCommandLineParser& parser) {
    for (const auto& identity : session::agent_mode_identities) {
        const auto option = QString::fromUtf8(identity.option);
        if (!option.isEmpty() && parser.isSet(option))
            return identity.mode;
    }
    return session::AgentMode::terminal;
}

} // namespace lapis::desktop
