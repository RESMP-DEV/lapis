#ifndef LAPIS_SESSION_LAUNCH_SPEC_HPP
#define LAPIS_SESSION_LAUNCH_SPEC_HPP

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <array>
#include <cstdint>
#include <lapis/session/terminal.hpp>
#include <optional>

namespace lapis::session {
// Internal launch contract v1. Arguments are passed literally, never interpreted
// by a shell. Initial geometry is not part of attachment identity.
enum class AgentMode : std::uint8_t { terminal, codex, claude, shell };
struct LaunchSpec {
    QString program;
    QStringList arguments;
    QString directory;
    TerminalSize size{100, 30};
    AgentMode agent{AgentMode::terminal};
};

// The CLI identity of every agent mode: the mode's name, the option a person
// types for it and the flag the session service reads for it. The service
// parses the flags and the desktop passes them. The Python qualification
// script mirrors these flags, so a renamed mode has to be renamed here and in
// that mirror.
struct AgentModeIdentity {
    AgentMode mode;
    const char* name;   // codex, claude, shell or terminal
    const char* option; // the person's option name; empty for a plain terminal
    const char* flag;   // the session service's flag; empty for a plain terminal
};
inline constexpr std::array<AgentModeIdentity, 4> agent_mode_identities{{
    {AgentMode::codex, "codex", "codex", "--codex"},
    {AgentMode::claude, "claude", "claude", "--claude"},
    // A lapis Shell: a login shell in which the CLIs' names run lapis's
    // aliases and report to its service.
    {AgentMode::shell, "shell", "shell", "--shell"},
    {AgentMode::terminal, "terminal", "", ""},
}};

// The mode's name, as the registry and the phone gateway spell it.
[[nodiscard]] QString agent_mode_name(AgentMode mode);
// The option name a person types for one agent mode; empty for a terminal.
[[nodiscard]] QString agent_mode_option(AgentMode mode);
// The flag the session service reads to select one agent mode; empty for a
// plain terminal, which the service runs without a flag.
[[nodiscard]] QString agent_mode_flag(AgentMode mode);
// The agent mode one flag selects; none when the flag names no mode.
[[nodiscard]] std::optional<AgentMode> agent_mode_from_flag(const QString& flag);
// The agent mode one option name selects; none when it names no mode.
[[nodiscard]] std::optional<AgentMode> agent_mode_from_option(const QString& option);

// Resolve the executable and working directory; reject invalid/bounded inputs.
// Throws std::invalid_argument on invalid launch requests.
[[nodiscard]] LaunchSpec validate_launch(LaunchSpec launch);
// The account's configured login shell, used when SHELL is not set in the
// environment. Falls back to /bin/sh only when no account shell can be read.
[[nodiscard]] QString login_shell();
[[nodiscard]] LaunchSpec shell_launch(const QString& directory);
// Call only with a validated launch. 32 bytes, tied to program/argv/cwd, not PID.
[[nodiscard]] QByteArray launch_fingerprint(const LaunchSpec& launch);
} // namespace lapis::session
#endif
