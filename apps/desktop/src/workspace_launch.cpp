#include "workspace_launch.hpp"

#include "workspace.hpp"

#include "hook_relay.hpp"
#include "terminal_hook_relay.hpp"

#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QStandardPaths>
#include <QUuid>
#include <algorithm>
#include <array>
#include <stdexcept>
#include <utility>

namespace lapis::desktop {
namespace {
static bool directCodexLaunch(const session::LaunchSpec& launch) {
    return QFileInfo(launch.program).fileName() == QLatin1String("codex");
}
// A setting only before `--`; the rest are literal prompt words.
static bool hasCodexSetting(const QStringList& arguments, const char* key) {
    for (qsizetype index = 0; index < arguments.size(); ++index) {
        const auto& argument = arguments.at(index);
        if (argument == QLatin1String("--"))
            break; // Following words are literal prompt data.
        QString setting;
        if ((argument == QLatin1String("-c") || argument == QLatin1String("--config")) &&
            index + 1 < arguments.size())
            setting = arguments.at(++index);
        else if (argument.startsWith(QLatin1String("--config=")))
            setting = argument.sliced(9);
        else if (argument.startsWith(QLatin1String("-c")) && argument.size() > 2)
            setting = argument.sliced(2);
        if (setting.section(QLatin1Char('='), 0, 0).trimmed() == QLatin1String(key))
            return true;
    }
    return false;
}
static bool hasCodexUpdateSetting(const QStringList& arguments) {
    return hasCodexSetting(arguments, "check_for_update_on_startup");
}

// Three approval modes, and the flags each CLI takes for them (checked
// against each CLI's --help, September 24). A CLI is offered only those it
// has: OMP, OpenCode and Antigravity have no Auto, and Kimi and OpenCode no
// Accept edits.
struct ModeFlags {
    const char* harness{};
    const char* mode{};
    std::array<const char*, 4> flags{};
};
constexpr std::array mode_flags{
    // Codex applies edits in the workspace without asking in on-request.
    ModeFlags{"codex", "edits", {"-a", "on-request", "-s", "workspace-write"}},
    ModeFlags{"codex", "auto", {"-a", "never", "-s", "workspace-write"}},
    ModeFlags{"codex", "full", {"--dangerously-bypass-approvals-and-sandbox"}},
    ModeFlags{"claude", "edits", {"--permission-mode", "acceptEdits"}},
    ModeFlags{"claude", "auto", {"--permission-mode", "auto"}},
    ModeFlags{"claude", "full", {"--permission-mode", "bypassPermissions"}},
    ModeFlags{"grok", "edits", {"--permission-mode", "acceptEdits"}},
    ModeFlags{"grok", "auto", {"--permission-mode", "auto"}},
    ModeFlags{"grok", "full", {"--permission-mode", "bypassPermissions"}},
    ModeFlags{"kimi", "auto", {"--yolo"}},
    ModeFlags{"kimi", "full", {"--auto"}},
    ModeFlags{"omp", "edits", {"--approval-mode=write"}},
    ModeFlags{"omp", "full", {"--approval-mode=yolo"}},
    ModeFlags{"opencode", "full", {"--auto"}},
    ModeFlags{"agy", "edits", {"--mode", "accept-edits"}},
    ModeFlags{"agy", "full", {"--dangerously-skip-permissions"}},
};
constexpr std::array<ApprovalModeEntry, 3> kApprovalModes{
    {{"edits", "Accept edits"}, {"auto", "Auto"}, {"full", "Full access"}}};
// Additional accepted spellings beyond the option tokens in mode_flags.
constexpr std::array mode_aliases{
    std::pair{"claude", "--dangerously-skip-permissions"},
    std::pair{"grok", "--dangerously-skip-permissions"},
    std::pair{"codex", "--ask-for-approval"},
    std::pair{"codex", "--sandbox"},
    std::pair{"codex", "--full-auto"},
    std::pair{"codex", "--yolo"},
};
static bool configuredModeOption(const QString& harness, const QString& option) {
    for (const auto& entry : mode_flags) {
        if (harness != QLatin1String(entry.harness))
            continue;
        for (const auto* flag : entry.flags)
            if (flag && flag[0] == '-' &&
                option == QString::fromLatin1(flag).section(QLatin1Char('='), 0, 0))
                return true;
    }
    return std::any_of(mode_aliases.cbegin(), mode_aliases.cend(), [&](const auto& alias) {
        return harness == QLatin1String(alias.first) && option == QLatin1String(alias.second);
    });
}
// One POSIX shell word, whatever it holds.
static QString shellWord(const QString& text) {
    static const QRegularExpression plain(QStringLiteral(R"(^[A-Za-z0-9_./=:@%+,-]+$)"));
    if (plain.match(text).hasMatch())
        return text;
    auto quoted = text;
    quoted.replace(QLatin1Char('\''), QStringLiteral(R"('\'')"));
    return QLatin1Char('\'') + quoted + QLatin1Char('\'');
}
// A folder on another machine; ~ stays that machine's home.
static QString remoteFolder(const QString& directory) {
    if (directory == QStringLiteral("~"))
        return directory;
    if (directory.startsWith(QStringLiteral("~/")))
        return QStringLiteral("~/") + shellWord(directory.mid(2));
    return shellWord(directory);
}
// An ssh host name as ssh config and the phone name it; never an option.
static bool validMachine(const QString& machine) {
    static const QRegularExpression name(QStringLiteral(R"(^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$)"));
    return name.match(machine).hasMatch();
}
// The process pattern a remote Claude Code command stops before starting:
// `p="[-]-(resume|session-id) $s"`, or, once followRemoteConversation moved
// it, `p="[-]-(resume|session-id) ($s|<previous>)"`.
static const QRegularExpression& remoteStopPattern() {
    static const QRegularExpression pattern(QStringLiteral(
        R"re(p="\[-\]-\(resume\|session-id\) (?:\$s|\(\$s\|[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\))")re"));
    return pattern;
}
static QString newConversation() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
// An agent on another machine reports its turns through its own terminal,
// since lapis's hook socket is on this Mac (the session service's
// terminal_hooks.hpp has the sequence format; a local Codex agent's service
// sets up the same relay itself). Its login shell
// makes a nonce that stays in the CLI's environment, prints the sequence that
// binds it, and keeps lapis's relay and its terminal's device in the
// environment too; Claude Code's hooks and Codex's notify program run that
// relay with the machine's python3, which writes each event's bounded
// metadata to that device. Claude Code runs hooks without a controlling
// terminal, so /dev/tty would not reach it (observed with 2.1.290). Nothing is
// written to that machine, and a missing python3 or a failing hook changes
// nothing but the status, which then stays estimated from output.
static bool plain_profile_name(const QString& value) {
    if (value.isEmpty())
        return false;
    for (const auto character : value)
        if ((character < QLatin1Char('0') || character > QLatin1Char('9')) &&
            (character < QLatin1Char('A') || character > QLatin1Char('Z')) &&
            (character < QLatin1Char('a') || character > QLatin1Char('z')) &&
            character != QLatin1Char('_') && character != QLatin1Char('-'))
            return false;
    return true;
}

static QString codex_profile(const QStringList& arguments) {
    QString profile;
    for (qsizetype index = 0; index < arguments.size(); ++index) {
        const auto& argument = arguments.at(index);
        if (argument == QLatin1String("--"))
            break;
        QString selected;
        if ((argument == QLatin1String("-p") || argument == QLatin1String("--profile")) &&
            index + 1 < arguments.size())
            selected = arguments.at(++index);
        else if (argument.startsWith(QLatin1String("--profile=")))
            selected = argument.sliced(10);
        else if (argument.startsWith(QLatin1String("-p")) && argument.size() > 2)
            selected = argument.sliced(argument.at(2) == QLatin1Char('=') ? 3 : 2);
        if (plain_profile_name(selected))
            profile = selected;
    }
    return profile;
}
// Positional contract; callers and tests pin the order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
static QString remoteHookPreamble(const QString& cli, const QString& codex_profile = {}) {
    QString preamble = QStringLiteral(
        R"sh(export LAPIS_HOOK_NONCE="$(od -An -N16 -tx1 /dev/urandom | tr -d ' \n')" )sh"
        R"sh(LAPIS_HOOK_TTY="$(tty)" )sh");
    preamble += QStringLiteral("LAPIS_HOOK_RELAY=%1; ")
                    .arg(shellWord(QString::fromUtf8(session::kTerminalHookRelay)));
    if (cli == QLatin1String("codex"))
        preamble += QStringLiteral("export LAPIS_CODEX_PROFILE=%1; ").arg(shellWord(codex_profile));
    preamble +=
        QStringLiteral(R"sh(printf '\033]7717;lapis-init;%1;%s\007' "$LAPIS_HOOK_NONCE";)sh")
            .arg(cli);
    return preamble;
}
// One past the shell word (plain, or single-quoted as shellWord writes it)
// starting at `start`; the end of the text when it does not close.
static qsizetype shellWordEnd(const QString& text, qsizetype start) {
    if (!text.mid(start).startsWith(QLatin1Char('\''))) {
        const auto space = text.indexOf(QLatin1Char(' '), start);
        return space < 0 ? text.size() : space;
    }
    auto end = start + 1;
    while (end < text.size()) {
        if (text.at(end) != QLatin1Char('\''))
            ++end;
        else if (text.mid(end, 4) == QStringLiteral(R"('\'')"))
            end += 4;
        else
            return end + 1;
    }
    return text.size();
}
// The text of the shell word shellWord wrote.
static QString unquotedWord(QString word) {
    if (!word.startsWith(QLatin1Char('\'')) || word.size() < 2 || !word.endsWith(QLatin1Char('\'')))
        return word;
    word = word.mid(1, word.size() - 2);
    word.replace(QStringLiteral(R"('\'')"), QStringLiteral("'"));
    return word;
}
// The words of a remote login shell's command (`<exports>; <cli> <args>`,
// with a trailing space when the conversation id follows) with that
// preamble, plus the hook settings (Claude Code) or notify program (Codex).
// A command that has them, or whose arguments would conflict, is unchanged.
static QString withRemoteHooks(const QString& words, const QString& harness,
                               const QString& codex_profile = {}) {
    if (words.contains(QStringLiteral("LAPIS_HOOK_NONCE")) ||
        words.contains(QStringLiteral(" -- ")))
        return words;
    if (harness == QLatin1String("claude")) {
        for (const auto* option : {"--settings", "--bare", "--safe-mode"})
            if (words.contains(QLatin1String(option)))
                return words;
        const bool trailing = words.endsWith(QLatin1Char(' '));
        const auto command =
            QStringLiteral(R"(python3 -c "$LAPIS_HOOK_RELAY" claude 2>/dev/null || true)");
        return remoteHookPreamble(harness) + QLatin1Char(' ') +
               (trailing ? words.chopped(1) : words) + QStringLiteral(" --settings ") +
               shellWord(QString::fromUtf8(claude::hook_settings(command))) +
               (trailing ? QStringLiteral(" ") : QString());
    }
    if (harness == QLatin1String("codex")) {
        if (words.contains(QStringLiteral("notify")))
            return words;
        // Codex takes -c before any subcommand: right after its program word.
        const auto end = shellWordEnd(words, 0);
        const auto notify = QStringLiteral(
            R"(notify=["sh","-c","exec python3 -c \"$LAPIS_HOOK_RELAY\" codex \"$1\" 2>/dev/null","lapis"])");
        return remoteHookPreamble(harness, codex_profile) + QLatin1Char(' ') + words.left(end) +
               QStringLiteral(" -c ") + shellWord(notify) + words.mid(end);
    }
    return words;
}
// Options every agent's ssh starts with. Its own connection: one shared
// through the user's ControlMaster ends with the ssh that opened it, so
// closing one agent ended every other session to that machine. Keepalives end
// a connection whose network went away within a minute, so it can reconnect.
// A connect timeout ends an attempt made before the network is up (at login,
// or while switching networks) instead of leaving ssh waiting forever; it
// also bounds a ProxyCommand's banner exchange.
static const QStringList& remoteOptions() {
    static const QStringList options{QStringLiteral("-o"), QStringLiteral("ControlPath=none"),
                                     QStringLiteral("-o"), QStringLiteral("ServerAliveInterval=15"),
                                     QStringLiteral("-o"), QStringLiteral("ServerAliveCountMax=4"),
                                     QStringLiteral("-o"), QStringLiteral("ConnectTimeout=15")};
    return options;
}
} // namespace

QString resumeOption(const QString& harness) {
    const auto* descriptor = find_harness(harness);
    return descriptor ? descriptor->resumeOption : QString();
}
bool managedResumeMatches(const QStringList& arguments, qsizetype index, const QString& option,
                          const QString& identity) {
    return index >= 0 && index + 1 < arguments.size() && arguments.at(index) == option &&
           arguments.at(index + 1) == identity;
}

session::AgentMode launchMode(const HarnessDescriptor& harness) {
    switch (harness.adapter) {
    case HarnessAdapter::codex:
        return session::AgentMode::codex;
    case HarnessAdapter::claude:
        return session::AgentMode::claude;
    case HarnessAdapter::terminal:
        return session::AgentMode::terminal;
    case HarnessAdapter::shell:
        return session::AgentMode::shell;
    }
    return session::AgentMode::terminal;
}
// The CLI an agent mode names, from the catalog: the shared table's name is
// the catalog's id. A plain terminal names no CLI in the catalog, so it keeps
// no harness id.
QString harness_id(session::AgentMode mode) {
    const auto* harness = find_harness(session::agent_mode_name(mode));
    return harness == nullptr ? QString() : harness->id;
}

QStringList modeOptions(const QString& harness) {
    QStringList options;
    for (const auto& entry : mode_flags) {
        if (harness != QLatin1String(entry.harness))
            continue;
        for (const auto* flag : entry.flags)
            if (flag && flag[0] == '-')
                options << QString::fromLatin1(flag).section(QLatin1Char('='), 0, 0);
    }
    for (const auto& alias : mode_aliases)
        if (harness == QLatin1String(alias.first))
            options << QString::fromLatin1(alias.second);
    options.removeDuplicates();
    return options;
}
QStringList modeArguments(const QString& harness, const QString& mode) {
    for (const auto& entry : mode_flags)
        if (harness == QLatin1String(entry.harness) && mode == QLatin1String(entry.mode)) {
            QStringList flags;
            for (const auto* flag : entry.flags)
                if (flag)
                    flags << QString::fromLatin1(flag);
            return flags;
        }
    return {};
}
// A reasoning effort as the CLI takes it; empty for one it cannot take.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
QStringList effortArguments(const QString& harness, const QString& effort) {
    static const QStringList levels{QStringLiteral("low"), QStringLiteral("medium"),
                                    QStringLiteral("high"), QStringLiteral("xhigh"),
                                    QStringLiteral("max")};
    if (!levels.contains(effort))
        return {};
    if (harness == QLatin1String("claude"))
        return {QStringLiteral("--effort"), effort};
    if (harness == QLatin1String("codex"))
        return {QStringLiteral("-c"), QStringLiteral("model_reasoning_effort=") + effort};
    return {};
}
// See workspace_launch.hpp.
QString launch_mode(const AgentRequest& request, const QStringList& configured,
                    const QString& fallback) {
    if (!request.mode.isEmpty())
        return request.mode;
    for (auto argument = configured.cbegin(); argument != configured.cend(); ++argument) {
        if (*argument == QLatin1String("--"))
            break;
        const auto option = argument->section(QLatin1Char('='), 0, 0);
        if (configuredModeOption(request.harness, option))
            return {};
        // A bare option token may take the next argument as its value; that
        // value must not be mistaken for a configured mode option however it
        // is spelled (--label --sandbox, --model -a).
        if (argument->startsWith(QLatin1Char('-')) && !argument->contains(QLatin1Char('=')))
            if (++argument == configured.cend())
                break;
    }
    // Modeless requests may use a supported lower mode, but must not gain
    // more access than the configured preference just because a mode is absent.
    const auto& order = approvalModeTable();
    const QString preferred =
        fallback.isEmpty() ? QString::fromLatin1(default_approval_mode) : fallback;
    const auto found = std::find_if(order.cbegin(), order.cend(), [&](const auto& entry) {
        return preferred == QString::fromLatin1(entry.id);
    });
    const auto at = static_cast<int>(found - order.cbegin());
    if (at == static_cast<int>(order.size()))
        return {};
    for (const int index : {at, at - 1, at - 2})
        if (index >= 0 && index < static_cast<int>(order.size()) &&
            !modeArguments(request.harness,
                           QLatin1String(order[static_cast<std::size_t>(index)].id))
                 .isEmpty())
            return QLatin1String(order[static_cast<std::size_t>(index)].id);
    return {};
}
const std::array<ApprovalModeEntry, 3>& approvalModeTable() { return kApprovalModes; }
QVariantList approvalModeChoices() {
    QVariantList choices;
    for (const auto& entry : kApprovalModes)
        choices.append(QVariantMap{{QStringLiteral("id"), QString::fromLatin1(entry.id)},
                                   {QStringLiteral("label"), QObject::tr(entry.name)}});
    return choices;
}
// What one alias's list of words may hold, as the service reads it (its
// shell_alias.cpp): more, and it would refuse every alias of the shell. The
// whole table of settings may be this large.
constexpr qsizetype max_alias_words = 32;
constexpr qsizetype max_alias_settings_bytes = qsizetype{64} * 1024;
constexpr qsizetype max_alias_word_bytes = 4096;
bool fits_alias(const QStringList& words) {
    return words.size() <= max_alias_words &&
           std::all_of(words.cbegin(), words.cend(), [](const QString& word) {
               return !word.isEmpty() && !word.contains(QChar::Null) &&
                      word.toUtf8().size() <= max_alias_word_bytes;
           });
}
QString alias_settings(const AliasSources& sources) {
    QJsonObject aliases;
    for (const auto& harness : harnesses()) {
        const bool reports = harness.adapter == HarnessAdapter::codex ||
                             harness.adapter == HarnessAdapter::claude ||
                             harness.id == QLatin1String("omp");
        if (!harness.offered || !reports)
            continue;
        auto args = sources.configured.value(harness.id);
        bool dropped = false;
        if (!fits_alias(args)) {
            qWarning() << "A lapis Shell's" << harness.label
                       << "starts without the configured arguments: they do not fit an alias";
            args.clear();
            dropped = true;
        }
        // As a new agent of that CLI would choose it from the words that are
        // left: a mode the dropped words chose goes with them.
        AgentRequest request;
        request.harness = harness.id;
        const auto approval = launch_mode(request, args, sources.fallback_mode);
        auto mode = modeArguments(harness.id, approval);
        // A list that was dropped was the person's policy for this CLI: lapis
        // puts none in its place, so the CLI runs under its own default rather
        // than under a mode the person never chose.
        if (dropped || !fits_alias(mode))
            mode.clear();
        // The adapter a CLI's runs report as is its own name, unless the CLI
        // goes by another.
        const auto hooks = harness.command == harness.id ? QString() : harness.id;
        aliases.insert(
            harness.id,
            QJsonObject{{QStringLiteral("args"), QJsonArray::fromStringList(args)},
                        {QStringLiteral("mode"), QJsonArray::fromStringList(mode)},
                        {QStringLiteral("modeOptions"),
                         QJsonArray::fromStringList(modeOptions(harness.id))},
                        {QStringLiteral("program"), sources.programs.value(harness.id)},
                        {QStringLiteral("hooks"), hooks},
                        {QStringLiteral("overlay"),
                         harness.id == QLatin1String("omp") ? sources.omp_overlay : QString()},
                        {QStringLiteral("nonce"), QString()}});
    }
    // The service reads no more than this much and would refuse every alias
    // beyond: the last CLIs go until what is left fits.
    auto text = QJsonDocument(aliases).toJson(QJsonDocument::Compact);
    // The service writes the table again with a 32-byte nonce in every entry,
    // and its own reader refuses a larger one: that room is left here.
    const auto with_nonces = [&] {
        return text.size() +
               aliases.size() *
                   (QStringLiteral("\",\"nonce\":\"") + QString(32, QChar('0'))).toUtf8().size();
    };
    // The last CLI of the catalog goes first, not whichever a hash holds last.
    QStringList order;
    for (const auto& harness : harnesses())
        if (aliases.contains(harness.id))
            order.append(harness.id);
    while (with_nonces() > max_alias_settings_bytes && !order.isEmpty()) {
        const auto dropped = order.takeLast();
        qWarning() << "A lapis Shell has no alias for" << dropped
                   << ": the settings of its aliases do not fit together";
        aliases.remove(dropped);
        text = QJsonDocument(aliases).toJson(QJsonDocument::Compact);
    }
    return QString::fromUtf8(text);
}
bool validApprovalMode(const QString& mode) {
    return std::any_of(kApprovalModes.cbegin(), kApprovalModes.cend(),
                       [&](const auto& entry) { return mode == QLatin1String(entry.id); });
}
QVariantList harnessModes(const QString& harness) {
    QVariantList modes;
    for (const auto& entry : kApprovalModes)
        if (!modeArguments(harness, QString::fromLatin1(entry.id)).isEmpty())
            modes.append(QVariantMap{{QStringLiteral("id"), QString::fromLatin1(entry.id)},
                                     {QStringLiteral("name"), QObject::tr(entry.name)}});
    return modes;
}
// A conversation id a CLI's resume option takes; never an option itself.
bool validConversation(const QString& id) {
    static const QRegularExpression name(QStringLiteral(R"(^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$)"));
    return name.match(id).hasMatch();
}
// A remote Claude Code agent's conversation, `s=<id>` in the command ssh runs.
const QRegularExpression& remoteConversation() {
    static const QRegularExpression marker(QStringLiteral(
        R"( && s=([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}) && )"));
    return marker;
}
// Points a remote Claude Code command at `conversation`, the session its
// hooks last reported (after /clear or /resume there), so a restart or a
// reconnect resumes the conversation shown rather than the one the agent
// first started with. The process launched for the previous id still carries
// that id in its arguments, so the command keeps stopping it too: one
// conversation never has two writers. False when the command has no `s=`
// marker or `conversation` is not a UUID; the command is then unchanged.
bool followRemoteConversation(QString& command, const QString& conversation) {
    if (QUuid::fromString(conversation).toString(QUuid::WithoutBraces) != conversation ||
        conversation != conversation.toLower())
        return false;
    const auto marker = remoteConversation().match(command);
    if (!marker.hasMatch())
        return false;
    const auto previous = marker.captured(1);
    if (previous == conversation)
        return true;
    // A command saved before the stop pattern existed only has its id moved.
    QString moved = command;
    if (const auto stop = remoteStopPattern().match(command, marker.capturedEnd(0));
        stop.hasMatch())
        moved.replace(stop.capturedStart(0), stop.capturedLength(0),
                      QStringLiteral(R"re(p="[-]-(resume|session-id) ($s|%1)")re").arg(previous));
    moved.replace(marker.capturedStart(1), marker.capturedLength(1), conversation);
    command = std::move(moved);
    return true;
}
// A remote agent's machine and the command ssh runs there:
// `ssh [-o option]... -t <machine> <command>`.
std::optional<std::pair<QString, QString>> remoteCommand(const session::LaunchSpec& launch) {
    if (QFileInfo(launch.program).fileName() != QStringLiteral("ssh"))
        return std::nullopt;
    const auto at = launch.arguments.indexOf(QStringLiteral("-t"));
    if (at < 0 || at + 3 != launch.arguments.size())
        return std::nullopt;
    return std::pair{launch.arguments.at(at + 1), launch.arguments.at(at + 2)};
}
// Retired lapis-managed plans gave a remote command a preamble after its
// `cd <folder> && ` that read a plan credential lapis kept on that machine
// (`{ a=NAME; ...; true; } && `), stopping the shell when it was missing. A
// saved command can still carry one; the next start drops it so the agent
// uses the machine's own sign-in. A running session keeps its launch.
const QRegularExpression& retiredPlanPreamble() {
    static const QRegularExpression preamble(
        QStringLiteral(R"(\{ a=[A-Za-z0-9._-]+; .*?; true; \} && )"));
    return preamble;
}
// The folder a remote command starts in (`cd <folder> && ...`), as text on
// that machine: ~ stays its home. Empty when the command does not start so.
QString remoteCommandFolder(const QString& command) {
    if (!command.startsWith(QStringLiteral("cd ")))
        return {};
    const bool home = command.mid(3, 2) == QStringLiteral("~/");
    const auto start = home ? 5 : 3;
    const auto end = shellWordEnd(command, start);
    if (end < start || command.mid(end, 4) != QStringLiteral(" && "))
        return {};
    const auto word = unquotedWord(command.mid(start, end - start));
    return home ? QStringLiteral("~/") + word : word;
}
// A saved remote Claude Code or Codex agent gains the hooks above when it
// starts again, as it gains connection options: the login shell's command is
// the shell word after `-lic `, single-quoted unless it is one plain word.
void addRemoteHooks(session::LaunchSpec& launch, const QString& harness) {
    const auto remote = remoteCommand(launch);
    if (!remote)
        return;
    const auto& line = remote->second;
    const QString lead = QStringLiteral("-lic ");
    const auto start = line.indexOf(lead) + lead.size();
    if (start < lead.size() || start >= line.size())
        return;
    const auto end = shellWordEnd(line, start);
    const auto word = line.mid(start, end - start);
    const auto words = unquotedWord(word);
    if (shellWord(words) != word)
        return; // not a word shellWord wrote
    const auto profile = harness == QLatin1String("codex")
                             ? codex_profile(words.split(QLatin1Char(' '), Qt::SkipEmptyParts))
                             : QString{};
    const auto hooked = withRemoteHooks(words, harness, profile);
    if (hooked == words)
        return;
    launch.arguments.last() = line.left(start) + shellWord(hooked) + line.mid(end);
}
// The words an agent's CLI starts with: a local agent's arguments, or for a
// remote one the words of the login shell's command (the shell word after
// `-lic `, each word in it as shellWord wrote it). Only read for its model
// and effort options; a word of the hook preamble may come out split.
QStringList launchWords(const session::LaunchSpec& launch) {
    const auto remote = remoteCommand(launch);
    if (!remote)
        return launch.arguments;
    const auto& line = remote->second;
    const QString lead = QStringLiteral("-lic ");
    const auto start = line.indexOf(lead) + lead.size();
    if (start < lead.size() || start >= line.size())
        return {};
    const auto inner = unquotedWord(line.mid(start, shellWordEnd(line, start) - start));
    QStringList words;
    for (qsizetype at = 0; at < inner.size();) {
        if (inner.at(at) == QLatin1Char(' ')) {
            ++at;
            continue;
        }
        const auto end = shellWordEnd(inner, at);
        words << unquotedWord(inner.mid(at, end - at));
        at = end;
    }
    return words;
}
// An agent on another machine: ssh runs the CLI in an interactive login shell
// there, so its PATH matches that machine's terminal. Returns why not, or
// empty with `launch` set.
QString remoteLaunch(const AgentRequest& request, const QString& command, QStringList arguments,
                     std::optional<session::LaunchSpec>& launch) {
    const auto ssh = QStandardPaths::findExecutable(QStringLiteral("ssh"));
    if (ssh.isEmpty())
        return QStringLiteral("ssh is not available on this Mac.");
    if (!validMachine(request.machine))
        return QStringLiteral("Unknown machine name.");
    if (request.program.contains(QChar::Null) || request.program.contains(QLatin1Char('\n')))
        return QStringLiteral("Invalid program path.");
    // A lapis Shell there is that machine's login shell, in the folder: its
    // CLIs have no lapis aliases to run.
    if (const auto* shell = find_harness(request.harness);
        shell && shell->adapter == HarnessAdapter::shell) {
        // Its words go as they would here: the login and interactive flags
        // first, then the configured arguments.
        QString words;
        for (const auto& argument : arguments)
            words += QLatin1Char(' ') + shellWord(argument);
        launch = session::validate_launch(
            {ssh,
             remoteOptions() + QStringList{QStringLiteral("-t"), request.machine,
                                           QStringLiteral("cd %1 && exec \"${SHELL:-/bin/sh}\"%2")
                                               .arg(remoteFolder(request.directory), words)},
             QDir::homePath(),
             {100, 30},
             session::AgentMode::terminal});
        return {};
    }
    // Claude Code keeps one conversation id for the agent's life: the first
    // launch names it with --session-id and every later one (a restart, or a
    // reconnect after the connection dropped) resumes it. A copy still
    // running there on the dropped connection is stopped first, so the
    // conversation never has two writers. The id is written as $s, so no
    // command line but the CLI's own holds it next to the option.
    const bool claude = request.harness == QLatin1String("claude");
    QString conversation;
    if (claude && request.resume.isEmpty())
        conversation = newConversation();
    else if (claude &&
             QUuid::fromString(request.resume).toString(QUuid::WithoutBraces) == request.resume) {
        conversation = request.resume;
        arguments.removeLast(); // agentLaunch's resume pair; $o and $s say it here
        arguments.removeLast();
    }
    QStringList words{shellWord(request.program.isEmpty() ? command : request.program)};
    for (const auto& argument : arguments)
        words << shellWord(argument);
    // Its classic renderer, as for an agent here (see main), unless that
    // machine's login shell chose otherwise.
    if (claude)
        words.prepend(
            QStringLiteral(R"(export CLAUDE_CODE_NO_FLICKER="${CLAUDE_CODE_NO_FLICKER:-0}";)"));
    const QString selected_profile =
        request.harness == QLatin1String("codex") ? codex_profile(arguments) : QString{};
    const auto folder = remoteFolder(request.directory);
    const auto line =
        conversation.isEmpty()
            ? QStringLiteral(R"(cd %1 && exec "${SHELL:-/bin/sh}" -lic %2)")
                  .arg(folder, shellWord(withRemoteHooks(words.join(' '), request.harness,
                                                         selected_profile)))
            : QStringLiteral(
                  R"(cd %1 && s=%2 && p="[-]-(resume|session-id) $s" && o=--session-id && { )"
                  R"(pkill -HUP -f "$p"; n=0; )"
                  R"(while [ $n -lt 20 ] && pgrep -f "$p" >/dev/null; do sleep 0.25; n=$((n+1)); done; )"
                  R"(pgrep -f "$p" >/dev/null && pkill -TERM -f "$p" && sleep 1; )"
                  R"(find "${CLAUDE_CONFIG_DIR:-$HOME/.claude}/projects" -maxdepth 2 -name "$s.jsonl" 2>/dev/null )"
                  R"(| grep -q . && o=--resume; )"
                  R"(exec "${SHELL:-/bin/sh}" -lic %3"$o $s"; })")
                  .arg(folder, conversation,
                       shellWord(withRemoteHooks(words.join(' ') + QLatin1Char(' '),
                                                 request.harness, selected_profile)));
    launch = session::validate_launch(
        {ssh,
         remoteOptions() + QStringList{QStringLiteral("-t"), request.machine, line},
         QDir::homePath(),
         {100, 30},
         session::AgentMode::terminal});
    return {};
}
// A remote agent saved before remoteOptions() gains the ones it lacks.
void addRemoteOptions(session::LaunchSpec& launch) {
    if (!remoteCommand(launch))
        return;
    QStringList missing;
    const auto options_end = launch.arguments.indexOf(QStringLiteral("-t"));
    for (qsizetype at = 0; at < remoteOptions().size(); at += 2) {
        bool present = false;
        for (qsizetype argument = 0; argument + 1 < options_end; ++argument) {
            if (launch.arguments.at(argument) == remoteOptions().at(at) &&
                launch.arguments.at(argument + 1) == remoteOptions().at(at + 1)) {
                present = true;
                break;
            }
        }
        if (!present)
            missing += remoteOptions().mid(at, 2);
    }
    if (launch.arguments.size() + missing.size() > max_saved_arguments) {
        const auto error =
            QStringLiteral("Saved SSH arguments leave no room for lapis connection options. "
                           "Recreate this remote agent.");
        throw std::runtime_error(error.toStdString());
    }
    launch.arguments = missing + launch.arguments;
    return;
}
// Keep restored direct Codex launches beside the catalog used by new ones.
void applyCodexStartupDefault(session::LaunchSpec& launch, int& managed_resume_index) {
    if (!directCodexLaunch(launch) || hasCodexUpdateSetting(launch.arguments))
        return;
    const auto* descriptor = find_harness(QLatin1String("codex"));
    const auto missing = descriptor ? descriptor->defaultArguments() : QStringList();
    if (missing.isEmpty())
        return;
    if (launch.arguments.size() + missing.size() > max_saved_arguments) {
        qWarning() << "Codex startup setting not added: saved argument limit reached";
        return;
    }
    launch.arguments = missing + launch.arguments;
    if (managed_resume_index >= 0)
        managed_resume_index += static_cast<int>(missing.size());
}
} // namespace lapis::desktop
