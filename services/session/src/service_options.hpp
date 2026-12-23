#ifndef LAPIS_SESSION_SERVICE_OPTIONS_HPP
#define LAPIS_SESSION_SERVICE_OPTIONS_HPP
#include <lapis/session/launch_spec.hpp>
#include <lapis/session/terminal.hpp>

#include <QByteArray>
#include <QStringList>

#include <optional>

namespace lapis::session {
// The options the session service's command line takes before SOCKET DIRECTORY
// PROGRAM [ARG ...].
struct ServiceOptions {
    QByteArray session_id;
    QByteArray session_epoch;
    AgentMode agent{AgentMode::terminal};
    std::optional<TerminalSize> size;
    qsizetype socket{1};
};

// The options before the socket path; `socket` is left at the first argument
// that is none. A malformed one throws std::invalid_argument naming the usage.
[[nodiscard]] ServiceOptions parse_options(const QStringList& arguments);
} // namespace lapis::session
#endif
