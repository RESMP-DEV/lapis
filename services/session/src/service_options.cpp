#include "service_options.hpp"

#include <QString>

#include <stdexcept>

namespace lapis::session {
namespace {
int hex_nibble(char16_t value) {
    if (value >= u'0' && value <= u'9')
        return value - u'0';
    if (value >= u'a' && value <= u'f')
        return value - u'a' + 10;
    if (value >= u'A' && value <= u'F')
        return value - u'A' + 10;
    return -1;
}
QByteArray parse_session_id(const QString& value) {
    QByteArray id;
    if (value.size() != 32)
        throw std::invalid_argument("Session ID must be exactly 32 hexadecimal characters");
    for (qsizetype index = 0; index < value.size(); index += 2) {
        const int high = hex_nibble(value[index].unicode());
        const int low = hex_nibble(value[index + 1].unicode());
        if (high < 0 || low < 0)
            throw std::invalid_argument("Session ID must be exactly 32 hexadecimal characters");
        id.append(static_cast<char>((static_cast<unsigned int>(high) << 4U) |
                                    static_cast<unsigned int>(low)));
    }
    if (id == QByteArray(16, '\0'))
        throw std::invalid_argument("Session ID cannot be zero");
    return id;
}
// The terminal the CLI starts in, COLUMNSxROWS, as the view that will show
// it: no resize just after its first frame.
TerminalSize parse_size(const QString& text) {
    const auto parts = text.split(QLatin1Char('x'));
    bool columns_ok = false;
    bool rows_ok = false;
    const auto columns = parts.value(0).toUShort(&columns_ok);
    const auto rows = parts.value(1).toUShort(&rows_ok);
    if (parts.size() != 2 || !columns_ok || !rows_ok)
        throw std::invalid_argument("Expected --size COLUMNSxROWS");
    return {columns, rows};
}

} // namespace

// Argument parsing follows the service's documented option grammar; the
// dedicated complexity phase owns any split.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
ServiceOptions parse_options(const QStringList& arguments) {
    ServiceOptions options;
    const auto value = [&arguments, &options](const char* usage) {
        if (options.socket + 1 >= arguments.size())
            throw std::invalid_argument(usage);
        return arguments.at(++options.socket);
    };
    for (; options.socket < arguments.size(); ++options.socket) {
        const auto& option = arguments.at(options.socket);
        if (option == QStringLiteral("--session-id")) {
            if (!options.session_id.isEmpty())
                throw std::invalid_argument("Expected one --session-id HEX32");
            options.session_id = parse_session_id(value("Expected one --session-id HEX32"));
        } else if (option == QStringLiteral("--session-epoch")) {
            if (!options.session_epoch.isEmpty())
                throw std::invalid_argument("Expected one --session-epoch HEX32");
            const QString epoch_value = value("Expected one --session-epoch HEX32");
            try {
                options.session_epoch = parse_session_id(epoch_value);
            } catch (const std::invalid_argument&) {
                throw std::invalid_argument(
                    "Session epoch must be exactly 32 hexadecimal characters and nonzero");
            }
        } else if (const auto agent = agent_mode_from_flag(option); agent.has_value()) {
            if (options.agent != AgentMode::terminal)
                throw std::invalid_argument("Expected one agent mode");
            options.agent = *agent;
        } else if (option == QStringLiteral("--size")) {
            if (options.size)
                throw std::invalid_argument("Expected one --size COLUMNSxROWS");
            options.size = parse_size(value("Expected one --size COLUMNSxROWS"));
        } else {
            break;
        }
    }
    return options;
}
} // namespace lapis::session
