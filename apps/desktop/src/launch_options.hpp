#ifndef LAPIS_DESKTOP_LAUNCH_OPTIONS_HPP
#define LAPIS_DESKTOP_LAUNCH_OPTIONS_HPP

// The desktop's command line: its options, and how it names an agent mode.
// The modes, their options and their flags are the session's shared table
// (launch_spec.hpp): the desktop's options and the session service's flags
// are the same names.

#include <lapis/session/launch_spec.hpp>

#include <QStringList>

class QCommandLineParser;

namespace lapis::desktop {

// Every option lapis reads, with the help and the positional arguments.
void add_options(QCommandLineParser& parser);

// The agent modes asked for by their options, as their flags, in the table's
// order.
[[nodiscard]] QStringList asked_agent_flags(const QCommandLineParser& parser);

// Every flag an agent mode is asked by, in the table's order.
[[nodiscard]] QStringList agent_mode_flags();

// The agent mode the person asked for; the plain terminal when none is.
[[nodiscard]] session::AgentMode selected_agent_mode(const QCommandLineParser& parser);

} // namespace lapis::desktop
#endif
