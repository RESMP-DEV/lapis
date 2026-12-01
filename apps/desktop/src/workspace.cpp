#include "workspace.hpp"
#include "agent_checkpoint.hpp"
#include "app_paths.hpp"
#include "category_colors.hpp"
#include "conversation_index.hpp"
#include "conversation_owner.hpp"
#include "harness_catalog.hpp"
#include "hook_relay.hpp"
#include "live_connection.hpp"
#include "platform/posix/local_endpoint.hpp"
#include "platform/posix/private_file.hpp"
#include "platform/updater_process.hpp"
#include "terminal_hook_relay.hpp"
#include "terminals.hpp"
#include "transcript.hpp"
#include "workspace_control.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QNetworkInformation>
#include <QPointer>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <array>
#include <chrono>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>

namespace lapis::desktop {
namespace {
// Writes `content` to `path` atomically and owner-only.
bool update_private_file(const QString& path, const QByteArray& content) {
    QString error;
    if (!session::posix::write_private_file(path, content, &error)) {
        qWarning().noquote() << "lapis cannot write" << error;
        return false;
    }
    return true;
}
// OMP has no hook socket or observer, so its turns are reported by an
// extension the overlay below loads. It prints the terminal sequences of the
// session service's terminal_hooks.hpp with the nonce lapis puts in OMP's
// environment, from the top-level agent only (OMP rebinds extensions to every
// subagent). OMP does not expose an agent identity in ExtensionContext, but
// its top-level TUI runner is mode "tui" while rebound subagent runners stay
// in the default print mode. Without the nonce, as in an OMP lapis did not
// start, it prints nothing. Frames carry the event name and OMP's session id,
// never text.
constexpr char kOmpTurnsExtension[] =
    R"ts(// Written by lapis: report this OMP agent's turns to lapis.
const nonce = process.env.LAPIS_HOOK_NONCE ?? "";
let bound = false;
function send(event: Record<string, string>) {
  const body = Buffer.from(JSON.stringify(event)).toString("base64");
  process.stdout.write(`\x1b]7717;lapis-event;${nonce};${body}\x07`);
}
export default function lapisTurns(api: any) {
  if (!/^[0-9a-f]{32}$/.test(nonce)) return;
  const main = (ctx: any) => ctx?.mode === "tui";
  const report = (type: string) => (_event: unknown, ctx: any) => {
    if (!main(ctx)) return;
    if (!bound) {
      process.stdout.write(`\x1b]7717;lapis-init;omp;${nonce}\x07`);
      bound = true;
    }
    const session = ctx?.sessionManager?.getSessionId?.();
    send(typeof session === "string" && session ? { type, session_id: session } : { type });
  };
  api.on("session_start", report("session_start"));
  api.on("session_switch", report("session_switch"));
  api.on("agent_end", report("agent_end"));
}
)ts";
// lapis's OMP config overlay (PI_CONFIG_FILES). OMP's main UI is inline, and
// its default `tui.resizeScrollback` rebuild erases the scrollback and replays
// the whole transcript on every settled resize; lapis shows that as the
// conversation scrolling past, so the overlay keeps the repaint to the
// viewport. It also loads the turn extension above.
QString omp_overlay(const QString& directory) {
    if (directory.isEmpty())
        return {};
    const QDir root(directory);
    const auto extension = root.filePath(QStringLiteral("omp-lapis-turns.ts"));
    if (!update_private_file(extension, QByteArray(kOmpTurnsExtension)))
        return {};
    const auto path = root.filePath(QStringLiteral("omp-lapis.yml"));
    const QByteArray content =
        "# Written by lapis: keep an inline OMP transcript in place when the\n"
        "# terminal resizes; the default rebuild erases and replays every row.\n"
        "tui:\n  resizeScrollback: preserve\n"
        "# Report this agent's turns to lapis.\n"
        "extensions:\n  - " +
        QJsonDocument(QJsonArray{extension}).toJson(QJsonDocument::Compact).mid(1).chopped(1) +
        "\n";
    return update_private_file(path, content) ? path : QString();
}
// A fresh 32-hex-digit nonce for the terminal hook channel.
QString hook_nonce() {
    std::array<quint32, 4> words{};
    QRandomGenerator::system()->fillRange(words.data(), words.size());
    QString text;
    for (const auto word : words)
        text += QStringLiteral("%1").arg(word, 8, 16, QLatin1Char('0'));
    return text;
}

bool directCodexLaunch(const session::LaunchSpec& launch) {
    return QFileInfo(launch.program).fileName() == QLatin1String("codex");
}
// A setting only before `--`; the rest are literal prompt words.
bool hasCodexSetting(const QStringList& arguments, const char* key) {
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
bool hasCodexUpdateSetting(const QStringList& arguments) {
    return hasCodexSetting(arguments, "check_for_update_on_startup");
}
// Returns true once the lock holder identifies itself as a helper, or false
// if the lock becomes available before its marker is published.
bool waitForHelperMarker(QLockFile& lock, QFile& marker) {
    const auto marker_pid = [&marker] {
        qint64 pid{};
        if (marker.open(QIODevice::ReadOnly)) {
            pid = marker.read(32).trimmed().toLongLong();
            marker.close();
        }
        return pid;
    };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    for (;;) {
        if (lock.tryLock(0))
            return false;
        qint64 holder{};
        QString host;
        QString name;
        if (lock.getLockInfo(&holder, &host, &name) && marker_pid() == holder)
            return true;
        if (std::chrono::steady_clock::now() >= deadline)
            throw std::runtime_error("This workspace is already open in another lapis window");
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

QString resumeOption(const QString& harness) {
    const auto* descriptor = find_harness(harness);
    return descriptor ? descriptor->resumeOption : QString();
}
bool resumable(const session::ResumeRecord& record, const QString& harness);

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
    }
    return session::AgentMode::terminal;
}

QString harness_id(session::AgentMode mode) {
    const auto& catalog = harnesses();
    const auto found =
        std::find_if(catalog.begin(), catalog.end(), [&](const HarnessDescriptor& harness) {
            return (mode == session::AgentMode::codex &&
                    harness.adapter == HarnessAdapter::codex) ||
                   (mode == session::AgentMode::claude &&
                    harness.adapter == HarnessAdapter::claude);
        });
    return found == catalog.end() ? QString() : found->id;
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
constexpr std::array<std::pair<const char*, const char*>, 3> mode_names{
    {{"edits", "Accept edits"}, {"auto", "Auto"}, {"full", "Full access"}}};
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
// Additional accepted spellings beyond the option tokens in mode_flags.
constexpr std::array mode_aliases{
    std::pair{"claude", "--dangerously-skip-permissions"},
    std::pair{"grok", "--dangerously-skip-permissions"},
    std::pair{"codex", "--ask-for-approval"},
    std::pair{"codex", "--sandbox"},
    std::pair{"codex", "--full-auto"},
};
bool configuredModeOption(const QString& harness, const QString& option) {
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
} // namespace

// See workspace.hpp.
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
    constexpr std::array order{"edits", "auto", "full"};
    const QString preferred = fallback.isEmpty() ? QStringLiteral("full") : fallback;
    const auto at = static_cast<int>(
        std::find(order.begin(), order.end(), preferred.toStdString()) - order.begin());
    if (at == static_cast<int>(order.size()))
        return {};
    for (const int index : {at, at - 1, at - 2})
        if (index >= 0 && index < static_cast<int>(order.size()) &&
            !modeArguments(request.harness, QLatin1String(order[static_cast<std::size_t>(index)]))
                 .isEmpty())
            return QLatin1String(order[static_cast<std::size_t>(index)]);
    return {};
}

namespace {
QVariantList harnessModes(const QString& harness) {
    QVariantList modes;
    for (const auto& [mode, name] : mode_names)
        if (!modeArguments(harness, QString::fromLatin1(mode)).isEmpty())
            modes.append(QVariantMap{{QStringLiteral("id"), QString::fromLatin1(mode)},
                                     {QStringLiteral("name"), QString::fromLatin1(name)}});
    return modes;
}
bool validModel(const QString& model) {
    static const QRegularExpression name(
        QStringLiteral(R"(^[A-Za-z0-9][A-Za-z0-9._:/\[\]@+-]{0,127}$)"));
    return model.isEmpty() || name.match(model).hasMatch();
}
// A conversation id a CLI's resume option takes; never an option itself.
bool validConversation(const QString& id) {
    static const QRegularExpression name(QStringLiteral(R"(^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$)"));
    return name.match(id).hasMatch();
}

// One POSIX shell word, whatever it holds.
QString shellWord(const QString& text) {
    static const QRegularExpression plain(QStringLiteral(R"(^[A-Za-z0-9_./=:@%+,-]+$)"));
    if (plain.match(text).hasMatch())
        return text;
    auto quoted = text;
    quoted.replace(QLatin1Char('\''), QStringLiteral(R"('\'')"));
    return QLatin1Char('\'') + quoted + QLatin1Char('\'');
}
// A folder on another machine; ~ stays that machine's home.
QString remoteFolder(const QString& directory) {
    if (directory == QStringLiteral("~"))
        return directory;
    if (directory.startsWith(QStringLiteral("~/")))
        return QStringLiteral("~/") + shellWord(directory.mid(2));
    return shellWord(directory);
}
// An ssh host name as ssh config and the phone name it; never an option.
bool validMachine(const QString& machine) {
    static const QRegularExpression name(QStringLiteral(R"(^[A-Za-z0-9][A-Za-z0-9._:-]{0,127}$)"));
    return name.match(machine).hasMatch();
}
constexpr std::string_view kPreviewPalette =
    "\x1b]10;rgb:d9/de/e8\x1b\\\x1b]11;rgb:0d/13/1d\x1b\\"
    "\x1b]4;2;rgb:87/cb/ac\x1b\\\x1b]4;4;rgb:9c/b4/ee\x1b\\"
    "\x1b]4;3;rgb:df/bb/7b\x1b\\\x1b]4;5;rgb:ba/a4/e8\x1b\\"
    "\x1b]4;8;rgb:75/83/98\x1b\\";

// A remote Claude Code agent's conversation, `s=<id>` in the command ssh runs.
const QRegularExpression& remoteConversation() {
    static const QRegularExpression marker(QStringLiteral(
        R"( && s=([0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}) && )"));
    return marker;
}
// The process pattern a remote Claude Code command stops before starting:
// `p="[-]-(resume|session-id) $s"`, or, once followRemoteConversation moved
// it, `p="[-]-(resume|session-id) ($s|<previous>)"`.
const QRegularExpression& remoteStopPattern() {
    static const QRegularExpression pattern(QStringLiteral(
        R"re(p="\[-\]-\(resume\|session-id\) (?:\$s|\(\$s\|[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\))")re"));
    return pattern;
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
QString newConversation() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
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
bool plain_profile_name(const QString& value) {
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

QString codex_profile(const QStringList& arguments) {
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
QString remoteHookPreamble(const QString& cli, const QString& codex_profile = {}) {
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
qsizetype shellWordEnd(const QString& text, qsizetype start) {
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
QString unquotedWord(QString word) {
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
QString withRemoteHooks(const QString& words, const QString& harness,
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
// Options every agent's ssh starts with. Its own connection: one shared
// through the user's ControlMaster ends with the ssh that opened it, so
// closing one agent ended every other session to that machine. Keepalives end
// a connection whose network went away within a minute, so it can reconnect.
// A connect timeout ends an attempt made before the network is up (at login,
// or while switching networks) instead of leaving ssh waiting forever; it
// also bounds a ProxyCommand's banner exchange.
const QStringList& remoteOptions() {
    static const QStringList options{QStringLiteral("-o"), QStringLiteral("ControlPath=none"),
                                     QStringLiteral("-o"), QStringLiteral("ServerAliveInterval=15"),
                                     QStringLiteral("-o"), QStringLiteral("ServerAliveCountMax=4"),
                                     QStringLiteral("-o"), QStringLiteral("ConnectTimeout=15")};
    return options;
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
constexpr qsizetype max_saved_arguments = 64;
// One argument may carry a whole remote launch command (an ssh agent's hook
// relay is several kilobytes); the registry itself is bounded at 1 MiB.
constexpr qsizetype max_saved_argument_chars = qsizetype{64} * 1024;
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
constexpr qint64 updater_output_tail_bytes = 8192;
} // namespace

Workspace::~Workspace() {
    // Destroying the desktop must not leave a half-finished installer or a
    // queued callback touching the dead Workspace. QProcess would kill only
    // its direct child; force-kill the updater's whole process group here.
    QList<QPointer<QProcess>> processes;
    for (const auto& update : std::as_const(cli_updates_))
        processes << update.process;
    cli_updates_.clear();
    updater_output_.clear();
    updater_stopping_.clear();
    for (const auto& process : processes) {
        if (process.isNull())
            continue;
        QObject::disconnect(process, nullptr, this, nullptr);
        static_cast<UpdaterProcess*>(process.data())->stopGroup();
        process->deleteLater();
    }
    if (headless_ && registry_lock_ && registry_lock_->isLocked())
        QFile::remove(storage_path_ + QStringLiteral(".restoring"));
    // Closes in flight are left to their services (the registry lists them
    // under "closing" for the next window); nothing they emit while their
    // connections go may reach this half-destroyed workspace.
    for (const auto& entry : closing_)
        QObject::disconnect(entry.item.get(), nullptr, this, nullptr);
}

Agent::Agent(QString title, QString directory, QString activity, QColor accent,
             std::string_view content)
    : title_(std::move(title)), directory_(std::move(directory)), activity_(std::move(activity)),
      accent_(accent) {
    connect(this, &Agent::connectionChanged, this, &Agent::statusChanged);
    connect(this, &Agent::attentionChanged, this, &Agent::statusChanged);
    decode_timer_.setSingleShot(true);
    connect(&decode_timer_, &QTimer::timeout, this, [this] {
        // A decode outside the timer (history opening, viewer resume) keeps the
        // rate limit: measure from that attempt and rearm for only the
        // remaining interval rather than decoding at this now-stale deadline.
        if (waiting_ && !viewers_.empty()) {
            if (const qint64 remaining = remainingDecodeDelay(); remaining > 0) {
                decode_timer_.start(static_cast<int>(remaining));
                return;
            }
        }
        if (decodeWaiting() && !history_active_)
            emit snapshotChanged();
    });
    quiet_timer_.setSingleShot(true);
    connect(&quiet_timer_, &QTimer::timeout, this, [this] {
        if (!output_active_)
            return;
        output_active_ = false;
        output_quiet_ = true;
        emit statusChanged();
    });
    session::Terminal terminal({100, 30});
    // Only fixtures get the sample palette. A live agent's placeholder keeps
    // the engine defaults its first real frame will have, so nothing flashes
    // navy before it connects or while it is unreachable.
    if (!content.empty())
        terminal.feed(kPreviewPalette);
    terminal.feed(content);
    snapshot_ = terminal.snapshot();
}

QString Workspace::rootDirectory() { return data_directory(); }

QString Workspace::defaultEndpoint() {
    return QDir{rootDirectory()}.filePath(QStringLiteral("runtime/desktop-v6.sock"));
}

Workspace::Workspace(WorkspaceMode mode, WorkspaceOptions options)
    : restore_agents_(options.restoreAgents), update_harnesses_(options.updateHarnesses),
      headless_(options.headless), update_timeout_ms_(std::max(qint64{1}, options.updateTimeoutMs)),
      fixture_mode_(mode == WorkspaceMode::fixture) {
    transcript_ = new TranscriptModel(this);
    // Before selecting clears the arriving agent's unseen mark, so a choice
    // is recorded with the state the person chose from.
    choice_settle_.setSingleShot(true);
    choice_settle_.setInterval(2500);
    connect(&choice_settle_, &QTimer::timeout, this, [this] { settleChoice(); });
    // Only intent-driven selection and navigation below call noteFocusMove;
    // structural changes may reassign focus without a person's move.
    harness_updates_off_ = options.harnessUpdatesOff;
    // Showing an agent on the stage, by any path, is looking at it while the
    // person is at the window.
    connect(this, &Workspace::focusChanged, this, [this] { noteLooking(QStringLiteral("focus")); });
    const auto add = [this](const char* title, const char* directory, const char* activity,
                            const char* accent, std::string_view content) {
        items_.push_back(std::make_unique<Agent>(
            QString::fromUtf8(title), QString::fromUtf8(directory), QString::fromUtf8(activity),
            QColor(QString::fromLatin1(accent)), content));
    };
    if (fixture_mode_ && (options.launch || !options.endpoint.isEmpty()))
        throw std::invalid_argument("UI preview cannot launch or attach to a process");
    categories_.push_back({QStringLiteral("general"), QStringLiteral("General"), {}});
    if (!fixture_mode_) {
        if (options.launch || !options.endpoint.isEmpty()) {
            const auto launch = options.launch ? session::validate_launch(*options.launch)
                                               : session::shell_launch(rootDirectory());
            const auto endpoint = session::posix::prepare_endpoint(
                options.endpoint.isEmpty() ? defaultEndpoint() : options.endpoint);
            add("Agent", launch.directory.toUtf8().constData(), "Connecting", "#87cbac", "");
            items_.front()->setAgentId(QStringLiteral("shell"));
            const auto harness = harness_id(launch.agent);
            const AgentRecord agent{active_category_, endpoint, launch, harness};
            items_.front()->setHarnessId(harness);
            items_.front()->setStatusSource(statusSource(agent));
            agents_.insert(QStringLiteral("shell"), agent);
            watch(items_.front().get());
            update_log_directory_ = QFileInfo(endpoint).absolutePath();
            restoreSelection();
            rememberInitialFocus();
            if (options.mode == session::wire::AttachMode::create &&
                deferForUpdate(QStringLiteral("shell")))
                return;
            items_.front()->startLive(endpoint, launch, options.mode);
            return;
        }
        storage_path_ =
            options.storagePath.isEmpty()
                ? QDir(rootDirectory()).filePath(QStringLiteral("runtime/workspace.json"))
                : QFileInfo(options.storagePath).absoluteFilePath();
        restore();
        // Tab's move log lives beside the registry, owner-only.
        tab_ranker_ = std::make_unique<TabRanker>(QFileInfo(storage_path_).absolutePath());
        restoreSelection();
        rememberInitialFocus();
        // A few file and process lookups per unnamed agy or Codex agent.
        conversation_pins_.setInterval(5000);
        connect(&conversation_pins_, &QTimer::timeout, this, &Workspace::pinConversations);
        conversation_pins_.start();
        agy_turn_timer_.setInterval(2000);
        connect(&agy_turn_timer_, &QTimer::timeout, this, &Workspace::checkAgyTurns);
        agy_turn_timer_.start();
        setupRemoteThreads();
        return;
    }
    add("Codex", "lapis", "UI preview", "#87cbac", "~/lapis\r\n\r\n> Ready for the next step.\r\n");
    add("Renderer", "lapis/apps/desktop", "In progress", "#9cb4ee",
        "\x1b[35mlapis\x1b[0m  \x1b[90mapps/desktop\x1b[0m\r\n\r\n"
        "\x1b[1mTerminal surface\x1b[0m\r\n\r\n"
        "  \x1b[34m01\x1b[0m  Keep text crisp at native display scale\r\n"
        "  \x1b[34m02\x1b[0m  Draw from retained terminal snapshots\r\n"
        "  \x1b[34m03\x1b[0m  Let unchanged scenes sleep\r\n\r\n"
        "\x1b[90m// Preview content, not an active agent transcript.\x1b[0m\r\n\r\n"
        "\x1b[35mvoid\x1b[0m TerminalSurface::update() {\r\n"
        "    \x1b[90m// Present the selected session.\x1b[0m\r\n"
        "    draw(snapshot);\r\n"
        "}\r\n\r\n\x1b[34m>\x1b[0m ");
    add("Agent bridge", "lapis/adapters", "Needs input", "#dfbb7b",
        "\x1b[35mlapis\x1b[0m  \x1b[90madapters/codex\x1b[0m\r\n\r\n"
        "\x1b[1mAttention without interruption\x1b[0m\r\n\r\n"
        "  A session can request attention.\r\n"
        "  The workspace keeps keyboard ownership explicit.\r\n\r\n"
        "\x1b[33m  SAMPLE REQUEST\x1b[0m\r\n"
        "  Review the adapter contract before continuing.\r\n\r\n"
        "\x1b[90m  Focusing a session does not approve its request.\x1b[0m\r\n"
        "\x1b[90m  This card illustrates the attention treatment.\x1b[0m\r\n");
    add("Session service", "lapis/services", "Queued", "#92a0b5",
        "\x1b[35mlapis\x1b[0m  \x1b[90mservices/session\x1b[0m\r\n\r\n"
        "\x1b[1mNext implementation slice\x1b[0m\r\n\r\n"
        "  [ ] Launch a real child under a POSIX PTY\r\n"
        "  [ ] Route input, output and terminal resize\r\n"
        "  [ ] Handle exit and descriptor cleanup\r\n"
        "  [ ] Preserve sessions across GUI attachment\r\n\r\n"
        "\x1b[90m  Preview content, not a running agent.\x1b[0m\r\n");
    add("Checks", "lapis", "Passed", "#87cbac",
        "\x1b[35mlapis\x1b[0m  \x1b[90mterminal adapter\x1b[0m\r\n\r\n"
        "\x1b[34m>\x1b[0m just asan\r\n\r\n"
        "  \x1b[32mPASS\x1b[0m  snapshot lifetime\r\n"
        "  \x1b[32mPASS\x1b[0m  bounded reply overflow\r\n"
        "  \x1b[32mPASS\x1b[0m  history eviction and clearing\r\n"
        "  \x1b[32mPASS\x1b[0m  input rejection and recovery\r\n\r\n"
        "\x1b[90m  Saved adapter results; not a live test runner.\x1b[0m\r\n");
    add("Workspace notes", "lapis", "Idle", "#92a0b5",
        "\x1b[35mlapis\x1b[0m  \x1b[90mworkspace notes\x1b[0m\r\n\r\n"
        "\x1b[1mResponsiveness. Ergonomics. Visuals.\x1b[0m\r\n\r\n"
        "  Keep the focused session easy to read.\r\n"
        "  Keep neighboring sessions recognizable.\r\n"
        "  Use color for attention, not decoration.\r\n"
        "  Leave enough quiet space to think.\r\n\r\n"
        "\x1b[90m  Preview cards show the planned layout.\x1b[0m\r\n");
    const std::array ids{"shell", "renderer", "agent", "service", "checks", "notes"};
    if (items_.size() != ids.size())
        throw std::logic_error("session card count does not match the id table");
    for (std::size_t i = 0; i < items_.size(); ++i)
        items_[i]->setAgentId(QString::fromLatin1(ids[i]));
    // Sample cards run no CLI: no harness, so the visual view leaves them
    // on their terminals.
    for (const auto& item : items_) {
        agents_.insert(item->agentId(), {active_category_, {}, {}, {}});
        watch(item.get());
    }
    restoreSelection();
    rememberInitialFocus();
}

QVariantList Workspace::agents() const {
    QVariantList result;
    result.reserve(static_cast<qsizetype>(items_.size()));
    for (const auto& session : items_)
        result.push_back(QVariant::fromValue(session.get()));
    return result;
}

Agent* Workspace::focusedAgent() const {
    return focused_index_ < 0 ? nullptr : items_.at(static_cast<std::size_t>(focused_index_)).get();
}

void Workspace::nextAgent(int delta) {
    QStringList strip;
    for (const auto& value : categoryAgents())
        strip.append(value.value<Agent*>()->agentId());
    auto* place = category(active_category_);
    if (strip.isEmpty() || place == nullptr)
        return;
    // Strip order, wrapping at either end.
    const auto* focused = focusedAgent();
    const auto here = focused != nullptr ? strip.indexOf(focused->agentId()) : -1;
    if (here < 0)
        return;
    const auto count = strip.size();
    const auto& next = strip.at(((here + delta) % count + count) % count);
    if (next == focused->agentId() || !mutableRegistry())
        return;
    const auto previous = checkpoint();
    place->selected = next;
    if (!commit(previous))
        return;
    noteFocusMove();
    emit focusChanged();
}

void Workspace::nextAgentAcrossCategories(int delta) {
    if (delta == 0)
        return;
    // The sidebar's order, and where the active category's agents begin.
    QStringList order;
    qsizetype boundary = 0;
    for (const auto& group : categories_) {
        if (group.id == active_category_)
            boundary = order.size();
        for (const auto& item : items_)
            if (agents_.value(item->agentId()).category == group.id)
                order.append(item->agentId());
    }
    if (order.isEmpty())
        return;
    const auto count = order.size();
    const auto* focused = focusedAgent();
    qsizetype target = 0;
    if (focused != nullptr) {
        const auto here = order.indexOf(focused->agentId());
        if (here < 0)
            return;
        target = here + delta;
    } else {
        // An empty category sits between the agents before and after it.
        target = delta > 0 ? boundary + delta - 1 : boundary + delta;
    }
    selectAgent(order.at(((target % count) + count) % count));
}

// Truly waiting on the person: a request, or a turn its observer saw finish
// with no background work in flight (a turn paused on its own background work
// reads as working until it ends or its deadline passes) that is unseen or has
// a guess not yet seen. A turn the person looked at, with any guess it shows,
// waits no longer. An agent at work, unknown, ended or closing never is, and neither
// is one whose quiet is only an output estimate: silence is not a finished turn.
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
std::vector<TabCandidate> Workspace::waitingCandidates(const QVariantMap& ready,
                                                       const Agent* exclude) const {
    std::vector<TabCandidate> out;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    for (const auto& item : items_) {
        if (item.get() == exclude || item->closing())
            continue;
        const auto kind = item->statusKind();
        if (kind == QLatin1String("ended") || kind == QLatin1String("unknown"))
            continue;
        const auto guess = ready.find(item->agentId());
        const bool request = item->attentionPending();
        const bool finished = kind == QLatin1String("finished") ||
                              (kind == QLatin1String("idle") && item->hasAttentionSource());
        const bool fresh_guess = guess != ready.end() && !guess->toBool();
        if (!request && !(finished && (item->unseen() || fresh_guess)))
            continue;
        if (!request && parked(item.get()))
            continue;
        const auto& id = item->agentId();
        const auto category = agents_.value(id).category;
        bool work = false;
        for (const auto& group : categories_)
            if (group.id == category)
                work = tab_away_.work.contains(group.name, Qt::CaseInsensitive);
        const auto since = waiting_since_.value(id, item->neededAtMs());
        const auto& starts = turn_starts_.value(id);
        const auto hour = std::count_if(starts.begin(), starts.end(),
                                        [now](qint64 at) { return now - at <= 3'600'000; });
        out.push_back({id, category, work, request, item->unseen(), guess != ready.end(),
                       guess != ready.end() && guess->toBool(),
                       since > 0 ? static_cast<double>(now - since) / 60'000.0 : 0.0,
                       static_cast<int>(hour),
                       starts.empty() ? 1e9 : static_cast<double>(now - starts.back()) / 60'000.0});
    }
    return out;
}
bool Workspace::nextPriorityAttention(const QVariantMap& ready) {
    const auto candidates = waitingCandidates(ready, focusedAgent());
    std::vector<double> scores;
    const auto best = tab_ranker_->pick(candidates, &scores);
    if (!best)
        return false;
    if (!selectAgent(candidates[*best].session))
        return false;
    tab_ranker_->recordTab(candidates, scores, *best);
    // Where the person settles after this move is the choice it records.
    // A Tab before the last move settled passes over that agent: the choice
    // stays among the agents waiting since they left the one before.
    if (choice_)
        choice_->add(candidates);
    else
        choice_ = PendingChoice{candidates, true};
    choice_->viaTab = true;
    return true;
}
void Workspace::setTabAway(const TabAwaySettings& settings) {
    tab_away_ = settings;
    tab_ranker_->setOverdueHours(settings.overdueHours);
}
// The person left an agent: remember who was waiting then. Moves before the
// last one settled (a quick hop, or Tab's own move) add agents that began
// waiting since, and keep those passed over.
qint64 Workspace::parkedAtMs(const QString& id) const { return parked_at_.value(id); }
bool Workspace::parked(const Agent* item) const {
    if (item == nullptr)
        return false;
    const auto at = parked_at_.value(item->agentId());
    return at > 0 && at >= waiting_since_.value(item->agentId(), item->neededAtMs());
}
void Workspace::noteFocusMove() {
    const auto* focused = focusedAgent();
    const auto id = focused != nullptr ? focused->agentId() : QString();
    if (id == last_focus_id_)
        return;
    // Leaving a finished turn looked at long enough parks it; the look counts
    // from when it began to wait if that came after the person arrived.
    const auto now = QDateTime::currentMSecsSinceEpoch();
    if (const auto* left = agent(last_focus_id_); left != nullptr && focus_since_ms_ > 0) {
        const auto kind = left->statusKind();
        const auto since = waiting_since_.value(last_focus_id_, left->neededAtMs());
        if ((kind == QLatin1String("finished") || kind == QLatin1String("idle")) &&
            !left->attentionPending() && now - std::max(focus_since_ms_, since) >= park_after_ms_) {
            parked_at_.insert(last_focus_id_, now);
            emit parkedChanged();
        }
    }
    focus_since_ms_ = now;
    auto fresh = waitingCandidates(guesses_ ? guesses_() : QVariantMap{}, agent(last_focus_id_));
    if (choice_)
        choice_->add(fresh);
    else
        choice_ = PendingChoice{std::move(fresh), false};
    // Tab marks the pending choice itself after a successful move; any other
    // focus change while it is pending belongs to the person.
    choice_->viaTab = false;
    last_focus_id_ = id;
    choice_settle_.start();
}
void Workspace::PendingChoice::add(const std::vector<TabCandidate>& fresh) {
    for (const auto& candidate : fresh)
        if (std::none_of(candidates.begin(), candidates.end(), [&](const TabCandidate& known) {
                return known.session == candidate.session;
            }))
            candidates.push_back(candidate);
}
// They stayed: the agent they are on is their choice among those waiting.
void Workspace::settleChoice() {
    if (!choice_)
        return;
    const auto [candidates, via_tab] = std::move(*choice_);
    choice_.reset();
    const auto chosen =
        std::find_if(candidates.begin(), candidates.end(), [this](const TabCandidate& candidate) {
            return candidate.session == last_focus_id_;
        });
    if (chosen != candidates.end())
        tab_ranker_->recordChoice(candidates, static_cast<std::size_t>(chosen - candidates.begin()),
                                  via_tab);
}
bool Agent::addFixtureRequest(const QString& id, const QString& reason) {
    if (id.isEmpty() || id.size() > 64 || reason.size() > 256 || requests_.contains(id) ||
        requests_.size() >= 8)
        return false;
    requests_.insert(id, reason);
    ++attention_serial_;
    emit attentionChanged();
    emit attentionArrived();
    return true;
}
bool Agent::resolveFixtureRequest(const QString& id) {
    if (requests_.remove(id) == 0)
        return false;
    emit attentionChanged();
    return true;
}
void Agent::clearFixtureRequests() {
    if (requests_.isEmpty())
        return;
    requests_.clear();
    emit attentionChanged();
}
Agent* Workspace::agent(const QString& id) const {
    for (const auto& item : items_)
        if (item->agentId() == id)
            return item.get();
    return nullptr;
}
QString Workspace::resolveAgentLink(const QString& link) const {
    const auto text = link.trimmed();
    QString key;
    bool conversation = false;
    for (const auto* prefix : {"lapis://agent/", "conversation://", "lapis://conversation/"}) {
        const auto scheme = QLatin1String(prefix);
        if (text.startsWith(scheme, Qt::CaseInsensitive)) {
            key = text.mid(scheme.size());
            conversation = !scheme.endsWith(QLatin1String("agent/"));
            break;
        }
    }
    // Only the identifier: no trailing slash, query or fragment.
    key = QUrl::fromPercentEncoding(key.toUtf8());
    key = key.section(QLatin1Char('/'), 0, 0).section(QLatin1Char('?'), 0, 0);
    key = key.section(QLatin1Char('#'), 0, 0).trimmed();
    if (key.isEmpty() || key.size() > 64)
        return {};
    QString found;
    for (const auto& item : items_) {
        const auto& id = item->agentId();
        const auto name = conversation ? agentConversation(id) : id;
        if (name.isEmpty())
            continue;
        if (name.compare(key, Qt::CaseInsensitive) == 0)
            return id;
        if (name.startsWith(key, Qt::CaseInsensitive)) {
            if (!found.isEmpty() && found != id)
                return {}; // a prefix two agents share names neither
            found = id;
        }
    }
    return found;
}
// Positional contract; callers and tests pin the order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Workspace::addFixtureAgent(const QString& id, const QString& title, const QString& category,
                                const QString& harness, const QString& content) {
    if (!fixture_mode_ || id.isEmpty() || agents_.contains(id) ||
        this->category(category) == nullptr)
        return false;
    const auto bytes = content.toUtf8();
    auto item = std::make_unique<Agent>(
        title, QStringLiteral("lapis"), QString{}, QColor(QStringLiteral("#87cbac")),
        std::string_view(bytes.constData(), static_cast<std::size_t>(bytes.size())));
    item->setAgentId(id);
    item->setHarnessId(harness);
    AgentRecord record{category, {}, {}};
    record.harness = harness;
    agents_.insert(id, record);
    items_.push_back(std::move(item));
    watch(items_.back().get());
    changed();
    return true;
}
bool Workspace::setFixtureConversation(const QString& id, const QString& file) {
    if (!fixture_mode_ || !agents_.contains(id))
        return false;
    fixture_files_.insert(id, file);
    return true;
}
// Positional contract; callers and tests pin the order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Workspace::setFixtureLaunch(const QString& id, const QString& program,
                                 const QStringList& arguments) {
    if (!fixture_mode_ || !agents_.contains(id))
        return false;
    auto& launch = agents_[id].launch;
    launch.program = program;
    launch.arguments = arguments;
    return true;
}
bool Workspace::requestAttention(const FixtureRequest& request) {
    auto* target = agent(request.agent_id);
    return fixture_mode_ && target && target->addFixtureRequest(request.request_id, request.reason);
}
bool Workspace::resolveAttention(const FixtureRequest& request) {
    auto* target = agent(request.agent_id);
    return fixture_mode_ && target && target->resolveFixtureRequest(request.request_id);
}
bool Workspace::replayAttention(const QString& scenario) {
    if (!fixture_mode_)
        return false;
    if (scenario == QStringLiteral("arrival") || scenario == QStringLiteral("duplicate"))
        return requestAttention({QStringLiteral("agent"), QStringLiteral("request-1"),
                                 QStringLiteral("Review the next step")});
    if (scenario == QStringLiteral("two")) {
        static_cast<void>(requestAttention({QStringLiteral("agent"), QStringLiteral("request-1"),
                                            QStringLiteral("Review the next step")}));
        return requestAttention({QStringLiteral("renderer"), QStringLiteral("request-2"),
                                 QStringLiteral("Choose the rendering option")});
    }
    if (scenario == QStringLiteral("resolve"))
        return resolveAttention({QStringLiteral("agent"), QStringLiteral("request-1"), {}});
    if (scenario == QStringLiteral("reset")) {
        for (const auto& item : items_)
            item->clearFixtureRequests();
        return true;
    }
    return false;
}

namespace {
bool validName(const QString& name) {
    if (name.trimmed().isEmpty() || name.size() > 80)
        return false;
    // Limits are UTF-16 units, but names are Unicode scalars. Accept an astral
    // character as one printable scalar and reject unpaired surrogate units.
    for (qsizetype at = 0; at < name.size(); ++at) {
        const auto first = name.at(at);
        if (first.isHighSurrogate()) {
            if (at + 1 == name.size() || !name.at(at + 1).isLowSurrogate())
                return false;
            const auto point = QChar::surrogateToUcs4(first, name.at(at + 1));
            if (point == 0 || !QChar::isPrint(point))
                return false;
            ++at;
        } else if (first.isLowSurrogate() || first.isNull() || !first.isPrint()) {
            return false;
        }
    }
    return true;
}
QString newId() { return QUuid::createUuid().toString(QUuid::WithoutBraces); }
} // namespace
bool Workspace::fail(const QString& message) {
    error_ = message;
    emit errorChanged();
    return false;
}
void Workspace::clearError() {
    error_.clear();
    emit errorChanged();
}
void Workspace::rememberInitialFocus() {
    const auto* focused = focusedAgent();
    last_focus_id_ = focused != nullptr ? focused->agentId() : QString{};
}
// A moved or closed agent can reassign focus, but that is not the
// person choosing an agent. Drop any pending choice and restart attribution
// from the structural focus.
void Workspace::noteStructuralFocus() {
    choice_.reset();
    choice_settle_.stop();
    const auto* focused = focusedAgent();
    last_focus_id_ = focused != nullptr ? focused->agentId() : QString{};
}
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void Workspace::watch(Agent* item) {
    // Its unseen mark and whether it is at work outlive a window (GuiState).
    connect(item, &Agent::unseenChanged, this, &Workspace::marksChanged);
    connect(item, &Agent::dotVisibleChanged, this, &Workspace::marksChanged);
    connect(item, &Agent::statusChanged, this, &Workspace::marksChanged);
    connect(item, &Agent::connectionChanged, this, [this, item] { finishClosing(item); });
    // The service reports why a session ended just after the state changes.
    connect(item, &Agent::connectionChanged, this, [this, id = item->agentId()] {
        QTimer::singleShot(0, this, [this, id] {
            finishReload(id);
            reconnectIfDropped(id);
            reattachIfDisconnected(id);
        });
    });
    // A request pings as a finished turn does and marks the agent the same
    // way, once per request: one that comes back after a reconnect or with a
    // new revision is the request already marked.
    connect(item, &Agent::attentionArrived, this, [this, item] {
        auto& known = known_requests_[item->agentId()];
        const auto ids = item->attentionRequestIds();
        const bool was_unknown = known.empty();
        const bool had_pending = std::any_of(
            ids.begin(), ids.end(), [&known](const QString& id) { return known.contains(id); });
        const bool fresh = std::any_of(ids.begin(), ids.end(),
                                       [&known](const QString& id) { return !known.contains(id); });
        if (known.size() > 256)
            known.clear();
        for (const auto& id : ids)
            known.insert(id);
        // The inbox orders by the first request still pending, not each new one.
        if (!had_pending) {
            const auto arrived = QDateTime::currentMSecsSinceEpoch();
            const auto restored = item->neededAtMs();
            waiting_since_.insert(item->agentId(),
                                  was_unknown && item->restoredUnseen() && restored > 0
                                      ? std::min(restored, arrived)
                                      : arrived);
        }
        emit needsYou(item, fresh ? markNeedsYou(item, Need::request) : QStringLiteral("repeat"));
        emit turnFinished(item);
    });
    last_kind_.insert(item, item->statusKind());
    connect(item, &Agent::statusChanged, this, [this, item] { noteStatus(item); });
    // For Tab's ranking: when it began waiting, and when its turns started.
    connect(item, &Agent::statusChanged, this, [this, item, kind = item->statusKind()]() mutable {
        const auto now = item->statusKind();
        const auto previous = std::exchange(kind, now);
        const auto at = QDateTime::currentMSecsSinceEpoch();
        const auto& id = item->agentId();
        if (now == QLatin1String("working") &&
            (previous == QLatin1String("finished") || previous == QLatin1String("idle"))) {
            auto& starts = turn_starts_[id];
            std::erase_if(starts, [at](qint64 started) { return at - started > 3'600'000; });
            if (starts.size() < 256)
                starts.push_back(at);
            // A prompt sent to the agent shown settles the choice now.
            if (item == focusedAgent() && choice_) {
                choice_settle_.stop();
                settleChoice();
            }
        } else if (previous == QLatin1String("working") &&
                   (now == QLatin1String("finished") || now == QLatin1String("idle"))) {
            waiting_since_.insert(id, at);
        }
    });
    // The category's request count follows the agent's (the mark follows
    // attentionArrived above).
    connect(item, &Agent::attentionChanged, this,
            [this, item, count = item->attentionCount()]() mutable {
                const int updated = item->attentionCount();
                if (updated == count)
                    return;
                count = updated;
                emit categoriesChanged();
            });
}
QVariantList Workspace::categories() const {
    QVariantList result;
    std::size_t position = 0;
    for (const auto& category : categories_) {
        int count = 0;
        QVariantList agents;
        for (const auto& item : items_)
            if (agents_.value(item->agentId()).category == category.id) {
                count += item->attentionCount();
                agents.append(QVariant::fromValue(item.get()));
            }
        // The colour shown: the chosen one when this build knows it, else
        // the one the category's position gives it.
        const auto chosen = category.color.toStdString();
        const auto shown = category_color_known(chosen) ? std::string_view(chosen)
                                                        : category_color_for_position(position);
        ++position;
        result.append(QVariantMap{
            {"id", category.id},
            {"name", category.name},
            {"attentionCount", count},
            {"agentCount", static_cast<int>(agents.size())},
            {"agents", agents},
            {"color", QString::fromLatin1(shown.data(), static_cast<qsizetype>(shown.size()))},
            {"colorChoice", category.color}});
    }
    return result;
}
QVariantList Workspace::categoryAgents() const {
    QVariantList result;
    for (const auto& item : items_)
        if (agents_.value(item->agentId()).category == active_category_)
            result.append(QVariant::fromValue(item.get()));
    return result;
}
void Workspace::restoreSelection() {
    focused_index_ = -1;
    auto category = std::find_if(categories_.begin(), categories_.end(),
                                 [&](const auto& value) { return value.id == active_category_; });
    if (category == categories_.end())
        return;
    for (std::size_t i = 0; i < items_.size(); ++i) {
        const auto& id = items_[i]->agentId();
        if (agents_.value(id).category != active_category_)
            continue;
        if (focused_index_ < 0 || id == category->selected)
            focused_index_ = static_cast<int>(i);
        if (id == category->selected)
            break;
    }
    category->selected = focusedAgent() ? focusedAgent()->agentId() : QString{};
}
void Workspace::changed() {
    restoreSelection();
    noteStructuralFocus();
    emit categoriesChanged();
    emit categoryChanged();
    emit agentsChanged();
    emit focusChanged();
}
Workspace::RegistryState Workspace::checkpoint() const {
    return {categories_, agents_, active_category_, focused_index_};
}
void Workspace::rollback(const RegistryState& previous) {
    categories_ = previous.categories;
    agents_ = previous.agents;
    active_category_ = previous.active;
    focused_index_ = previous.focused;
}
bool Workspace::mutableRegistry() {
    return !storage_failed_ ||
           fail(QStringLiteral("Repair the workspace registry before changing it."));
}
bool Workspace::commit(const RegistryState& previous) {
    restoreSelection();
    if (save())
        return true;
    rollback(previous);
    emit errorChanged();
    return false;
}
bool Workspace::addCategory(const QString& name) { return !insertCategory(name, true).isEmpty(); }

// From the phone: the category is added without moving the window to it.
QString Workspace::createCategory(const QString& name) { return insertCategory(name, false); }

QString Workspace::insertCategory(const QString& name, bool select) {
    if (!mutableRegistry())
        return {};
    if (!validName(name) || categories_.size() >= 32)
        return failed(QStringLiteral(
            "Use a category name of 1–80 characters; at most 32 categories are supported."));
    const auto previous = checkpoint();
    categories_.push_back({newId(), name.trimmed(), {}});
    auto id = categories_.back().id;
    if (select)
        active_category_ = id;
    if (!commit(previous))
        return {};
    changed();
    return id;
}
// QML positional API v1 requires QString arguments; role names and boundary validation are
// explicit. NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Workspace::renameCategory(const QString& id, const QString& name) {
    if (!mutableRegistry())
        return false;
    if (!validName(name))
        return fail(QStringLiteral("Use a category name of 1–80 characters."));
    for (auto& category : categories_)
        if (category.id == id) {
            const auto previous = checkpoint();
            category.name = name.trimmed();
            if (!commit(previous))
                return false;
            changed();
            return true;
        }
    return fail(QStringLiteral("Category no longer exists."));
}
// Positional contract; callers and tests pin the order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Workspace::setCategoryColor(const QString& id, const QString& color) {
    if (!mutableRegistry())
        return false;
    if (!color.isEmpty() && !category_color_known(color.toStdString()))
        return fail(QStringLiteral("Choose one of the category colours."));
    auto* place = category(id);
    if (place == nullptr)
        return fail(QStringLiteral("Category no longer exists."));
    if (place->color == color)
        return true;
    const auto previous = checkpoint();
    place->color = color;
    if (!commit(previous))
        return false;
    emit categoriesChanged();
    return true;
}
bool Workspace::removeCategory(const QString& id) {
    if (!mutableRegistry())
        return false;
    if (categories_.size() == 1)
        return fail(QStringLiteral("Keep at least one category."));
    for (const auto& agent : agents_)
        if (agent.category == id)
            return fail(QStringLiteral("Move the agents out before removing this category."));
    const auto previous = checkpoint();
    const auto removed =
        std::erase_if(categories_, [&](const auto& category) { return category.id == id; });
    if (removed == 0)
        return fail(QStringLiteral("Category no longer exists."));
    if (active_category_ == id)
        active_category_ = categories_.front().id;
    if (!commit(previous))
        return false;
    changed();
    return true;
}
bool Workspace::selectCategory(const QString& id) {
    if (!mutableRegistry())
        return false;
    if (std::none_of(categories_.begin(), categories_.end(),
                     [&](const auto& category) { return category.id == id; }))
        return false;
    if (active_category_ == id)
        return true;
    const auto previous = checkpoint();
    active_category_ = id;
    if (!commit(previous))
        return false;
    noteFocusMove();
    emit categoryChanged();
    emit agentsChanged();
    emit focusChanged();
    return true;
}
void Workspace::nextCategory(int delta) {
    const int count = static_cast<int>(categories_.size());
    for (int i = 0; i < count; ++i)
        if (categories_[static_cast<std::size_t>(i)].id == active_category_) {
            selectCategory(
                categories_[static_cast<std::size_t>(((i + delta % count) % count + count) % count)]
                    .id);
            return;
        }
}
bool Workspace::selectAgent(const QString& id) {
    if (!mutableRegistry())
        return false;
    if (!agent(id))
        return false;
    if (focusedAgent() && focusedAgent()->agentId() == id)
        return true;
    const auto previous = checkpoint();
    const bool category_changed = active_category_ != agents_.value(id).category;
    active_category_ = agents_.value(id).category;
    for (auto& category : categories_)
        if (category.id == active_category_)
            category.selected = id;
    if (!commit(previous))
        return false;
    noteFocusMove();
    if (category_changed) {
        emit categoryChanged();
        emit agentsChanged();
    }
    emit focusChanged();
    return true;
}
// QML positional API v1 requires QString arguments; role names and boundary validation are
// explicit. NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Workspace::renameAgent(const QString& id, const QString& title) {
    if (!mutableRegistry())
        return false;
    auto* item = agent(id);
    const auto entry = agents_.find(id);
    if (!item || entry == agents_.end() || !validName(title))
        return fail(QStringLiteral("Use an agent name of 1–80 characters."));
    const bool was_named = entry->named;
    const bool was_auto = entry->auto_title;
    entry->named = true;
    entry->auto_title = false;
    if (!save(id, title.trimmed())) {
        entry->named = was_named;
        entry->auto_title = was_auto;
        emit errorChanged();
        return false;
    }
    item->rename(title.trimmed());
    return true;
}
bool Workspace::followConversationTitle(const QString& id, QStringView title) {
    constexpr qsizetype limit = 80;
    auto* item = agent(id);
    const auto entry = agents_.find(id);
    if (item == nullptr || entry == agents_.end() || entry->named || fixture_mode_)
        return false;
    const bool was_auto = entry->auto_title;
    auto name = conversations::elide_title(title.toString().simplified(), limit);
    // A name from before chosen names were recorded is someone's choice
    // unless it is still the folder's name, or already this title.
    const auto folder = QFileInfo(entry->launch.directory).fileName();
    const bool following = entry->auto_title || item->title() == folder || item->title() == name;
    if (!following || !validName(name) || !mutableRegistry())
        return false;
    if (item->title() == name && entry->auto_title)
        return false;
    entry->auto_title = true;
    if (!save(id, name)) {
        entry->auto_title = was_auto;
        qWarning().noquote() << "Agent title not saved:" << error_;
        return false;
    }
    item->rename(name);
    return true;
}
QHash<QString, QString> Workspace::agentConversations() const {
    QHash<QString, QString> conversations;
    for (auto entry = agents_.cbegin(); entry != agents_.cend(); ++entry)
        if (const auto id = agentConversation(entry.key()); !id.isEmpty())
            conversations.insert(entry.key(), id);
    return conversations;
}
QString Workspace::agentConversation(const QString& id) const {
    const auto entry = agents_.constFind(id);
    if (entry == agents_.cend())
        return {};
    // The observer's (or, for other CLIs, the hook's) record follows /new
    // and /resume; without one, the conversation lapis pinned to the agent
    // from its own process (agy, Codex before its first turn ends), else the
    // one lapis resumed.
    const auto record = session::read_resume_record(entry->endpoint);
    if (record && record->agent == entry->harness && resumable(*record, entry->harness))
        return record->session_id;
    // A Claude Code agent on another machine before its hooks reported a
    // session: the one its command starts or resumes (`s=<id>`).
    if (const auto remote = remoteCommand(entry->launch);
        remote && entry->harness == QLatin1String("claude"))
        if (const auto marker = remoteConversation().match(remote->second); marker.hasMatch())
            return marker.captured(1);
    return entry->conversation.isEmpty() ? entry->managed_resume_identity : entry->conversation;
}
bool Workspace::moveAgent(const QString& id, const QString& categoryId) {
    if (!mutableRegistry())
        return false;
    if (!agent(id) || std::none_of(categories_.begin(), categories_.end(),
                                   [&](const auto& category) { return category.id == categoryId; }))
        return fail(QStringLiteral("Agent or category no longer exists."));
    const auto previous = checkpoint();
    const auto entry = agents_.find(id);
    if (entry == agents_.end())
        return fail(QStringLiteral("Missing agent metadata."));
    for (auto& category : categories_)
        if (category.selected == id)
            category.selected.clear();
    entry->category = categoryId;
    if (!commit(previous))
        return false;
    changed();
    return true;
}
bool Workspace::moveAgentBy(const QString& id, int delta) {
    if (!mutableRegistry())
        return false;
    if (!agent(id) || delta == 0)
        return false;
    std::vector<std::size_t> indices;
    for (std::size_t i = 0; i < items_.size(); ++i)
        if (agents_.value(items_[i]->agentId()).category == agents_.value(id).category)
            indices.push_back(i);
    for (std::size_t i = 0; i < indices.size(); ++i)
        if (items_[indices[i]]->agentId() == id) {
            const auto previous = checkpoint();
            const auto target = std::clamp(static_cast<qint64>(i) + delta, qint64{0},
                                           static_cast<qint64>(indices.size()) - 1);
            const auto step = target > static_cast<qint64>(i) ? 1 : -1;
            const auto swapPositions = [&](qint64 from, qint64 to) {
                std::swap(items_[indices[static_cast<std::size_t>(from)]],
                          items_[indices[static_cast<std::size_t>(to)]]);
            };
            for (qint64 position = static_cast<qint64>(i); position != target; position += step)
                swapPositions(position, position + step);
            restoreSelection();
            if (!save()) {
                for (qint64 position = target; position != static_cast<qint64>(i); position -= step)
                    swapPositions(position, position - step);
                rollback(previous);
                emit errorChanged();
                return false;
            }
            changed();
            return true;
        }
    return false;
}
bool Workspace::placeAgents(const QStringList& ids, const QString& categoryId, int index) {
    if (!mutableRegistry())
        return false;
    auto* destination = category(categoryId);
    const QSet<QString> moving(ids.begin(), ids.end());
    if (destination == nullptr || moving.isEmpty() || moving.size() != ids.size() ||
        std::any_of(ids.begin(), ids.end(), [&](const auto& id) { return !agent(id); }))
        return fail(QStringLiteral("Agent or category no longer exists."));
    const auto previous = checkpoint();
    std::vector<Agent*> old_order;
    old_order.reserve(items_.size());
    for (const auto& item : items_)
        old_order.push_back(item.get());
    std::vector<std::unique_ptr<Agent>> moved;
    std::vector<std::unique_ptr<Agent>> rest;
    for (auto& item : items_)
        (moving.contains(item->agentId()) ? moved : rest).push_back(std::move(item));
    const auto position = insertionPoint(rest, categoryId, index);
    rest.insert(rest.begin() + static_cast<std::ptrdiff_t>(position),
                std::make_move_iterator(moved.begin()), std::make_move_iterator(moved.end()));
    items_ = std::move(rest);
    recategorize(ids, categoryId);
    restoreSelection();
    if (!save()) {
        std::vector<std::unique_ptr<Agent>> restored;
        for (auto* item : old_order) {
            const auto found = std::find_if(items_.begin(), items_.end(),
                                            [&](const auto& value) { return value.get() == item; });
            restored.push_back(std::move(*found));
        }
        items_ = std::move(restored);
        rollback(previous);
        emit errorChanged();
        return false;
    }
    changed();
    return true;
}
std::size_t Workspace::insertionPoint(const std::vector<std::unique_ptr<Agent>>& staying,
                                      const QString& categoryId, int index) const {
    std::optional<std::size_t> last;
    int seen = 0;
    for (std::size_t i = 0; i < staying.size(); ++i) {
        if (agents_.value(staying[i]->agentId()).category != categoryId)
            continue;
        if (seen++ == index)
            return i;
        last = i;
    }
    return last ? *last + 1 : staying.size();
}
void Workspace::recategorize(const QStringList& ids, const QString& categoryId) {
    for (const auto& id : ids) {
        auto& agent = agents_[id];
        if (agent.category == categoryId)
            continue;
        for (auto& place : categories_)
            if (place.selected == id)
                place.selected.clear();
        agent.category = categoryId;
    }
}
bool Workspace::placeCategory(const QString& id, int index) {
    if (!mutableRegistry())
        return false;
    const auto found = std::find_if(categories_.begin(), categories_.end(),
                                    [&](const auto& value) { return value.id == id; });
    if (found == categories_.end())
        return fail(QStringLiteral("Category no longer exists."));
    const auto previous = checkpoint();
    auto moved = std::move(*found);
    categories_.erase(found);
    const auto target = std::clamp<qsizetype>(index, 0, static_cast<qsizetype>(categories_.size()));
    categories_.insert(categories_.begin() + target, std::move(moved));
    if (!commit(previous))
        return false;
    changed();
    return true;
}
bool Workspace::removeAgent(const QString& id) {
    if (!mutableRegistry())
        return false;
    const auto* item = agent(id);
    if (!item)
        return false;
    if (item->live() && item->connectionState() != QStringLiteral("ended"))
        return fail(QStringLiteral(
            "This agent may still be running. End it in the agent before removing it."));
    return discardAgent(id);
}
Workspace::ClosingAgent
Workspace::takeAgent(std::vector<std::unique_ptr<Agent>>::iterator position) {
    const auto* item = position->get();
    const auto id = item->agentId();
    const auto item_category = agents_.value(id).category;
    // A closed agent hands focus to its right neighbor in its own category, or
    // to its left one at that category's end, even while another strip is shown.
    QVariantList list;
    for (const auto& candidate : items_)
        if (agents_.value(candidate->agentId()).category == item_category)
            list.append(QVariant::fromValue(candidate.get()));
    for (qsizetype i = 0; i < list.size(); ++i) {
        if (list[i].value<Agent*>() != item)
            continue;
        const auto next =
            list.size() < 2 ? QString()
                            : list[i + 1 < list.size() ? i + 1 : i - 1].value<Agent*>()->agentId();
        for (auto& category : categories_)
            if (category.selected == id)
                category.selected = next;
    }
    ClosingAgent taken;
    taken.index = static_cast<std::size_t>(std::distance(items_.begin(), position));
    taken.before =
        std::next(position) != items_.end() ? (*std::next(position))->agentId() : QString();
    taken.record = agents_.value(id);
    taken.title = item->title();
    taken.item = std::move(*position);
    items_.erase(position);
    agents_.remove(id);
    return taken;
}
void Workspace::forgetAgent(const QString& id, const Agent* item) {
    reconnects_.remove(id);
    reattaches_.remove(id);
    worked_remotely_.remove(id);
    reloading_.remove(id);
    last_kind_.remove(item);
    known_requests_.remove(id);
    waiting_since_.remove(id);
    parked_at_.remove(id);
    turn_starts_.remove(id);
    if (remote_threads_ != nullptr)
        remote_threads_->forget(id);
    if (choice_)
        std::erase_if(choice_->candidates,
                      [&id](const TabCandidate& candidate) { return candidate.session == id; });
}
bool Workspace::discardAgent(const QString& id) {
    const auto position = std::find_if(items_.begin(), items_.end(),
                                       [&](const auto& value) { return value->agentId() == id; });
    if (position == items_.end())
        return false;
    const auto previous = checkpoint();
    auto taken = takeAgent(position);
    restoreSelection();
    if (!save()) {
        items_.insert(items_.begin() + static_cast<std::ptrdiff_t>(taken.index),
                      std::move(taken.item));
        rollback(previous);
        emit errorChanged();
        return false;
    }
    forgetAgent(id, taken.item.get());
    rememberClosed(taken.record, taken.title);
    changed();
    // QML delegates can still hold the removed object during this call stack.
    taken.item.release()->deleteLater();
    return true;
}
QString Workspace::homeDirectory() const { return QDir::homePath(); }

QString Agent::agentName() const {
    const auto* harness = find_harness(harness_id_);
    return harness ? harness->label : QStringLiteral("Agent");
}
void Agent::setHarnessId(const QString& id) {
    if (harness_id_ == id)
        return;
    harness_id_ = id;
    emit identityChanged();
    emit statusChanged();
}
QString configured_model_label(const QString& id) {
    static const QRegularExpression glm(QStringLiteral(R"(^glm-(\d+(?:\.\d+)?)(.*)$)"),
                                        QRegularExpression::CaseInsensitiveOption);
    if (const auto match = glm.match(id); match.hasMatch())
        return QStringLiteral("GLM ") + match.captured(1) + match.captured(2);
    return id;
}

// The models a CLI offers the person. A list in the config replaces the CLI's
// as written, in its order and named as the CLI names them; none is the CLI's
// default, so the form picks the first and passes it as the model.
std::vector<ModelChoice> Workspace::modelChoices(const QString& harness) const {
    auto found = harness_models_ ? harness_models_->models(harness) : std::vector<ModelChoice>{};
    const auto configured = agent_defaults_.models.value(harness);
    if (configured.isEmpty())
        return found;
    std::vector<ModelChoice> picked;
    picked.reserve(static_cast<std::size_t>(configured.size()));
    for (const auto& name : configured) {
        // Model IDs are case-sensitive; the first spelling of a duplicate wins.
        if (std::any_of(picked.begin(), picked.end(),
                        [&](const ModelChoice& model) { return model.id == name; }))
            continue;
        const auto known = std::find_if(found.begin(), found.end(),
                                        [&](const ModelChoice& model) { return model.id == name; });
        if (known == found.end())
            picked.push_back(
                {.id = name, .name = configured_model_label(name), .isDefault = false});
        else
            picked.push_back({.id = name,
                              .name = known->name,
                              .isDefault = false,
                              .efforts = known->efforts,
                              .resolved = known->resolved});
    }
    return picked;
}

void Workspace::setHarnessModels(HarnessModels* models) {
    if (harness_models_ != nullptr)
        harness_models_->disconnect(this);
    harness_models_ = models;
    if (models == nullptr)
        return;
    connect(models, &HarnessModels::changed, this, [this] {
        ++models_revision_;
        emit modelsChanged();
    });
    connect(models, &QObject::destroyed, this, [this] { harness_models_ = nullptr; });
}

void Workspace::refreshModels() {
    if (harness_models_ != nullptr)
        harness_models_->refreshIfOlder();
}

QVariantList Workspace::pickerModels(const QString& harness) const {
    return picker_list(picker_models(modelChoices(harness)));
}

// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
QVariantMap Workspace::agentModel(const QString& id) const {
    const auto entry = agents_.constFind(id);
    if (entry == agents_.cend())
        return {};
    const auto& harness = entry->harness;
    const bool agy = harness == QLatin1String("agy");
    const auto choices = modelChoices(harness);
    const auto picker = agy ? picker_models(choices) : std::vector<PickerModel>{};
    auto launched = launched_model(harness, launchWords(entry->launch));
    QString from = launched.model.isEmpty() ? QString() : QStringLiteral("launch");
    if (launched.model.isEmpty() && !remoteCommand(entry->launch)) {
        // The CLI's own default, as this Mac's CLI has it.
        if (agy) {
            auto* transcript = qobject_cast<TranscriptModel*>(transcript_);
            const auto saved = transcript ? transcript->antigravityModelSetting() : QString();
            const auto split = transcript::split_level(saved);
            // "Gemini 4 Hydrogen (XHigh)" as the id of that family's level.
            QString chosen = split.model;
            for (const auto& model : picker)
                if (model.name == split.model) {
                    chosen = model.id;
                    for (const auto& level : model.levels)
                        if (level.effort == split.effort && !level.id.isEmpty())
                            chosen = level.id;
                }
            if (!chosen.isEmpty()) {
                launched = {.model = chosen, .effort = split.effort};
                from = QStringLiteral("settings");
            }
        }
        if (from.isEmpty() && !choices.empty()) {
            const auto preselected =
                std::find_if(choices.begin(), choices.end(),
                             [](const ModelChoice& model) { return model.isDefault; });
            const auto& model = preselected != choices.end() ? *preselected : choices.front();
            // Claude Code's "default" entry stands for the model it names.
            const auto named = model.id == QLatin1String("default") ? model.resolved : model.id;
            if (!named.isEmpty()) {
                launched.model = named;
                from = QStringLiteral("list");
            }
        }
    }
    if (from.isEmpty() && launched.effort.isEmpty())
        return {};
    QString resolved;
    for (const auto& model : choices)
        if (model.id == launched.model)
            resolved = model.resolved;
    // An agy model id names its level: that is its effort, and its file
    // reports the family by name.
    for (const auto& model : picker)
        for (const auto& level : model.levels)
            if (!level.id.isEmpty() && level.id == launched.model) {
                if (launched.effort.isEmpty())
                    launched.effort = level.effort;
                resolved = model.name;
            }
    return {{QStringLiteral("model"), launched.model},
            {QStringLiteral("effort"), launched.effort},
            {QStringLiteral("resolved"), resolved},
            {QStringLiteral("from"), from}};
}

QVariantList Workspace::availableHarnesses() const {
    QVariantList result;
    for (const auto& harness : harnesses()) {
        if (!harness.offered)
            continue;
        QVariantList models;
        // The new-agent form shows a CLI's first few (a configured list as
        // written); the visual view's picker (pickerModels) shows them all.
        const bool configured = !agent_defaults_.models.value(harness.id).isEmpty();
        if (harness.modelOption != HarnessModelOption::unsupported)
            for (const auto& model : modelChoices(harness.id)) {
                if (!configured && models.size() >= HarnessModels::kMostShown)
                    break;
                models.append(QVariantMap{{QStringLiteral("id"), model.id},
                                          {QStringLiteral("name"), model.name},
                                          {QStringLiteral("default"), model.isDefault}});
            }
        result.append(
            QVariantMap{{QStringLiteral("id"), harness.id},
                        {QStringLiteral("name"), harness.label},
                        {QStringLiteral("installed"), !harness_program(harness.id).isEmpty()},
                        {QStringLiteral("models"), models},
                        {QStringLiteral("modes"), harnessModes(harness.id)}});
    }
    return result;
}

QString Workspace::displayPath(const QString& directory) const {
    if (directory.isEmpty())
        return {};
    auto path = QDir::cleanPath(directory);
    const auto home = QDir::cleanPath(QDir::homePath());
    if (path == home)
        return QStringLiteral("~");
    if (path.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + path.mid(home.size());
    return path;
}

// QML positional API v1 requires QString arguments; role names and boundary validation are
// explicit. NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Workspace::resumeAgent(const QString& directory, const QString& title, const QString& harness,
                            const QString& conversation, const QString& mode,
                            const QString& prefill) {
    return !startAgent({.category = active_category_,
                        .directory = directory,
                        .title = title,
                        .harness = harness,
                        .machine = {},
                        .program = {},
                        .model = {},
                        .mode = mode,
                        .effort = {},
                        .select = true,
                        .resume = conversation,
                        .prefill = prefill})
                .isEmpty();
}
QStringList Workspace::sshMachines() const { return ssh_config_hosts(ssh_config_); }
bool Workspace::createAgent(const QString& directory, const QString& title, const QString& harness,
                            const QString& model, const QString& mode, const QString& machine,
                            bool named) {
    return !startAgent({.category = active_category_,
                        .directory = directory,
                        .title = title,
                        .harness = harness,
                        .machine = machine,
                        .program = {},
                        .model = model,
                        .mode = mode,
                        .effort = {},
                        .named = named,
                        .select = true,
                        .resume = {},
                        .prefill = {}})
                .isEmpty();
}
QVariantMap Workspace::agentPlace(const QString& id) const {
    const auto entry = agents_.constFind(id);
    if (entry == agents_.cend())
        return {};
    QString category;
    for (const auto& item : categories_)
        if (item.id == entry->category)
            category = item.name;
    const auto& launch = entry->launch;
    QString machine;
    QString place = displayPath(launch.directory);
    // Remote agents are `ssh [-o option]... -t <host> 'cd <folder> && ...'`.
    if (const auto remote = remoteCommand(launch)) {
        machine = remote->first;
        const auto& command = remote->second;
        const auto end = command.indexOf(QStringLiteral(" && "));
        place = machine + QLatin1Char(':') +
                (command.startsWith(QStringLiteral("cd ")) && end > 3 ? command.mid(3, end - 3)
                                                                      : QString());
    }
    return {{QStringLiteral("category"), category},
            {QStringLiteral("machine"), machine},
            {QStringLiteral("place"), place}};
}
QVariantMap Workspace::agentDefaults() const {
    QVariantMap machines;
    for (auto it = agent_defaults_.machineFolders.begin();
         it != agent_defaults_.machineFolders.end(); ++it)
        machines.insert(it.key(), it.value());
    return {{QStringLiteral("harness"), agent_defaults_.harness},
            {QStringLiteral("folder"), agent_defaults_.folder},
            {QStringLiteral("mode"), agent_defaults_.mode},
            {QStringLiteral("machines"), machines}};
}
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
std::optional<Workspace::ResumeLaunch> Workspace::agentLaunch(const AgentRequest& request) {
    const auto refuse = [this](const QString& message) -> std::optional<ResumeLaunch> {
        fail(message);
        return std::nullopt;
    };
    const auto* harness = find_harness(request.harness);
    if (!harness)
        return refuse(QStringLiteral("Unknown agent harness."));
    const auto& directory = request.directory;
    if (directory.isEmpty() || directory.size() > 4096 || directory.contains(QChar::Null) ||
        directory.contains(QLatin1Char('\n')))
        return refuse(QStringLiteral("Choose a project directory (at most 4096 characters)."));
    const auto& configured_models = agent_defaults_.models.value(request.harness);
    const bool configured_model = std::find(configured_models.begin(), configured_models.end(),
                                            request.model) != configured_models.end();
    if ((!validModel(request.model) && !configured_model) ||
        harness->modelArguments(request.model).isEmpty() != request.model.isEmpty())
        return refuse(QStringLiteral("This agent cannot take that model."));
    if (!request.mode.isEmpty() && modeArguments(request.harness, request.mode).isEmpty())
        return refuse(QStringLiteral("This agent has no such mode."));
    if (!request.effort.isEmpty() && effortArguments(request.harness, request.effort).isEmpty())
        return refuse(QStringLiteral("This agent cannot take that effort."));
    if (!request.resume.isEmpty() &&
        (!validConversation(request.resume) || harness->resumeOption.isEmpty()))
        return refuse(QStringLiteral("This agent cannot resume that conversation."));
    // The user's configured arguments, this agent's model, effort and mode,
    // then the conversation to resume.
    const auto approval =
        launch_mode(request, harness_arguments_.value(request.harness), agent_defaults_.mode);
    auto arguments = harness->defaultArguments() + harness_arguments_.value(request.harness);
    auto generated = harness->modelArguments(request.model) +
                     effortArguments(request.harness, request.effort) +
                     modeArguments(request.harness, approval);
    // Local agents get argv as is, so the text needs no quoting (Claude Code
    // 2.1.319 ignored its --prefill-b64 form when tried). The resume pair
    // must stay last.
    if (!request.prefill.isEmpty() && request.harness == QLatin1String("claude") &&
        request.machine.isEmpty())
        generated += QStringList{QStringLiteral("--prefill"), request.prefill};
    if (!request.resume.isEmpty())
        generated += QStringList{harness->resumeOption, request.resume};
    const auto literal = arguments.indexOf(QStringLiteral("--"));
    const auto insertion = literal < 0 ? arguments.size() : literal;
    const auto resume_index =
        request.resume.isEmpty() ? -1 : static_cast<int>(insertion + generated.size() - 2);
    if (literal < 0)
        arguments += generated;
    else
        arguments = arguments.first(literal) + generated + arguments.sliced(literal);
    if (!request.machine.isEmpty()) {
        std::optional<session::LaunchSpec> launch;
        const auto refusal = remoteLaunch(request, harness->command, arguments, launch);
        if (!refusal.isEmpty())
            return refuse(refusal);
        return launch ? std::optional<ResumeLaunch>(ResumeLaunch{*launch}) : std::nullopt;
    }
    const QString project =
        directory == QStringLiteral("~") || directory.startsWith(QStringLiteral("~/"))
            ? QDir::homePath() + directory.mid(1)
            : directory;
    if (!QFileInfo(project).isDir())
        return refuse(
            QStringLiteral("Choose an existing project directory (at most 4096 characters)."));
    const auto program = harness_program(harness->id);
    if (program.isEmpty())
        return refuse(
            QStringLiteral("%1 is not installed or is not available on PATH.").arg(harness->label));
    // Codex and Claude Code have service-side observers; other CLIs run as
    // plain terminal agents.
    const auto mode = launchMode(*harness);
    return ResumeLaunch{session::validate_launch({program, arguments, project, {100, 30}, mode}),
                        resume_index, request.resume};
}
QString Workspace::startAgent(const AgentRequest& request) {
    if (!mutableRegistry())
        return {};
    if (fixture_mode_)
        return failed(QStringLiteral("Agent launch is disabled in the preview fixture."));
    if (items_.size() >= 128 || !validName(request.title))
        return failed(QStringLiteral(
            "Use an agent name of 1–80 characters; at most 128 agents are supported."));
    if (std::none_of(categories_.begin(), categories_.end(),
                     [&](const auto& category) { return category.id == request.category; }))
        return failed(QStringLiteral("Unknown category."));
    try {
        const auto launch = agentLaunch(request);
        if (!launch)
            return {};
        return launchAgent(request, launch->launch, launch->managed_resume_index,
                           launch->managed_resume_identity);
    } catch (const std::exception& error) {
        return failed(QString::fromUtf8(error.what()));
    }
}
QString Workspace::launchAgent(const AgentRequest& request, const session::LaunchSpec& launch,
                               int managed_resume_index, const QString& managed_resume_identity) {
    // An explicit attach has no registry to record the agent in.
    if (storage_path_.isEmpty())
        return failed(QStringLiteral("Agent launch requires a persisted workspace."));
    try {
        auto id = newId();
        const auto endpoint = session::posix::prepare_endpoint(
            QDir(QFileInfo(storage_path_).absolutePath()).filePath(id + QStringLiteral(".sock")));
        auto item = std::make_unique<Agent>(request.title.trimmed(), launch.directory, QString{},
                                            QColor(QStringLiteral("#87cbac")), "");
        item->setAgentId(id);
        item->setHarnessId(request.harness);
        AgentRecord agent{request.category, endpoint, launch, request.harness};
        agent.managed_resume_index = managed_resume_index;
        agent.managed_resume_identity = managed_resume_identity;
        agent.named = request.named;
        // Provenance came from construction, never a search through literal
        // prompt arguments that happen to repeat the resume option.
        item->setStatusSource(statusSource(agent));
        prepareStart(agent, *item);
        const auto previous = checkpoint();
        agents_.insert(id, agent);
        items_.push_back(std::move(item));
        if (request.select)
            for (auto& category : categories_)
                if (category.id == request.category)
                    category.selected = id;
        restoreSelection();
        // Persist before starting a child, so a failed write cannot orphan a new agent.
        if (!save()) {
            items_.pop_back();
            rollback(previous);
            emit errorChanged();
            return {};
        }
        watch(items_.back().get());
        // Only this Mac's CLIs are updated first.
        if (!request.machine.isEmpty() || !deferForUpdate(id))
            items_.back()->startLive(endpoint, sized(agents_.value(id).launch),
                                     session::wire::AttachMode::create);
        changed();
        return id;
    } catch (const std::exception& error) {
        return failed(QString::fromUtf8(error.what()));
    }
}
QJsonObject Workspace::agentRecord(const AgentRecord& agent, const QString& id,
                                   const QString& title) {
    const auto resume = agent.launch.arguments.size() == 2 &&
                                agent.launch.arguments.front() == QStringLiteral("resume")
                            ? agent.launch.arguments.at(1)
                            : QString{};
    auto serialized = QJsonObject{{"id", id},
                                  {"title", title},
                                  {"category", agent.category},
                                  {"endpoint", agent.endpoint},
                                  {"program", agent.launch.program},
                                  {"harness", agent.harness},
                                  {"mode", agent.launch.agent == session::AgentMode::claude
                                               ? QStringLiteral("claude")
                                               : QString()},
                                  {"resumeThread", resume},
                                  {"arguments", QJsonArray::fromStringList(agent.launch.arguments)},
                                  {"directory", agent.launch.directory}};
    if (agent.named)
        serialized.insert(QStringLiteral("named"), true);
    if (agent.auto_title)
        serialized.insert(QStringLiteral("autoTitle"), true);
    if (!agent.conversation.isEmpty())
        serialized.insert(QStringLiteral("conversation"), agent.conversation);
    // Only a chosen view is written; earlier builds ignore the field.
    if (!agent.view.isEmpty())
        serialized.insert(QStringLiteral("view"), agent.view);
    const auto resume_option = resumeOption(agent.harness);
    if (agent.managed_resume_index >= 0 &&
        agent.managed_resume_index + 1 < agent.launch.arguments.size() &&
        !resume_option.isEmpty() &&
        agent.launch.arguments.at(agent.managed_resume_index) == resume_option &&
        agent.launch.arguments.at(agent.managed_resume_index + 1) == agent.managed_resume_identity)
        serialized.insert(QStringLiteral("managedResume"),
                          QJsonObject{{"index", agent.managed_resume_index},
                                      {"identity", agent.managed_resume_identity}});
    return serialized;
}
bool Workspace::save(const QString& renamedId, const QString& renamedTitle) {
    // Mutation callers publish failures only after restoring their previous state.
    const auto saveError = [this](const QString& message) {
        error_ = message;
        return false;
    };
    if (storage_path_.isEmpty())
        return true;
    if (storage_failed_)
        return saveError(
            QStringLiteral("Workspace registry could not be loaded; it has not been overwritten."));
    QJsonArray groups;
    for (const auto& category : categories_) {
        QJsonObject group{
            {"id", category.id}, {"name", category.name}, {"selected", category.selected}};
        // Only a chosen colour is written; earlier builds ignore the field.
        if (!category.color.isEmpty())
            group.insert(QStringLiteral("color"), category.color);
        groups.append(group);
    }
    QJsonArray agents;
    for (const auto& item : items_) {
        const auto entry = agents_.constFind(item->agentId());
        if (entry == agents_.cend())
            return saveError(QStringLiteral("Missing agent metadata."));
        agents.append(agentRecord(entry.value(), item->agentId(),
                                  item->agentId() == renamedId ? renamedTitle : item->title()));
    }
    for (const auto& kept : unreadable_agents_)
        agents.append(kept);
    QJsonObject root{{"version", 2},
                     {"activeCategory", active_category_},
                     {"categories", groups},
                     {"agents", agents}};
    // Agents closed whose processes have not yet ended (closeAgent); earlier
    // builds and the phone gateway ignore the list.
    QJsonArray closing;
    for (const auto& entry : closing_)
        closing.append(agentRecord(entry.record, entry.item->agentId(), entry.title));
    for (const auto& kept : unreadable_closing_)
        closing.append(kept);
    if (!closing.isEmpty())
        root.insert(QStringLiteral("closing"), closing);
    const auto data = QJsonDocument(root).toJson(QJsonDocument::Compact);
    if (data.size() > qint64{1024} * 1024)
        return saveError(QStringLiteral("Workspace metadata exceeds the 1 MiB limit."));
    QString failure;
    if (!session::posix::write_private_file(storage_path_, data, &failure))
        return saveError(QStringLiteral("Cannot save workspace: ") + failure);
    if (!error_.isEmpty())
        clearError();
    return true;
}
void Workspace::loadCategories(const QJsonArray& groups) {
    std::vector<Category> categories;
    QSet<QString> ids;
    for (const auto& value : groups) {
        const auto group = value.toObject();
        // A "tiles" layout an earlier lapis saved is ignored: the stage
        // shows the category's selected agent.
        Category category{group.value(QStringLiteral("id")).toString(),
                          group.value(QStringLiteral("name")).toString(),
                          group.value(QStringLiteral("selected")).toString()};
        if (!validName(category.id) || !validName(category.name) || category.selected.size() > 80 ||
            ids.contains(category.id))
            throw std::runtime_error("Invalid or duplicate category");
        // A colour is optional and never makes the registry unreadable: a
        // name this build does not know is kept (a later build's hue) and
        // shown as the position's colour; anything but a short name is dropped.
        if (const auto color = group.value(QStringLiteral("color")).toString();
            color.size() <= 32 && validName(color))
            category.color = color;
        ids.insert(category.id);
        categories.push_back(category);
    }
    categories_ = std::move(categories);
}
namespace {
// Hooks report a conversation at session start, before anything is saved; a
// conversation without a transcript cannot be resumed, so it starts fresh.
// CLIs whose storage is not known here are trusted to resume or say why not.
// Depth is fixed at three: YYYY/MM/DD, with no symlink traversal.
bool codexConversationSaved(const QDir& directory, const QString& conversation, int depth) {
    if (depth == 0) {
        QDirIterator rollouts(
            directory.path(),
            {QStringLiteral("rollout-*-") + conversation + QStringLiteral(".jsonl")},
            QDir::Files | QDir::NoSymLinks, QDirIterator::NoIteratorFlags);
        return rollouts.hasNext();
    }
    const auto pattern = QStringLiteral("[0-9]").repeated(depth == 3 ? 4 : 2);
    const auto folders =
        directory.entryList({pattern}, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                            QDir::Name | QDir::Reversed);
    return std::any_of(folders.begin(), folders.end(), [&](const QString& folder) {
        return codexConversationSaved(QDir(directory.filePath(folder)), conversation, depth - 1);
    });
}

// Whether a saved conversation resumes automatically. Codex and Claude report
// theirs to lapis's observer, which printed output cannot override; the other
// CLIs report theirs only through their session hook's terminal checkpoint.
// Records from before lapis recorded the source resume as they always did.
bool resumable(const session::ResumeRecord& record, const QString& harness) {
    if (record.source != session::ResumeSource::terminal)
        return true;
    return !session::observer_backed_agent(harness);
}

// Where Claude Code saved a conversation on this Mac: one folder per project
// under its projects directory. Empty when it has not saved one. The folder
// Claude Code names after `directory` (each character other than a letter or
// digit made a '-') is looked in first; `search` false looks only there.
// Positional contract; callers and tests pin the order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
QString claudeTranscript(const QString& conversation, const QString& directory = {},
                         bool search = true) {
    const QDir projects(
        qEnvironmentVariable("CLAUDE_CONFIG_DIR", QDir::homePath() + QStringLiteral("/.claude")) +
        QStringLiteral("/projects"));
    const auto transcript = conversation + QStringLiteral(".jsonl");
    if (!directory.isEmpty()) {
        QString folder = directory;
        for (auto& c : folder)
            if (!(c.isLetterOrNumber() && c.unicode() < 128))
                c = QLatin1Char('-');
        if (const auto path = projects.filePath(folder + QLatin1Char('/') + transcript);
            QFileInfo::exists(path))
            return path;
    }
    if (!search)
        return {};
    for (const auto& folder : projects.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const auto path = projects.filePath(folder + QLatin1Char('/') + transcript);
        if (QFileInfo::exists(path))
            return path;
    }
    return {};
}

// The rollout Codex saved a thread in, under sessions/YYYY/MM/DD (newest
// days first, no symlinks), or empty.
QString codexRollout(const QDir& directory, const QString& conversation, int depth) {
    if (depth == 0) {
        QDirIterator rollouts(
            directory.path(),
            {QStringLiteral("rollout-*-") + conversation + QStringLiteral(".jsonl")},
            QDir::Files | QDir::NoSymLinks, QDirIterator::NoIteratorFlags);
        return rollouts.hasNext() ? rollouts.next() : QString();
    }
    const auto pattern = QStringLiteral("[0-9]").repeated(depth == 3 ? 4 : 2);
    for (const auto& folder :
         directory.entryList({pattern}, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks,
                             QDir::Name | QDir::Reversed))
        if (auto found = codexRollout(QDir(directory.filePath(folder)), conversation, depth - 1);
            !found.isEmpty())
            return found;
    return {};
}

bool conversationSaved(const session::ResumeRecord& record) {
    const auto& conversation = record.session_id;
    if (record.agent == QLatin1String("claude"))
        return !claudeTranscript(conversation).isEmpty();
    if (record.agent == QLatin1String("codex")) {
        const QDir sessions(
            qEnvironmentVariable("CODEX_HOME", QDir::homePath() + QStringLiteral("/.codex")) +
            QStringLiteral("/sessions"));
        return codexConversationSaved(sessions, conversation, 3);
    }
    return true;
}

bool pinnedHarness(const QString& harness) {
    return harness == QLatin1String("agy") || harness == QLatin1String("codex");
}
// The CLIs whose thread on another machine is mirrored (remote_threads.hpp).
bool remoteThreadHarness(const QString& harness) {
    return harness == QLatin1String("claude") || harness == QLatin1String("agy");
}
bool uuidText(const QString& text) {
    return !text.isEmpty() && QUuid::fromString(text).toString(QUuid::WithoutBraces) == text &&
           text == text.toLower();
}
} // namespace
conversation_owner::Agent Workspace::conversationOwner(const QString& id) const {
    const auto& entry = *agents_.constFind(id);
    const auto record = session::read_resume_record(entry.endpoint);
    const bool recorded =
        record && record->agent == entry.harness && resumable(*record, entry.harness);
    auto known = recorded ? record->session_id : agentConversation(id);
    if (QUuid::fromString(known).isNull())
        known.clear();
    return {id, entry.harness, entry.launch.directory, entry.endpoint, known, recorded};
}
void Workspace::pinConversations() {
    if (fixture_mode_)
        return;
    QList<conversation_owner::Agent> owners;
    for (auto entry = agents_.cbegin(); entry != agents_.cend(); ++entry)
        if (pinnedHarness(entry->harness) && agentMachine(*entry).isEmpty())
            owners.append(conversationOwner(entry.key()));
    applyPins(conversation_owner::pins(owners));
}
void Workspace::applyPins(const QHash<QString, QString>& pins) {
    if (pins.isEmpty())
        return;
    for (auto pin = pins.cbegin(); pin != pins.cend(); ++pin)
        if (const auto entry = agents_.find(pin.key()); entry != agents_.end())
            entry->conversation = pin.value();
    // Kept in memory regardless; the registry carries it across restarts.
    if (storage_path_.isEmpty() || storage_failed_)
        return;
    const auto error = error_;
    if (!save()) {
        qWarning().noquote() << "Conversation pin not saved:" << error_;
        error_ = error;
    }
}
bool Workspace::visualSupported(const QString& id) const {
    const auto entry = agents_.constFind(id);
    if (entry == agents_.cend())
        return false;
    if (!agentMachine(*entry).isEmpty())
        return remoteThreadHarness(entry->harness) && remote_threads_ != nullptr &&
               remote_threads_->supported(id);
    return entry->harness == QLatin1String("claude") || pinnedHarness(entry->harness);
}
QString Workspace::agentView(const QString& id) const {
    const auto entry = agents_.constFind(id);
    return entry == agents_.cend() ? QString() : entry->view;
}
// An agent ID and its view name; declared in workspace.hpp.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool Workspace::setAgentView(const QString& id, const QString& view) {
    const auto entry = agents_.find(id);
    if (entry == agents_.end() ||
        !(view.isEmpty() || view == QLatin1String("thread") || view == QLatin1String("terminal")))
        return false;
    if (entry->view == view)
        return true;
    if (!mutableRegistry())
        return false;
    const auto was = entry->view;
    entry->view = view;
    if (!save()) {
        entry->view = was;
        emit errorChanged();
        return false;
    }
    emit viewChanged(id);
    return true;
}
bool Workspace::remoteAgent(const QString& id) const {
    const auto entry = agents_.constFind(id);
    return entry != agents_.cend() && !agentMachine(*entry).isEmpty();
}
std::optional<RemoteThreads::Target> Workspace::remoteTarget(const QString& id) const {
    const auto entry = agents_.constFind(id);
    if (entry == agents_.cend() || !remoteThreadHarness(entry->harness))
        return std::nullopt;
    const auto remote = remoteCommand(entry->launch);
    if (!remote)
        return std::nullopt;
    auto conversation = agentConversation(id);
    if (entry->harness == QLatin1String("agy") && !uuidText(conversation)) {
        // agy names its conversation only when lapis resumed one
        // (`--conversation <id>`); otherwise the helper finds it there.
        conversation.clear();
        const auto words = launchWords(entry->launch);
        if (const auto at = words.indexOf(QStringLiteral("--conversation"));
            at >= 0 && at + 1 < words.size() && uuidText(words.at(at + 1)))
            conversation = words.at(at + 1);
    }
    return RemoteThreads::Target{remote->first, remoteCommandFolder(remote->second), conversation,
                                 entry->launch.program, entry->harness};
}
QString Workspace::visualUnavailable(const QString& id) const {
    const auto entry = agents_.constFind(id);
    if (entry == agents_.cend() || agentMachine(*entry).isEmpty())
        return {};
    if (!remoteThreadHarness(entry->harness))
        return QStringLiteral("On another machine only Claude Code and Antigravity show as a "
                              "thread");
    if (remote_threads_ == nullptr)
        return QStringLiteral("This window keeps no remote threads");
    return remote_threads_->unavailable(id);
}
QVariantMap Workspace::remoteThreadState(const QString& id) const {
    return remote_threads_ != nullptr && remoteAgent(id) ? remote_threads_->state(id)
                                                         : QVariantMap{};
}
QString Workspace::visualFolder(const QString& id) const {
    const auto entry = agents_.constFind(id);
    if (entry == agents_.cend())
        return {};
    if (const auto remote = remoteCommand(entry->launch))
        return remoteCommandFolder(remote->second);
    return entry->launch.directory;
}
QVariantMap Workspace::uploadAttachment(const QString& id, const QString& local) {
    if (remote_threads_ == nullptr || !remoteAgent(id))
        return {{QStringLiteral("error"), QStringLiteral("This agent is on this Mac.")}};
    QString error;
    const auto token = remote_threads_->upload(id, local, &error);
    if (token.isEmpty())
        return {{QStringLiteral("error"), error}};
    return {{QStringLiteral("token"), token}};
}
void Workspace::setupRemoteThreads() {
    if (fixture_mode_ || storage_path_.isEmpty())
        return;
    const auto runtime = QFileInfo(storage_path_).absolutePath();
    remote_threads_ = new RemoteThreads(
        runtime, [this](const QString& agent) { return remoteTarget(agent); }, this);
    connect(remote_threads_, &RemoteThreads::changed, this, &Workspace::remoteThreadChanged);
    connect(remote_threads_, &RemoteThreads::uploadProgress, this, &Workspace::attachmentProgress);
    connect(remote_threads_, &RemoteThreads::uploadFinished, this, &Workspace::attachmentUploaded);
    auto* transcript = qobject_cast<TranscriptModel*>(transcript_);
    const auto mirrors = QDir(runtime).filePath(QStringLiteral("remote")) + QLatin1Char('/');
    transcript->setRemoteCheck([this, mirrors](const QString& agent, const QString& path) {
        return (!agent.isEmpty() && remoteAgent(agent)) || path.startsWith(mirrors);
    });
    connect(transcript, &TranscriptModel::pathChanged, this, [this, transcript] {
        remote_threads_->setShown(transcript->shown().value(QStringLiteral("agent")).toString());
    });
}
void Workspace::setRemoteCacheMB(int mb) {
    if (remote_threads_ != nullptr)
        remote_threads_->setCacheLimit(qint64{std::max(0, mb)} * 1024 * 1024);
}
QString Workspace::conversationFile(const QString& id) {
    if (fixture_mode_)
        return fixture_files_.value(id);
    if (remoteAgent(id))
        return remote_threads_ != nullptr && remoteThreadHarness(agents_.value(id).harness)
                   ? remote_threads_->file(id)
                   : QString();
    if (!visualSupported(id))
        return {};
    const auto& harness = agents_.constFind(id)->harness;
    if (pinnedHarness(harness)) {
        // Codex names its conversation when its first turn ends; agy never
        // does. Until then the agent's own process says which it writes, and
        // that choice is pinned (conversation_owner.hpp). An agent with none
        // yet is placed among all of them, so no two take one conversation.
        if (const auto owner = conversationOwner(id); owner.known.isEmpty())
            pinConversations();
        else if (!owner.recorded)
            if (const auto held =
                    conversation_owner::held_conversation(harness, owner.endpoint, owner.known);
                !held.isEmpty() && held != owner.known)
                pinConversations();
    }
    return knownConversationFile(id);
}
QString Workspace::knownConversationFile(const QString& id) {
    // A remote agent's thread is mirrored only while shown (conversationFile).
    if (remoteAgent(id) || !visualSupported(id))
        return {};
    const auto entry = agents_.constFind(id);
    const auto& harness = entry->harness;
    const bool codex = harness == QLatin1String("codex");
    const auto conversation = agentConversation(id);
    // A conversation id is a UUID; anything else never names a file.
    if (QUuid::fromString(conversation).isNull())
        return {};
    if (harness == QLatin1String("claude")) {
        // Transcripts never move either; a cached one is checked to exist.
        // One not saved yet is looked for again as the view asks (every
        // two seconds), searching every project folder at most every 30.
        auto path = claude_paths_.value(conversation);
        if (!path.isEmpty() && QFileInfo::exists(path))
            return path;
        const auto now = QDateTime::currentMSecsSinceEpoch();
        const auto searched = claude_searched_.value(conversation, -1);
        const bool broad_search = searched < 0 || now - searched > 30'000;
        path = claudeTranscript(conversation, entry->launch.directory, broad_search);
        if (broad_search)
            claude_searched_.insert(conversation, now);
        if (!path.isEmpty())
            claude_paths_.insert(conversation, path);
        return path;
    }
    if (!codex)
        return conversation_owner::antigravity_transcript(conversation);
    // Rollouts never move, so a thread's path is looked up once.
    auto path = rollout_paths_.value(conversation);
    if (path.isEmpty() || !QFileInfo::exists(path)) {
        path = codexRollout(QDir(conversation_owner::codex_home() + QStringLiteral("/sessions")),
                            conversation, 3);
        if (!path.isEmpty())
            rollout_paths_.insert(conversation, path);
    }
    return path;
}
void Workspace::setVisualKeep(int mb, int threads, bool ahead) {
    auto* transcript = qobject_cast<TranscriptModel*>(transcript_);
    transcript->setBudget(qint64{mb} * 1024 * 1024, threads);
    // Once a run: a few seconds after launch, or after every agent is
    // switched to show as a thread.
    if (!ahead || warm_scheduled_ || fixture_mode_ || headless_)
        return;
    warm_scheduled_ = true;
    QTimer::singleShot(4000, this, [this] { warmThreads(); });
}

void Workspace::warmThreads() {
    // Only conversations already known: the pin timer places the rest, and
    // reading ahead must not search every agent's processes in one go.
    QList<std::pair<qint64, QString>> found;
    for (auto entry = agents_.cbegin(); entry != agents_.cend(); ++entry) {
        const auto path = knownConversationFile(entry.key());
        if (!path.isEmpty())
            found.append({QFileInfo(path).lastModified().toMSecsSinceEpoch(), path});
    }
    std::ranges::sort(found, [](const auto& a, const auto& b) { return a.first > b.first; });
    QStringList paths;
    for (const auto& [modified, path] : found)
        paths << path;
    qobject_cast<TranscriptModel*>(transcript_)->warm(paths);
}

// Positional contract; callers and tests pin the order.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
QString Workspace::forkConversation(const QString& id, const QString& record, bool before) const {
    // A fork copies Claude Code's own records; other CLIs' files differ.
    const auto entry = agents_.constFind(id);
    if (entry == agents_.cend() || entry->harness != QLatin1String("claude") ||
        !agentMachine(*entry).isEmpty() || QUuid::fromString(agentConversation(id)).isNull())
        return {};
    const auto source = claudeTranscript(agentConversation(id));
    if (source.isEmpty() || QUuid::fromString(record).isNull())
        return {};
    QFile in(source);
    if (!in.open(QIODevice::ReadOnly))
        return {};
    // A fork is a copy of the conversation up to the record, under a new id,
    // beside the original: what Claude Code's own fork writes.
    auto fork = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto original = agentConversation(id);
    const auto marker = QStringLiteral("\"uuid\":\"%1\"").arg(record).toUtf8();
    QByteArray out;
    bool found = false;
    while (!in.atEnd()) {
        auto line = in.readLine();
        if (!line.endsWith('\n'))
            break; // a record the CLI is still writing
        const bool here = line.contains(marker);
        if (here && before) {
            found = true;
            break;
        }
        line.replace(QStringLiteral("\"sessionId\":\"%1\"").arg(original).toUtf8(),
                     QStringLiteral("\"sessionId\":\"%1\"").arg(fork).toUtf8());
        out += line;
        if (here) {
            found = true;
            break;
        }
    }
    if (!found || out.isEmpty())
        return {};
    QSaveFile file(QFileInfo(source).dir().filePath(fork + QStringLiteral(".jsonl")));
    if (!file.open(QIODevice::WriteOnly) || file.write(out) != out.size() || !file.commit())
        return {};
    return fork;
}

QString Workspace::agentFolder(const QString& id) const {
    const auto entry = agents_.constFind(id);
    return entry == agents_.cend() ? QString() : entry->launch.directory;
}

// Restart an ended or unreachable agent in its card, resuming its conversation.
bool Workspace::restartAgent(const QString& id) {
    if (!mutableRegistry())
        return false;
    if (fixture_mode_ || storage_path_.isEmpty())
        return fail(QStringLiteral("Restart requires a persisted workspace."));
    const auto entry = agents_.find(id);
    auto* item = agent(id);
    if (entry == agents_.end() || item == nullptr)
        return fail(QStringLiteral("Unknown agent."));
    if (item->closing())
        return fail(QStringLiteral("This agent is still closing."));
    if (serviceRunning(entry->endpoint))
        return fail(QStringLiteral("This agent is still running."));
    if (cli_updates_.value(entry->harness).starts.contains(id))
        return fail(QStringLiteral("This agent is already waiting for its CLI update."));
    QString diagnostic;
    const auto launch = restoredLaunch(*entry, &diagnostic);
    if (!launch)
        return fail(diagnostic.isEmpty()
                        ? QStringLiteral("This agent's program or folder is no longer available.")
                        : diagnostic);
    const auto previous = checkpoint();
    entry->launch = launch->launch;
    entry->managed_resume_index = launch->managed_resume_index;
    entry->managed_resume_identity = launch->managed_resume_identity;
    prepareStart(*entry, *item);
    if (!save()) {
        rollback(previous);
        emit errorChanged();
        return false;
    }
    item->startLive(entry->endpoint, sized(entry->launch), session::wire::AttachMode::create);
    return true;
}
void Workspace::setLaunchSize(QSize size) {
    if (size.width() <= 0 || size.height() <= 0 || size.width() > 0xffff ||
        size.height() > 0xffff ||
        qint64{size.width()} * size.height() > qint64{session::wire::max_cells})
        return;
    launch_size_ = session::TerminalSize{static_cast<std::uint16_t>(size.width()),
                                         static_cast<std::uint16_t>(size.height())};
    if (!unsized_starts_.empty())
        startUnsized();
    queueBackgroundFits();
}
void Workspace::queueBackgroundFits() {
    if (fixture_mode_ || headless_ || !launch_size_)
        return;
    // The newest grid replaces any fits still waiting; the focused agent is
    // sized by the stage itself.
    background_fits_.clear();
    const auto* focused = focusedAgent();
    for (const auto& item : items_)
        if (item && item.get() != focused && item->live())
            background_fits_.emplace_back(item.get());
    if (background_fits_.empty()) {
        background_fit_timer_.stop();
        return;
    }
    if (!background_fit_timer_.isActive()) {
        background_fit_timer_.setSingleShot(true);
        connect(&background_fit_timer_, &QTimer::timeout, this, &Workspace::fitNextInBackground,
                Qt::UniqueConnection);
        // The stage's own resize goes first.
        background_fit_timer_.start(background_fit_interval_ms);
    }
}
void Workspace::fitNextInBackground() {
    if (!launch_size_)
        return;
    const auto* focused = focusedAgent();
    while (!background_fits_.empty()) {
        const QPointer<Agent> next = background_fits_.front();
        background_fits_.erase(background_fits_.begin());
        // One resize, then the next one later; an agent already at the grid
        // (or held by a phone) costs no wait.
        if (next && next != focused && next->live() && next->fitTerminalInBackground(*launch_size_))
            break;
    }
    if (!background_fits_.empty())
        background_fit_timer_.start(background_fit_interval_ms);
}
void Workspace::startUnsized() {
    unsized_timer_.stop();
    auto starts = std::exchange(unsized_starts_, {});
    for (const auto& start : starts)
        if (start.document)
            start.document->startLive(start.endpoint, sized(start.launch),
                                      session::wire::AttachMode::create);
}
session::LaunchSpec Workspace::sized(session::LaunchSpec launch) const {
    if (launch_size_)
        launch.size = *launch_size_;
    return launch;
}
// An ssh process exiting 255 is treated as a possible dropped connection;
// a remote command exiting 255 is indistinguishable and follows the same
// bounded retry path. Retry after increasing waits, resuming the conversation.
// Only launches that resume (see
// remoteLaunch) reconnect; a fresh start would lose the screen for nothing.
// An agent that never stayed connected, such as one with a mistyped host,
// stays ended.
int Workspace::reloadAgent(const QString& id) { return reloadAgents({id}); }
int Workspace::reloadCategory() {
    QStringList ids;
    for (const auto& item : items_)
        if (agents_.value(item->agentId()).category == active_category_)
            ids << item->agentId();
    return reloadAgents(ids);
}
int Workspace::reloadAll() {
    QStringList ids;
    for (const auto& item : items_)
        ids << item->agentId();
    return reloadAgents(ids);
}
Workspace::ReloadResult Workspace::requestReload(const QString& id) {
    auto* item = agent(id);
    const auto entry = agents_.constFind(id);
    if (item == nullptr || entry == agents_.cend())
        return {ReloadOutcome::failed, QStringLiteral("Unknown agent.")};
    if (item->closing() || reloading_.contains(id))
        return {ReloadOutcome::failed,
                QStringLiteral("%1 is already closing or reloading.").arg(item->title())};
    const auto remote = remoteCommand(entry->launch);
    if (remote && !remoteConversation().match(remote->second).hasMatch())
        return {ReloadOutcome::kept, {}};
    if (!serviceRunning(entry->endpoint))
        return restartAgent(id) ? ReloadResult{ReloadOutcome::requested, {}}
                                : ReloadResult{ReloadOutcome::failed, error_};
    if (!item->terminate())
        return {ReloadOutcome::failed,
                QStringLiteral("Could not request a reload for %1. Reconnect agent "
                               "from Commands, then try again.")
                    .arg(item->title())};
    // Its CLI ends; finishReload starts it again once the session says so.
    reloading_.insert(id);
    return {ReloadOutcome::requested, {}};
}
int Workspace::reloadAgents(const QStringList& ids) {
    if (!mutableRegistry())
        return 0;
    if (!error_.isEmpty())
        clearError();
    int reloaded = 0;
    int kept = 0;
    int failed = 0;
    QString first_failure;
    for (const auto& id : ids) {
        const auto result = requestReload(id);
        switch (result.outcome) {
        case ReloadOutcome::requested:
            ++reloaded;
            break;
        case ReloadOutcome::kept:
            ++kept;
            break;
        case ReloadOutcome::failed:
            ++failed;
            if (first_failure.isEmpty())
                first_failure = result.diagnostic;
            break;
        }
    }
    QStringList diagnostics;
    if (kept > 0)
        diagnostics
            << (kept == 1 && ids.size() == 1
                    ? QStringLiteral("This agent on another machine started before lapis could "
                                     "name its conversation, so reloading it would start a new "
                                     "one. Use /resume inside it, or start it again from the "
                                     "new-agent form.")
                : kept == 1
                    ? QStringLiteral("An agent on another machine was left running: it started "
                                     "before lapis could name its conversation.")
                    : QStringLiteral("%1 agents on other machines were left running: they started "
                                     "before lapis could name their conversations.")
                          .arg(kept));
    // A successful restart saves the registry and clears error_. Retain batch
    // failures separately so later successes cannot erase their diagnostics.
    if (failed > 0)
        diagnostics << (failed == 1 ? first_failure
                                    : QStringLiteral("%1 agents could not reload. %2")
                                          .arg(failed)
                                          .arg(first_failure));
    if (!diagnostics.isEmpty())
        fail(diagnostics.join(QLatin1Char('\n')));
    return reloaded;
}
void Workspace::finishReload(const QString& id, int waits) {
    if (!reloading_.contains(id))
        return;
    auto* item = agent(id);
    const auto entry = agents_.constFind(id);
    if (item == nullptr || entry == agents_.cend()) {
        reloading_.remove(id);
        return;
    }
    const auto state = item->connectionState();
    if (state == QLatin1String("disconnected") || state == QLatin1String("replaced")) {
        reloading_.remove(id);
        fail(QStringLiteral("Reload stopped because %1 lost its session connection. "
                            "Reconnect agent from Commands, then try again.")
                 .arg(item->title()));
        return;
    }
    if (state != QLatin1String("ended"))
        return;
    // The session reports its end just before its service exits.
    if (serviceRunning(entry->endpoint)) {
        if (waits > 0) {
            QTimer::singleShot(100, this, [this, id, waits] { finishReload(id, waits - 1); });
        } else {
            reloading_.remove(id);
            fail(QStringLiteral("%1's session service did not stop in time for reload. "
                                "Try again after it exits.")
                     .arg(item->title()));
        }
        return;
    }
    reloading_.remove(id);
    restartAgent(id);
}
QString Workspace::agentMachine(const AgentRecord& agent) {
    const auto remote = remoteCommand(agent.launch);
    return remote ? remote->first : QString();
}
void Workspace::prepareStart(AgentRecord& agent, Agent& item) {
    QHash<QString, QString> environment;
    // Charts a local agent draws follow the visual view's theme: matplotlib
    // reads the style lapis writes, and other plotting code can read the
    // palette. Only once the view has written one, and never over a
    // MATPLOTLIBRC the person set.
    const auto charts = transcript::chart_style_folder();
    if (!remoteCommand(agent.launch) && QFile::exists(charts + QStringLiteral("/matplotlibrc")) &&
        qEnvironmentVariableIsEmpty("MATPLOTLIBRC")) {
        environment.insert(QStringLiteral("MATPLOTLIBRC"), charts);
        environment.insert(QStringLiteral("LAPIS_CHART_PALETTE"),
                           charts + QStringLiteral("/palette.json"));
    }
    if (agent.harness == QLatin1String("omp") && !remoteCommand(agent.launch)) {
        const auto overlay = omp_overlay(QFileInfo(storage_path_).absolutePath());
        if (!overlay.isEmpty()) {
            // Append to a user's overlays rather than replace them.
            const auto existing = qEnvironmentVariable("PI_CONFIG_FILES");
            environment.insert(QStringLiteral("PI_CONFIG_FILES"),
                               existing.isEmpty() ? overlay
                                                  : existing + QDir::listSeparator() + overlay);
            environment.insert(QStringLiteral("LAPIS_HOOK_NONCE"), hook_nonce());
        }
    }
    if (remoteCommand(agent.launch))
        agent.launch.arguments.last().remove(retiredPlanPreamble());
    item.setServiceEnvironment(std::move(environment));
}
void Workspace::reconnectIfDropped(const QString& id) {
    using namespace std::chrono_literals;
    if (reloading_.contains(id))
        return;                 // ssh ends 255 when lapis ends it for a reload too
    constexpr auto held = 3min; // a reconnect that lasted this long worked
    // A machine that has worked keeps being retried: the network may be down
    // for hours (a laptop asleep, or offline) and the agent should come back
    // on its own once it returns. A network change retries at once.
    constexpr std::array waits{2s, 5s, 10s, 20s, 30s, 60s};
    auto* item = agent(id);
    const auto entry = agents_.constFind(id);
    if (item == nullptr || entry == agents_.cend())
        return;
    const auto remote = remoteCommand(entry->launch);
    if (!remote || !remoteConversation().match(remote->second).hasMatch())
        return;
    auto& attempts = reconnects_[id];
    if (item->connectionState() == QLatin1String("ready")) {
        if (!attempts.ready.isValid())
            attempts.ready.start();
        return;
    }
    if (item->connectionState() != QLatin1String("ended") || item->closing() ||
        item->activity() != QLatin1String("Process exited (255)"))
        return;
    const std::chrono::milliseconds lasted{attempts.ready.isValid() ? attempts.ready.elapsed() : 0};
    attempts.ready.invalidate();
    if (lasted >= reconnect_first_hold_)
        worked_remotely_.insert(id);
    if (!attempts.since.isValid() || lasted >= held) {
        // It never worked (a mistyped host, say), unless it worked before
        // this window: a restored agent whose first attempt ran before the
        // network was up after login.
        if (!worked_remotely_.contains(id))
            return;
        attempts.since.start();
        attempts.count = 0;
    }
    const std::chrono::milliseconds wait =
        reconnect_wait_.value_or(waits.at(std::min<std::size_t>(attempts.count, waits.size() - 1)));
    ++attempts.count;
    const auto generation = ++attempts.generation;
    item->setActivity(QStringLiteral("Connection to %1 lost. Reconnecting in %2 s.")
                          .arg(remote->first)
                          .arg(std::chrono::ceil<std::chrono::seconds>(wait).count()));
    QTimer::singleShot(wait, this, [this, id, generation] {
        auto* again = agent(id);
        const auto entry = agents_.constFind(id);
        if (again == nullptr || entry == agents_.cend() ||
            reconnects_.value(id).generation != generation || again->closing() ||
            again->connectionState() != QLatin1String("ended") || serviceRunning(entry->endpoint))
            return;
        restartAgent(id);
    });
}
// A view that lost its own service while the service still runs attaches
// again: under load (every agent restoring at login) the service's
// ready-acknowledgement window can pass before this window answers, and the
// socket can close mid-handshake. Retries back off and continue while the
// service answers; an ended service is restartAgent's and
// reconnectIfDropped's.
void Workspace::reattachIfDisconnected(const QString& id) {
    using namespace std::chrono_literals;
    constexpr std::array waits{1s, 2s, 5s, 10s, 30s};
    auto* item = agent(id);
    if (item == nullptr || fixture_mode_ || headless_ || !agents_.contains(id))
        return;
    auto& attempts = reattaches_[id];
    const auto& state = item->connectionState();
    if (state == QLatin1String("ready")) {
        attempts.count = 0;
        attempts.was_ready = true;
        attempts.discovered = false;
        return;
    }
    if (item->closing())
        return;
    bool discover = false;
    if (state == QLatin1String("replaced")) {
        // Another view took over a ready session: leave it there.
        if (std::exchange(attempts.was_ready, false))
            return;
        // Refused before it was ever ready here: the saved identity is
        // stale, as when a service started for this card was not yet
        // confirmed when its attachment timed out. The launch fingerprint
        // still authenticates discovery; try it once.
        if (attempts.discovered)
            return;
        discover = true;
    } else if (state != QLatin1String("disconnected")) {
        return;
    }
    const std::chrono::milliseconds wait =
        reconnect_wait_.value_or(waits.at(std::min<std::size_t>(attempts.count, waits.size() - 1)));
    ++attempts.count;
    const auto generation = ++attempts.generation;
    QTimer::singleShot(wait, this, [this, id, generation, discover] {
        auto* again = agent(id);
        const auto entry = agents_.constFind(id);
        if (again == nullptr || entry == agents_.cend() ||
            reattaches_.value(id).generation != generation || again->closing() ||
            (again->connectionState() != QLatin1String("disconnected") &&
             again->connectionState() != QLatin1String("replaced")))
            return;
        if (!serviceRunning(entry->endpoint)) {
            // Its service ended before this window attached: an ssh that
            // failed at once, as before the network is up after login. A
            // remote agent that worked before starts again, resuming.
            const auto remote = remoteCommand(entry->launch);
            if (!discover && remote && worked_remotely_.contains(id) &&
                remoteConversation().match(remote->second).hasMatch())
                restartAgent(id);
            return;
        }
        if (discover) {
            reattaches_[id].discovered = true;
            again->discoverSession();
        } else {
            again->reconnect();
        }
    });
}
// Switching networks (Ethernet, Wi-Fi, a phone's hotspot) or coming back
// online retries every agent waiting to reconnect at once, after a short
// settle for routes and overlay networks, instead of at its next backoff.
void Workspace::watchNetwork() {
    if (!QNetworkInformation::loadBackendByFeatures(QNetworkInformation::Feature::Reachability))
        return;
    auto* network = QNetworkInformation::instance();
    network_settle_.setSingleShot(true);
    network_settle_.setInterval(3000);
    connect(&network_settle_, &QTimer::timeout, this, [this] { retryConnectionsNow(); });
    connect(network, &QNetworkInformation::reachabilityChanged, this,
            [this](QNetworkInformation::Reachability reachability) {
                if (reachability == QNetworkInformation::Reachability::Online ||
                    reachability == QNetworkInformation::Reachability::Site)
                    network_settle_.start();
            });
    connect(network, &QNetworkInformation::transportMediumChanged, this,
            [this] { network_settle_.start(); });
}
void Workspace::retryConnectionsNow() {
    for (const auto& item : items_) {
        const auto id = item->agentId();
        const auto entry = agents_.constFind(id);
        if (entry == agents_.cend() || item->closing())
            continue;
        const auto& state = item->connectionState();
        if (state == QLatin1String("ended") && reconnects_.value(id).since.isValid() &&
            remoteCommand(entry->launch) && !serviceRunning(entry->endpoint)) {
            ++reconnects_[id].generation; // cancels the pending backoff
            reconnects_[id].count = 0;
            qInfo().noquote() << "Network changed; reconnecting" << item->title();
            restartAgent(id);
        } else if (state == QLatin1String("disconnected")) {
            const bool running = serviceRunning(entry->endpoint);
            if (!running && !(remoteCommand(entry->launch) && worked_remotely_.contains(id)))
                continue;
            ++reattaches_[id].generation;
            reattaches_[id].count = 0;
            if (running)
                item->reconnect();
            else
                restartAgent(id);
        }
    }
}
bool Workspace::serviceRunning(const QString& endpoint) {
    if (!QFileInfo::exists(endpoint))
        return false;
    QLocalSocket probe;
    probe.connectToServer(endpoint);
    if (probe.waitForConnected(250)) {
        probe.abort();
        return true;
    }
    // Only a refused or missing endpoint proves the service is gone.
    return probe.error() != QLocalSocket::ConnectionRefusedError &&
           probe.error() != QLocalSocket::ServerNotFoundError;
}
void Workspace::applyStartupDefaults(const AgentRecord& agent, ResumeLaunch& plan) {
    // This function is used only after `serviceRunning()` proved the old
    // service is gone. Reattach keeps the recorded launch untouched.
    if (agent.harness == QLatin1String("grok") &&
        QFileInfo(plan.launch.program).fileName() == QLatin1String("grok")) {
        const auto& arguments = plan.launch.arguments;
        const auto separator =
            std::find(arguments.cbegin(), arguments.cend(), QStringLiteral("--"));
        const bool explicit_screen =
            std::any_of(arguments.cbegin(), separator, [](const QString& argument) {
                return argument == QLatin1String("--fullscreen") ||
                       argument == QLatin1String("--no-fullscreen") ||
                       argument.startsWith(QLatin1String("--fullscreen="));
            });
        if (!explicit_screen && arguments.size() < max_saved_arguments) {
            plan.launch.arguments.prepend(QStringLiteral("--fullscreen"));
            if (plan.managed_resume_index >= 0)
                ++plan.managed_resume_index;
        } else if (!explicit_screen) {
            qWarning() << "Grok fullscreen default not added: saved argument limit reached";
        }
    }
    if (agent.harness == QLatin1String("codex")) {
        applyCodexStartupDefault(plan.launch, plan.managed_resume_index);
    }
}

// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
auto Workspace::restoredLaunch(const AgentRecord& agent, QString* diagnostic)
    -> std::optional<ResumeLaunch> {
    try {
        auto launch = agent.launch;
        // Relocate a CLI whose recorded binary disappeared; never turn a saved
        // transport such as ssh into the harness program while keeping its argv.
        if (const auto* harness = find_harness(agent.harness);
            harness && QFileInfo(launch.program).fileName() == harness->command &&
            !QFileInfo(launch.program).isExecutable())
            launch.program = harness_program(harness->id);
        addRemoteOptions(launch);
        addRemoteHooks(launch, agent.harness);
        if (launch.program.isEmpty() || !QFileInfo(launch.directory).isDir())
            return std::nullopt;
        const auto option = resumeOption(agent.harness);
        ResumeLaunch plan{std::move(launch), agent.managed_resume_index,
                          agent.managed_resume_identity};
        auto record = session::read_resume_record(agent.endpoint);
        // A remote Claude Code agent resumes the session its hooks last
        // reported, by rewriting the id its command names; nothing is added
        // to ssh's own arguments, and nothing is checked on this Mac's disk
        // (the command looks for the transcript on that machine).
        if (remoteCommand(plan.launch)) {
            if (agent.harness == QLatin1String("claude") && record &&
                record->agent == agent.harness && record->source != session::ResumeSource::terminal)
                followRemoteConversation(plan.launch.arguments.last(), record->session_id);
            applyStartupDefaults(agent, plan);
            plan.launch = session::validate_launch(plan.launch);
            return plan;
        }
        // With no record from the CLI, the conversation lapis pinned from the
        // agent's own process (an agy agent's, always) is the one to resume.
        if (!record && !agent.conversation.isEmpty())
            record = session::ResumeRecord{agent.harness, agent.conversation,
                                           session::ResumeSource::legacy};
        if (record && !resumable(*record, agent.harness)) {
            // Retire only a proven lapis-owned pair. Explicit user arguments stay
            // authoritative, including when old derived metadata no longer matches.
            const auto index = plan.managed_resume_index;
            if (managedResumeMatches(plan.launch.arguments, index, option,
                                     plan.managed_resume_identity)) {
                plan.launch.arguments.remove(index, 2);
                plan.managed_resume_index = -1;
                plan.managed_resume_identity.clear();
            }
            qWarning().noquote()
                << "Automatic resume skipped: printed checkpoint cannot authorize resume for"
                << agent.harness;
        }
        if (!option.isEmpty() && record && resumable(*record, agent.harness) &&
            record->agent == agent.harness && conversationSaved(*record)) {
            if (plan.managed_resume_index >= 0) {
                // Replace only the pair whose provenance the registry recorded.
                // A newer service checkpoint, including one after /clear, wins.
                if (managedResumeMatches(plan.launch.arguments, plan.managed_resume_index, option,
                                         plan.managed_resume_identity)) {
                    plan.launch.arguments[plan.managed_resume_index + 1] = record->session_id;
                    plan.managed_resume_identity = record->session_id;
                }
            } else if (std::none_of(plan.launch.arguments.cbegin(), plan.launch.arguments.cend(),
                                    [&option](const QString& argument) {
                                        return argument == option ||
                                               (option.startsWith(QLatin1Char('-')) &&
                                                argument.startsWith(option + QLatin1Char('=')));
                                    })) {
                // savedArguments() is the durable limit; an uncounted append must
                // not turn a loadable registry into one the next startup rejects.
                if (plan.launch.arguments.size() + 2 > max_saved_arguments) {
                    qWarning().noquote() << "Resume record not added: saved launch already has"
                                         << plan.launch.arguments.size() << "arguments";
                } else {
                    // No provenance means any matching argument is user-owned. Add a
                    // managed pair only when the user supplied no such option at all.
                    plan.managed_resume_index = static_cast<int>(plan.launch.arguments.size());
                    plan.managed_resume_identity = record->session_id;
                    plan.launch.arguments += QStringList{option, record->session_id};
                }
            }
        }
        applyStartupDefaults(agent, plan);
        plan.launch = session::validate_launch(plan.launch);
        return plan;
    } catch (const std::exception& error) {
        qWarning().noquote() << "Agent restart rejected:" << error.what();
        if (diagnostic)
            *diagnostic = QString::fromUtf8(error.what());
        return std::nullopt;
    }
}
QStringList Workspace::savedArguments(const QJsonValue& value) {
    const auto list = value.toArray();
    if (!value.isArray() || list.size() > max_saved_arguments)
        throw std::runtime_error("Invalid agent arguments");
    QStringList arguments;
    for (const auto& item : list) {
        const auto text = item.toString();
        if (!item.isString() || text.size() > max_saved_argument_chars ||
            text.contains(QChar::Null))
            throw std::runtime_error("Invalid agent arguments");
        arguments.append(text);
    }
    return arguments;
}
void Workspace::loadManagedResume(const QJsonValue& value, AgentRecord& agent) {
    const auto managed = value.toObject();
    const auto index = managed.value(QStringLiteral("index")).toInt(-1);
    const auto identity = managed.value(QStringLiteral("identity")).toString();
    const auto option = resumeOption(agent.harness);
    if (index < 0 || index >= agent.launch.arguments.size() - 1 ||
        !session::valid_resume_identity(identity) || option.isEmpty() ||
        agent.launch.arguments.at(index) != option ||
        agent.launch.arguments.at(index + 1) != identity) {
        // Provenance is derived state. A stale index/identity loses automatic
        // replacement only; it must not make the entire workspace unloadable.
        qWarning().noquote() << "Ignoring invalid managed resume provenance";
        return;
    }
    agent.managed_resume_index = index;
    agent.managed_resume_identity = identity;
}
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void Workspace::loadAgents(const QJsonArray& agents) {
    QMap<QString, AgentRecord> metadata;
    std::vector<std::unique_ptr<Agent>> restored;
    QSet<QString> taken;
    unreadable_agents_ = {};
    QStringList why;
    for (const auto& value : agents) {
        // One unreadable agent is kept as it was and skipped, never the end of
        // the whole workspace: its service may still be running, and a later
        // lapis may read it.
        try {
            auto [agent, item] = readAgent(value.toObject(), taken);
            taken.insert(item->agentId());
            metadata.insert(item->agentId(), agent);
            restored.push_back(std::move(item));
        } catch (const std::exception& error) {
            const auto title = value.toObject().value(QStringLiteral("title")).toString().left(80);
            qWarning().noquote() << "Agent not restored:" << title << error.what();
            unreadable_agents_.append(value);
            why.append(QStringLiteral("%1 (%2)").arg(title, QString::fromUtf8(error.what())));
        }
    }
    agents_ = std::move(metadata);
    items_ = std::move(restored);
    if (!why.isEmpty())
        fail(QStringLiteral("Not restored, kept in the registry: ") +
             why.join(QStringLiteral("; ")));
}
// Agents a window closed whose processes had not ended when it last saved.
// They stay out of every list; connectRestoredAgents finishes each close.
void Workspace::loadClosing(const QJsonArray& closing) {
    closing_.clear();
    unreadable_closing_ = {};
    QSet<QString> taken(agents_.keyBegin(), agents_.keyEnd());
    for (const auto& value : closing) {
        try {
            auto [agent, item] = readAgent(value.toObject(), taken);
            taken.insert(item->agentId());
            item->setClosing(true);
            ClosingAgent entry;
            entry.title = item->title();
            entry.item = std::move(item);
            entry.record = agent;
            entry.index = items_.size();
            entry.restored = true;
            entry.since.start();
            closing_.push_back(std::move(entry));
        } catch (const std::exception& error) {
            // Kept as read, never restarted: a later build may finish it.
            qWarning().noquote()
                << "Closing agent not read:"
                << value.toObject().value(QStringLiteral("title")).toString().left(80)
                << error.what();
            unreadable_closing_.append(value);
        }
    }
}
std::pair<Workspace::AgentRecord, std::unique_ptr<Agent>>
Workspace::readAgent(const QJsonObject& object, const QSet<QString>& taken) const {
    const auto directory = QFileInfo(storage_path_).absolutePath();
    const auto id = object.value(QStringLiteral("id")).toString();
    const auto title = object.value(QStringLiteral("title")).toString();
    const auto harness = object.value(QStringLiteral("harness")).toString(QStringLiteral("codex"));
    if (!find_harness(harness) || (object.contains(QStringLiteral("harness")) &&
                                   !object.value(QStringLiteral("harness")).isString()))
        throw std::runtime_error("Invalid agent harness");
    AgentRecord agent{object.value(QStringLiteral("category")).toString(),
                      object.value(QStringLiteral("endpoint")).toString(),
                      {object.value(QStringLiteral("program")).toString(),
                       {},
                       object.value(QStringLiteral("directory")).toString(),
                       {100, 30},
                       harness == QStringLiteral("codex") ? session::AgentMode::codex
                                                          : session::AgentMode::terminal},
                      harness};
    const auto resume = object.value(QStringLiteral("resumeThread")).toString();
    if ((object.contains(QStringLiteral("resumeThread")) &&
         !object.value(QStringLiteral("resumeThread")).isString()) ||
        (!resume.isEmpty() && (harness != QStringLiteral("codex") || QUuid(resume).isNull())))
        throw std::runtime_error("Invalid native resume identity");
    if (!resume.isEmpty())
        agent.launch.arguments = {QStringLiteral("resume"), resume};
    // The full literal argument list, when recorded, is what the running
    // service was launched with; it is part of the launch fingerprint.
    if (object.contains(QStringLiteral("arguments")))
        agent.launch.arguments = savedArguments(object.value(QStringLiteral("arguments")));
    if (object.contains(QStringLiteral("managedResume")))
        loadManagedResume(object.value(QStringLiteral("managedResume")), agent);
    agent.named = object.value(QStringLiteral("named")).toBool();
    agent.auto_title = object.value(QStringLiteral("autoTitle")).toBool();
    // A pin that is not a conversation id is dropped; it is found again.
    if (const auto pinned = object.value(QStringLiteral("conversation")).toString();
        !QUuid::fromString(pinned).isNull())
        agent.conversation = pinned;
    // A view this build does not know follows visual.all and is dropped on
    // the next save.
    if (const auto view = object.value(QStringLiteral("view")).toString();
        view == QLatin1String("thread") || view == QLatin1String("terminal"))
        agent.view = view;
    // "account" named a retired lapis-managed plan; it is ignored and
    // dropped on the next save, and the agent uses its machine's own
    // sign-in from its next start (see prepareStart).
    // Claude agents saved before the service adapter ran as terminals; the
    // launch must match the one their running service was created with.
    if (harness == QStringLiteral("claude") &&
        object.value(QStringLiteral("mode")).toString() == QStringLiteral("claude"))
        agent.launch.agent = session::AgentMode::claude;
    if (QUuid(id).isNull() || taken.contains(id) || !validName(title) ||
        std::none_of(categories_.begin(), categories_.end(),
                     [&](const auto& category) { return category.id == agent.category; }) ||
        agent.endpoint != QDir(directory).filePath(id + QStringLiteral(".sock")) ||
        !QFileInfo(agent.launch.program).isAbsolute() || agent.launch.program.size() > 4096 ||
        agent.launch.program.contains(QChar::Null) ||
        !QFileInfo(agent.launch.directory).isAbsolute() || agent.launch.directory.size() > 4096 ||
        agent.launch.directory.contains(QChar::Null))
        throw std::runtime_error("Invalid agent record");
    auto item = std::make_unique<Agent>(title, agent.launch.directory, QString{},
                                        QColor(QStringLiteral("#87cbac")), "");
    item->setAgentId(id);
    item->setHarnessId(harness);
    item->setStatusSource(statusSource(agent));
    return {std::move(agent), std::move(item)};
}
void Workspace::lockRegistry() {
    registry_lock_ = std::make_unique<QLockFile>(storage_path_ + QStringLiteral(".lock"));
    // This lock lasts for the window lifetime; elapsed time cannot steal it.
    registry_lock_->setStaleLockTime(0);
    QFile marker(storage_path_ + QStringLiteral(".restoring"));
    if (!registry_lock_->tryLock(0)) {
        if (headless_)
            throw std::runtime_error("This workspace is already open in another lapis window");
        // Helpers take the lock before publishing their PID. Re-read briefly
        // through a missing or stale marker, accepting a lock freed meanwhile.
        if (waitForHelperMarker(*registry_lock_, marker)) {
            // A windowless host keeps serving until asked; the login helper exits
            // once its agents answer. Either way, wait at most two minutes.
            QElapsedTimer waited;
            waited.start();
            while (!registry_lock_->tryLock(500)) {
                if (waited.elapsed() >= 120000)
                    throw std::runtime_error(
                        "This workspace is already open in another lapis window");
                WorkspaceControl::requestHandover(storage_path_);
            }
        }
    }
    if (headless_ && marker.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        marker.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        marker.write(QByteArray::number(QCoreApplication::applicationPid()));
    }
}
void Workspace::restore() {
    try {
        // The endpoint helper validates private ownership and every ancestor.
        const auto validated =
            session::posix::prepare_endpoint(QDir(QFileInfo(storage_path_).absolutePath())
                                                 .filePath(QStringLiteral("registry-check.sock")));
        storage_path_ =
            QDir(QFileInfo(validated).absolutePath()).filePath(QFileInfo(storage_path_).fileName());
        lockRegistry();
        if (QFileInfo(storage_path_).isSymLink())
            throw std::runtime_error("Workspace registry cannot be a symlink");
        QFile file(storage_path_);
        if (!file.exists())
            return;
        if (!file.open(QIODevice::ReadOnly) || file.size() > qint64{1024} * 1024)
            throw std::runtime_error("Workspace registry is unreadable or too large");
        QJsonParseError parse;
        const auto document = QJsonDocument::fromJson(file.readAll(), &parse);
        const auto root = document.object();
        const auto groups = root.value(QStringLiteral("categories")).toArray();
        const auto agents = root.value(QStringLiteral("agents")).toArray();
        if (parse.error != QJsonParseError::NoError ||
            (root.value(QStringLiteral("version")).toInt() != 1 &&
             root.value(QStringLiteral("version")).toInt() != 2) ||
            !root.value(QStringLiteral("agents")).isArray() || groups.isEmpty() ||
            groups.size() > 32 || agents.size() > 128 ||
            root.value(QStringLiteral("closing")).toArray().size() > 128)
            throw std::runtime_error("Invalid workspace registry format");
        loadCategories(groups);
        loadAgents(agents);
        loadClosing(root.value(QStringLiteral("closing")).toArray());
        active_category_ = root.value(QStringLiteral("activeCategory")).toString();
        if (std::none_of(categories_.begin(), categories_.end(),
                         [&](const auto& category) { return category.id == active_category_; }))
            active_category_ = categories_.front().id;
        connectRestoredAgents();
    } catch (const std::exception& error) {
        items_.clear();
        agents_.clear();
        closing_.clear();
        categories_ = {{QStringLiteral("general"), QStringLiteral("General"), {}}};
        active_category_ = QStringLiteral("general");
        focused_index_ = -1;
        storage_failed_ = true;
        fail(QStringLiteral("Cannot restore workspace: ") + QString::fromUtf8(error.what()));
    }
}
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void Workspace::connectRestoredAgents() {
    // Save the full restart plan before constructing create-mode connections.
    // Existing-service reconnections keep their separate path below.
    struct RestartPlan {
        Agent* document;
        QString endpoint;
        session::LaunchSpec launch;
    };
    std::vector<RestartPlan> restarting;
    QStringList restart_failures;
    // Closes an earlier window left in flight: a service that is gone took
    // its agent with it, so it is never started again; a running one is
    // reattached out of sight below and asked to end again.
    const auto before = closing_.size();
    std::erase_if(closing_, [](const ClosingAgent& entry) {
        if (serviceRunning(entry.record.endpoint))
            return false;
        qInfo().noquote() << "Finished closing" << entry.title;
        return true;
    });
    if (closing_.size() != before && !save())
        fail(error_);
    for (const auto& item : items_) {
        watch(item.get());
        const auto entry = agents_.find(item->agentId());
        if (entry == agents_.end())
            throw std::runtime_error("Missing restored agent metadata");
        auto& agent = entry.value();
        // A saved remote agent reached its machine before; one that cannot
        // yet (the network still coming up after login) keeps retrying.
        if (remoteCommand(agent.launch))
            worked_remotely_.insert(item->agentId());
        // A card still in the workspace whose service is gone comes back,
        // like a restored terminal tab; Command-W is what removes an agent.
        if (restore_agents_ && !serviceRunning(agent.endpoint)) {
            QString diagnostic;
            if (const auto launch = restoredLaunch(agent, &diagnostic)) {
                agent.launch = launch->launch;
                agent.managed_resume_index = launch->managed_resume_index;
                agent.managed_resume_identity = launch->managed_resume_identity;
                prepareStart(agent, *item);
                restarting.push_back({item.get(), agent.endpoint, agent.launch});
                continue;
            }
            if (!diagnostic.isEmpty())
                restart_failures << QStringLiteral("%1: %2").arg(item->title(), diagnostic);
        }
        if (headless_)
            continue; // running services are the window's to reattach
        item->startLive(agent.endpoint, agent.launch, session::wire::AttachMode::reconnect);
    }
    // Restarted agents have new launch arguments, part of their fingerprint.
    if (!restarting.empty() && !save())
        throw std::runtime_error(error_.toStdString());
    if (!restart_failures.isEmpty())
        fail(restart_failures.join(QLatin1Char('\n')));
    for (const auto& plan : restarting) {
        if (!headless_ && !launch_size_)
            unsized_starts_.push_back({plan.document, plan.endpoint, plan.launch});
        else
            plan.document->startLive(plan.endpoint, sized(plan.launch),
                                     session::wire::AttachMode::create);
    }
    if (!unsized_starts_.empty()) {
        unsized_timer_.setSingleShot(true);
        connect(&unsized_timer_, &QTimer::timeout, this, &Workspace::startUnsized,
                Qt::UniqueConnection);
        unsized_timer_.start(unsized_wait_ms);
    }
    // The window finishes them; a helper keeps them in the registry.
    if (!headless_)
        for (auto& entry : closing_) {
            auto* item = entry.item.get();
            connect(item, &Agent::connectionChanged, this, [this, item] { finishClosing(item); });
            armCloseDeadline(entry);
            item->startLive(entry.record.endpoint, entry.record.launch,
                            session::wire::AttachMode::reconnect);
        }
    if (restore_agents_ && !headless_)
        watchNetwork();
}

void Agent::setUpdating(const QString& label) {
    if (updating_ == label)
        return;
    updating_ = label;
    emit statusChanged();
}

bool Workspace::deferForUpdate(const QString& id) {
    const auto entry = agents_.constFind(id);
    if (entry == agents_.constEnd())
        return false;
    const auto harness = entry->harness;
    const auto* selected = find_harness(harness);
    if (!selected || selected->updateCommand.isEmpty())
        return false;
    const bool running = cli_updates_.contains(harness);
    constexpr qint64 fresh_ms = qint64{30} * 60 * 1000;
    // An update already running still holds new agents until its installer
    // stops, even if lapis.json turned that CLI's updates off meanwhile.
    if (!running &&
        (!update_harnesses_ || harness_updates_off_.contains(harness) ||
         QDateTime::currentMSecsSinceEpoch() - harness_checked_ms_.value(harness, 0) < fresh_ms))
        return false;
    auto& update = cli_updates_[harness];
    update.harness = harness;
    if (!update.starts.contains(id))
        update.starts.append(id);
    if (auto* item = agent(id))
        item->setUpdating(QStringLiteral("Updating %1…").arg(selected->label));
    if (running)
        return true;
    update.process = newUpdater(entry->launch.program, {selected->updateCommand},
                                [this, harness](QProcess* stopped, const QString& outcome, bool) {
                                    finishCliUpdate(harness, stopped, outcome);
                                });
    update.process->start();
    return true;
}

QProcess*
Workspace::newUpdater(const QString& program, const QStringList& arguments,
                      const std::function<void(QProcess*, const QString&, bool)>& finished) {
    auto* process = new UpdaterProcess(this);
    process->setProgram(program);
    process->setArguments(arguments);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setProcessChannelMode(QProcess::MergedChannels);
    updater_output_.insert(process, {});
    connect(process, &QProcess::readyRead, this, [this, process] { drainUpdater(process); });
    connect(process, &QProcess::finished, this,
            [this, process, finished](int code, QProcess::ExitStatus status) {
                const auto stopping = updater_stopping_.take(process);
                const auto outcome = stopping ? QStringLiteral("stopped after timeout")
                                     : status == QProcess::NormalExit
                                         ? QStringLiteral("exit %1").arg(code)
                                         : QStringLiteral("crashed");
                const bool succeeded = !stopping && status == QProcess::NormalExit && code == 0;
                process->whenStopped([process, finished, outcome, succeeded] {
                    finished(process, outcome, succeeded);
                });
            });
    connect(process, &QProcess::errorOccurred, this,
            [process, finished](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart)
                    process->whenStopped([process, finished] {
                        finished(process, QStringLiteral("could not start"), false);
                    });
            });
    // A stuck update must not keep its agents waiting.
    QTimer::singleShot(update_timeout_ms_, process, [this, process] {
        if (process->state() == QProcess::NotRunning)
            return;
        updater_stopping_.insert(process, true);
        process->stopGroup();
        // Only finished() releases waiting agents. Posting a signal is not a
        // process-exit acknowledgment; no fixed grace sleep substitutes for it.
    });
    return process;
}

void Workspace::finishCliUpdate(const QString& harness, QProcess* process, const QString& outcome) {
    const auto found = cli_updates_.constFind(harness);
    if (found == cli_updates_.cend() || found->process != process)
        return;
    const auto update = cli_updates_.take(harness);
    drainUpdater(process);
    const auto output = QString::fromUtf8(updater_output_.take(process)).simplified().right(600);
    updater_stopping_.remove(process);
    process->deleteLater();
    logUpdate(QStringLiteral("%1 %2 update: %3. %4")
                  .arg(QDateTime::currentDateTime().toString(Qt::ISODate), update.harness, outcome,
                       output));
    harness_checked_ms_.insert(update.harness, QDateTime::currentMSecsSinceEpoch());
    // Waiting agents start with the installed CLI even after an update fails.
    startUpdatedAgents(update.starts);
}

void Workspace::drainUpdater(QProcess* process) {
    auto& tail = updater_output_[process];
    while (process->bytesAvailable() > 0) {
        const auto chunk = process->read(updater_output_tail_bytes);
        if (chunk.isEmpty())
            break;
        tail = (tail + chunk).right(updater_output_tail_bytes);
    }
}

void Workspace::startUpdatedAgents(const QStringList& ids) {
    for (const auto& id : ids) {
        auto* item = agent(id);
        const auto entry = agents_.find(id);
        if (!item || entry == agents_.end())
            continue; // closed while waiting
        item->setUpdating({});
        if (item->live() || item->closing())
            continue;
        prepareStart(*entry, *item);
        item->startLive(entry->endpoint, sized(entry->launch), session::wire::AttachMode::create);
    }
}

// Beside the registry; the previous log is kept once it passes 256 KiB.
void Workspace::logUpdate(const QString& line) const {
    const auto directory = update_log_directory_.isEmpty() ? QFileInfo(storage_path_).absolutePath()
                                                           : update_log_directory_;
    const auto path = QDir(directory).filePath(QStringLiteral("harness-updates.log"));
    if (QFileInfo(path).size() > qint64{256} * 1024) {
        QFile::remove(path + QStringLiteral(".1"));
        QFile::rename(path, path + QStringLiteral(".1"));
    }
    QFile file(path);
    if (file.open(QIODevice::Append | QIODevice::Text)) {
        file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
        file.write(line.toUtf8() + '\n');
    }
}

void Agent::setClosing(bool closing) {
    if (closing_ == closing)
        return;
    closing_ = closing;
    emit statusChanged();
}

bool Workspace::closeAgent(const QString& id, bool abandon) {
    if (!mutableRegistry())
        return false;
    auto* item = agent(id);
    if (!item)
        return closingAgentIds().contains(id); // a second close of one already going
    if (!item->live() || item->connectionState() == QStringLiteral("ended") ||
        (abandon && !item->reachable()))
        return discardAgent(id);
    const auto unreachable = QStringLiteral("lapis could not reach this agent's session to end it. "
                                            "Reconnect it, or exit the agent, then close it.");
    if (!item->reachable())
        return fail(unreachable);
    // The agent leaves every list now, before the service is asked to end
    // it; the registry records it as closing in the same save, so a relaunch
    // mid-close neither shows it nor starts it again.
    const auto position = std::find_if(items_.begin(), items_.end(),
                                       [&](const auto& value) { return value.get() == item; });
    const auto previous = checkpoint();
    closing_.push_back(takeAgent(position));
    restoreSelection();
    if (!save()) {
        auto taken = std::move(closing_.back());
        closing_.pop_back();
        items_.insert(items_.begin() + static_cast<std::ptrdiff_t>(taken.index),
                      std::move(taken.item));
        rollback(previous);
        emit errorChanged();
        return false;
    }
    closing_.back().since.start();
    closing_.back().attempted = true;
    // Nothing it does while ending may chime, mark or count: only its end.
    disconnect(item, nullptr, this, nullptr);
    connect(item, &Agent::connectionChanged, this, [this, item] { finishClosing(item); });
    item->setClosing(true);
    forgetAgent(id, item);
    changed();
    if (!item->terminate()) {
        returnClosing(item, unreachable);
        return false;
    }
    // Looked up again: the signals above may have reached other code.
    const auto entry = closingEntry(item);
    if (entry == closing_.end())
        return true;
    entry->terminate_sent = true;
    armCloseDeadline(*entry);
    qInfo().noquote() << "Closing" << entry->title << "in the background";
    // Reopen's entry reads the CLI's resume record, which can walk its
    // conversation folders: after this call, not before the agent is gone.
    QTimer::singleShot(0, this, [this, id] {
        const auto found =
            std::find_if(closing_.begin(), closing_.end(),
                         [&id](const ClosingAgent& value) { return value.item->agentId() == id; });
        if (found != closing_.end())
            rememberClosed(found->record, found->title, id);
    });
    return true;
}

QStringList Workspace::closingAgentIds() const {
    QStringList ids;
    for (const auto& entry : closing_)
        ids.append(entry.item->agentId());
    return ids;
}
std::vector<Workspace::ClosingAgent>::iterator Workspace::closingEntry(const Agent* item) {
    return std::find_if(closing_.begin(), closing_.end(),
                        [item](const ClosingAgent& entry) { return entry.item.get() == item; });
}
// The service hangs up the process, then sends SIGTERM at 1.5 s and SIGKILL
// at 3 s (PtyProcess::hangup) and reports `ended` as it stops. Ten seconds
// covers that escalation and a loaded machine; past it, a service that still
// runs is holding a live agent, which must not stay invisible.
void Workspace::armCloseDeadline(ClosingAgent& entry) {
    entry.serial = ++closing_serial_;
    QTimer::singleShot(
        close_deadline_, this,
        [this, guarded = QPointer<Agent>(entry.item.get()), serial = entry.serial] {
            if (!guarded)
                return;
            const auto found = closingEntry(guarded);
            if (found == closing_.end() || found->serial != serial)
                return;
            if (!serviceRunning(found->record.endpoint)) {
                endClosing(guarded);
                return;
            }
            const auto seconds = std::chrono::ceil<std::chrono::seconds>(close_deadline_).count();
            returnClosing(guarded,
                          QStringLiteral("%1 did not end within %2 s of closing, so it is "
                                         "back in its place and may still be running. Exit "
                                         "it inside the agent, then close it.")
                              .arg(found->title)
                              .arg(seconds));
        });
}

void Workspace::finishClosing(Agent* item) {
    const auto found = closingEntry(item);
    if (found == closing_.end())
        return;
    const auto state = item->connectionState();
    const bool failed_state =
        state == QStringLiteral("disconnected") || state == QStringLiteral("replaced");
    if (!failed_state)
        found->attempted = true;
    if (state == QStringLiteral("ready") && !found->terminate_sent) {
        // Read back mid-close after a relaunch and reattached: ask again.
        if (!item->terminate()) {
            returnClosing(item, QStringLiteral("lapis could not finish closing %1 after "
                                               "restarting; it is back in its place.")
                                    .arg(found->title));
            return;
        }
        found->terminate_sent = true;
        armCloseDeadline(*found);
        return;
    }
    const QPointer<Agent> guarded(item);
    if (state == QStringLiteral("ended")) {
        // Remove outside the connection's own signal delivery.
        QMetaObject::invokeMethod(
            this,
            [this, guarded] {
                if (guarded)
                    endClosing(guarded);
            },
            Qt::QueuedConnection);
        return;
    }
    if (!failed_state || !found->attempted)
        return;
    QMetaObject::invokeMethod(
        this,
        [this, guarded, restored = found->restored] {
            // A connection starting again passes through "disconnected" first.
            if (!guarded || closingEntry(guarded) == closing_.end() ||
                (guarded->connectionState() != QStringLiteral("disconnected") &&
                 guarded->connectionState() != QStringLiteral("replaced")))
                return;
            // The service owns the process: once it is gone, so is the agent.
            if (!serviceRunning(closingEntry(guarded)->record.endpoint)) {
                endClosing(guarded);
                return;
            }
            // A session service older than the close request rejects it and
            // drops this view while its agent keeps running: bring it back,
            // reattach and say so.
            returnClosing(guarded,
                          restored ? QStringLiteral("lapis could not reattach to finish closing "
                                                    "this agent after restarting; it is still "
                                                    "running and back in its place.")
                                   : QStringLiteral("This agent's session service predates "
                                                    "closing from lapis, so the agent is still "
                                                    "running. Exit it inside the agent, then "
                                                    "close it."));
            guarded->reconnect();
        },
        Qt::QueuedConnection);
}

void Workspace::endClosing(Agent* item) {
    const auto found = closingEntry(item);
    if (found == closing_.end())
        return;
    auto entry = std::move(*found);
    closing_.erase(found);
    qInfo().noquote() << "Closed" << entry.title << "after"
                      << (entry.since.isValid() ? entry.since.elapsed() : 0) << "ms";
    // A failed save leaves it under "closing"; the next start drops it once
    // its service is gone.
    if (!save())
        emit errorChanged();
    entry.item.release()->deleteLater();
}

void Workspace::returnClosing(Agent* item, const QString& message) {
    const auto found = closingEntry(item);
    if (found == closing_.end())
        return;
    auto entry = std::move(*found);
    closing_.erase(found);
    const auto id = item->agentId();
    item->setClosing(false);
    disconnect(item, nullptr, this, nullptr);
    if (category(entry.record.category) == nullptr)
        entry.record.category = active_category_;
    auto position = std::find_if(items_.begin(), items_.end(), [&](const auto& value) {
        return !entry.before.isEmpty() && value->agentId() == entry.before;
    });
    if (position == items_.end())
        position =
            items_.begin() + static_cast<std::ptrdiff_t>(std::min(entry.index, items_.size()));
    items_.insert(position, std::move(entry.item));
    agents_.insert(id, entry.record);
    watch(item);
    if (std::erase_if(closed_, [&id](const ClosedAgent& closed) { return closed.agent_id == id; }) >
        0)
        emit closedChanged();
    qWarning().noquote() << "Close failed; returned" << entry.title << "-" << message;
    if (!save())
        emit errorChanged();
    changed();
    fail(message);
}
void Agent::restoreUnseen(bool unseen, qint64 neededAtMs) {
    needed_at_ms_ = std::max<qint64>(0, neededAtMs);
    restored_unseen_ = unseen;
    if (unseen_ == unseen)
        return;
    unseen_ = unseen;
    if (!unseen)
        setDotVisible(false);
    emit unseenChanged();
}
void Agent::setUnseen(bool unseen) {
    restored_unseen_ = false;
    if (unseen_ == unseen)
        return;
    unseen_ = unseen;
    if (unseen)
        needed_at_ms_ = QDateTime::currentMSecsSinceEpoch();
    else
        setDotVisible(false);
    emit unseenChanged();
}
void Agent::setDotVisible(bool visible) {
    visible = visible && unseen_;
    if (dot_visible_ == visible)
        return;
    dot_visible_ = visible;
    emit dotVisibleChanged();
}

void Agent::noteOutput() {
    if (status_source_ != StatusSource::output)
        return;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    // Reattaching replays the screen; that is not the agent working.
    if (ready_since_ == 0 || now - ready_since_ < output_timing_.settle_ms)
        return;
    output_times_.push_back(now);
    if (output_times_.size() > 3)
        output_times_.erase(output_times_.begin());
    if (!output_active_ && output_times_.size() == 3 &&
        now - output_times_.front() <= output_timing_.burst_ms) {
        output_active_ = true;
        output_quiet_ = false;
        emit statusChanged();
    }
    if (output_active_)
        quiet_timer_.start(output_timing_.quiet_ms);
}

// The attention marks, in one place:
//
// - A finished turn (a status that settles from working, or a turn the
//   observer reports) or a new request marks the agent unseen exactly once,
//   unless the person is looking at it then (looking()): then it is seen as it
//   happens. A turn ending on a screen the person already saw marks nothing.
// - Looking clears the mark for good: the agent comes onto the stage by any
//   path while the window is active, or the window becomes active (or the
//   person returns to it) with the agent on the stage (noteLooking()). Only a
//   new finished turn or request marks it again.
// - Reconnecting, an unknown status and a lost connection are not settled
//   statuses: a republished status after them is no new turn, and a turn that
//   ended meanwhile counts once. A request back after a reconnect is the one
//   already marked.
// - Restarts keep marks (restoreMarks); a turn that ended while no window ran
//   is marked once (watchFinishWhileAway).
// - Tab, the chime and agent_state.json read this mark. The window draws only
//   the sidebar dot (dotVisible): a confirmed finished turn (Need::finished,
//   or Need::away an observer reported), never quiet output. It clears with
//   the mark or when a new turn starts. The status mark shows only what the
//   agent is doing.
namespace {
bool transient_kind(const QString& kind) {
    return kind == QLatin1String("connecting") || kind == QLatin1String("unknown") ||
           kind == QLatin1String("disconnected");
}
} // namespace
bool Workspace::looking(const Agent* item) const {
    if (item == nullptr)
        return false;
    return looking_ ? looking_(item) : item == focusedAgent();
}
void Workspace::logMark(const Agent* item, const char* event, const QString& why) const {
    if (!mark_log_ || item == nullptr)
        return;
    mark_log_({{QStringLiteral("at"), QDateTime::currentDateTime().toString(Qt::ISODateWithMs)},
               {QStringLiteral("event"), QLatin1String(event)},
               {QStringLiteral("kind"), QStringLiteral("mark")},
               {QStringLiteral("id"), item->agentId()},
               {QStringLiteral("status"), item->statusKind()},
               {QStringLiteral("why"), why}});
}
QString Workspace::markNeedsYou(Agent* item, Need need, bool confirmed) {
    const auto why = need == Need::finished  ? QStringLiteral("finished")
                     : need == Need::quiet   ? QStringLiteral("quiet")
                     : need == Need::request ? QStringLiteral("request")
                                             : QStringLiteral("away");
    // Quiet output and requests never light the dot; requests have their mark.
    const bool dot = need == Need::finished || (need == Need::away && confirmed);
    if (looking(item)) {
        logMark(item, "seen", QStringLiteral("looking: ") + why);
        return QStringLiteral("looking");
    }
    if (item->unseen()) {
        // Already unseen (quiet output marked it first): a confirmed end of
        // the same turn still lights the dot.
        if (dot)
            item->setDotVisible(true);
        return QStringLiteral("waiting");
    }
    if (need != Need::request && unchanged_ && unchanged_(item)) {
        logMark(item, "seen", QStringLiteral("unchanged: ") + why);
        return QStringLiteral("unchanged");
    }
    item->setUnseen(true);
    if (dot)
        item->setDotVisible(true);
    logMark(item, "unseen", why);
    return QStringLiteral("marked");
}
void Workspace::noteLooking(const QString& how) {
    auto* item = focusedAgent();
    if (item == nullptr || !item->unseen() || !looking(item))
        return;
    item->setUnseen(false);
    logMark(item, "seen", how);
}
void Workspace::noteStatus(Agent* item) {
    const auto now = item->statusKind();
    if (transient_kind(now))
        return;
    const auto previous = last_kind_.value(item);
    last_kind_.insert(item, now);
    if (previous == now)
        return;
    // A new turn: the last one's dot has served its purpose.
    if (now == QLatin1String("working"))
        item->setDotVisible(false);
    // A turn waiting on a request is still the turn.
    const bool in_turn =
        previous == QLatin1String("working") || previous == QLatin1String("waiting");
    const bool finished =
        in_turn && (now == QLatin1String("finished") || now == QLatin1String("idle"));
    // Quiet output is not proof a turn ended. A finished turn the service
    // observed is, even after an agent on another machine had gone quiet:
    // only an observer reports "finished" for an output-estimated agent.
    const bool observed =
        item->statusSource() != Agent::StatusSource::output
            ? finished
            : now == QLatin1String("finished") && (in_turn || previous == QLatin1String("idle"));
    if (observed) {
        emit needsYou(item, markNeedsYou(item, Need::finished));
        emit turnFinished(item);
    } else if (finished) {
        markNeedsYou(item, Need::quiet);
    }
}
// Claude Code's hooks report its whole turn. Codex's notify program reports
// only finished turns, so between them its status is estimated from output,
// as for a terminal agent.
Agent::StatusSource Workspace::statusSource(const AgentRecord& agent) {
    return agent.launch.agent == session::AgentMode::claude ? Agent::StatusSource::observer
                                                            : Agent::StatusSource::output;
}
// Command-Shift-T brings it back, resuming its conversation where it can.
void Workspace::rememberClosed(const AgentRecord& agent, const QString& title, const QString& id) {
    if (fixture_mode_)
        return;
    auto plan = restoredLaunch(agent);
    if (!plan)
        return;
    closed_.push_back({agent.category, title, agent.harness, std::move(*plan),
                       QFileInfo(agent.launch.program).fileName() == QStringLiteral("ssh"), id});
    if (closed_.size() > 10)
        closed_.erase(closed_.begin());
    emit closedChanged();
}
bool Workspace::reopenAgent() {
    if (closed_.empty() || !mutableRegistry())
        return false;
    auto closed = std::move(closed_.back());
    closed_.pop_back();
    emit closedChanged();
    const auto target = category(closed.category) != nullptr ? closed.category : active_category_;
    const AgentRequest request{.category = target,
                               .directory = closed.plan.launch.directory,
                               .title = closed.title,
                               .harness = closed.harness,
                               .machine = closed.remote ? QStringLiteral("ssh") : QString(),
                               .program = closed.plan.launch.program,
                               .model = {},
                               .mode = {},
                               .effort = {},
                               .select = true,
                               .resume = {},
                               .prefill = {}};
    const auto id = launchAgent(request, closed.plan.launch, closed.plan.managed_resume_index,
                                closed.plan.managed_resume_identity);
    if (id.isEmpty()) {
        // A failed launch leaves the closed entry retryable, including the
        // unstarted full resume plan.
        closed_.push_back(std::move(closed));
        emit closedChanged();
        return false;
    }
    return selectAgent(id);
}

// Categories --------------------------------------------------------------------

Workspace::Category* Workspace::category(const QString& id) {
    const auto found = std::find_if(categories_.begin(), categories_.end(),
                                    [&](const auto& value) { return value.id == id; });
    return found == categories_.end() ? nullptr : &*found;
}
// Window state a restart keeps -------------------------------------------------

namespace {
// A turn found finished after a restart is marked unseen however long the
// window was gone; it is also guessed for (finishedWhileAway) only when the
// window saved it at work this recently (an install's restart).
constexpr qint64 kFinishedWhileAwayMs = qint64{10} * 60 * 1000;
bool settledKind(const QString& kind) {
    return kind == QLatin1String("working") || kind == QLatin1String("idle") ||
           kind == QLatin1String("finished") || kind == QLatin1String("waiting") ||
           kind == QLatin1String("ended");
}
} // namespace

QJsonObject Workspace::saveMarks() const {
    QJsonObject agents;
    for (const auto& item : items_) {
        const bool working = item->statusKind() == QLatin1String("working");
        if (!item->unseen() && !working && item->neededAtMs() == 0)
            continue;
        QJsonObject mark{{QStringLiteral("neededAtMs"), item->neededAtMs()}};
        if (item->unseen())
            mark.insert(QStringLiteral("unseen"), true);
        if (item->dotVisible())
            mark.insert(QStringLiteral("dot"), true);
        if (working)
            mark.insert(QStringLiteral("working"), true);
        if (const auto conversation = agentConversation(item->agentId()); !conversation.isEmpty())
            mark.insert(QStringLiteral("conversation"), conversation);
        agents.insert(item->agentId(), mark);
    }
    return {{QStringLiteral("savedAtMs"), QDateTime::currentMSecsSinceEpoch()},
            {QStringLiteral("agents"), agents}};
}

void Workspace::restoreMarks(const QJsonObject& marks) {
    const auto saved_at = static_cast<qint64>(marks.value(QStringLiteral("savedAtMs")).toDouble());
    const auto now = QDateTime::currentMSecsSinceEpoch();
    const bool recent = saved_at > 0 && now >= saved_at && now - saved_at <= kFinishedWhileAwayMs;
    const auto agents = marks.value(QStringLiteral("agents")).toObject();
    for (auto entry = agents.constBegin(); entry != agents.constEnd(); ++entry) {
        auto* item = agent(entry.key());
        if (item == nullptr)
            continue;
        const auto mark = entry.value().toObject();
        const auto conversation = mark.value(QStringLiteral("conversation")).toString();
        if (const auto current = agentConversation(entry.key());
            !conversation.isEmpty() && !current.isEmpty() && conversation != current)
            continue;
        const auto needed =
            static_cast<qint64>(mark.value(QStringLiteral("neededAtMs")).toDouble());
        // The stage agent's mark comes back too: the window may not be in
        // front yet. noteLooking() clears it once the person looks.
        const bool unseen = mark.value(QStringLiteral("unseen")).toBool() && !item->unseen();
        // An already-unseen agent keeps its newer timestamp: a second restore
        // or a status that marked it must not turn Tab's ordering backward.
        if (unseen || item->neededAtMs() == 0)
            item->restoreUnseen(unseen || item->unseen(), item->neededAtMs() == 0
                                                              ? std::min(needed, now)
                                                              : item->neededAtMs());
        if (unseen)
            logMark(item, "unseen", QStringLiteral("restored"));
        // Only a confirmed turn's dot comes back; a quiet mark stays undrawn.
        if (mark.value(QStringLiteral("dot")).toBool())
            item->setDotVisible(true);
        if (mark.value(QStringLiteral("working")).toBool())
            watchFinishWhileAway(item, recent);
    }
    noteLooking(QStringLiteral("restored"));
}

void Workspace::watchFinishWhileAway(Agent* item, bool recent) {
    auto connection = std::make_shared<QMetaObject::Connection>();
    const auto check = [this, item, connection, recent] {
        const auto kind = item->statusKind();
        if (!settledKind(kind))
            return;
        disconnect(*connection);
        // Only an observer's word counts as a finished turn; quiet output
        // from an estimated agent only marks it.
        const bool observed =
            kind == QLatin1String("finished") ||
            (kind == QLatin1String("idle") && item->statusSource() != Agent::StatusSource::output);
        if (kind != QLatin1String("finished") && kind != QLatin1String("idle"))
            return;
        markNeedsYou(item, Need::away, observed);
        if (observed && recent)
            emit finishedWhileAway(item);
    };
    *connection = connect(item, &Agent::statusChanged, this, check);
    // The status may already have arrived.
    if (settledKind(item->statusKind()))
        check();
}

// agy's turns from its transcript ---------------------------------------------

void Workspace::checkAgyTurns() {
    QSet<QString> present;
    for (const auto& item : items_) {
        const auto& id = item->agentId();
        const auto entry = agents_.constFind(id);
        if (entry == agents_.cend() || entry->harness != QLatin1String("agy"))
            continue;
        present.insert(id);
        checkAgyTurn(item.get(), agy_turns_[id]);
    }
    for (auto state = agy_turns_.begin(); state != agy_turns_.end();)
        state = present.contains(state.key()) ? std::next(state) : agy_turns_.erase(state);
}

// Cohesive parser flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void Workspace::checkAgyTurn(Agent* item, AgyTurns& state) {
    const auto& id = item->agentId();
    // The path is looked up again every 30 s (or each tick while unknown):
    // the conversation may change after /new or a resume.
    if (state.path.isEmpty() || --state.resolve_in <= 0) {
        state.resolve_in = 15;
        auto full =
            fixture_mode_ ? fixture_files_.value(id)
            : remoteAgent(id)
                ? (remote_threads_ != nullptr ? remote_threads_->mirroredFile(id) : QString())
                : knownConversationFile(id);
        if (!full.isEmpty()) {
            // The compact transcript beside transcript_full.jsonl is smaller.
            const auto compact = QFileInfo(full).dir().filePath(QStringLiteral("transcript.jsonl"));
            if (QFileInfo(full).fileName() == QLatin1String("transcript_full.jsonl") &&
                QFileInfo(compact).isFile())
                full = compact;
        }
        if (full != state.path)
            state =
                AgyTurns{.path = full, .size = -1, .step = -1, .resolve_in = 15, .primed = false};
    }
    if (state.path.isEmpty())
        return;
    const QFileInfo info(state.path);
    const auto size = info.size();
    if (size == state.size || size <= 0)
        return;
    // A file that shrank was rewritten: its steps are read afresh.
    const bool first_sight = !state.primed || size < state.size;
    if (size < state.size)
        state.step = -1;
    state.primed = true;
    state.size = size;
    QFile file(state.path);
    if (!file.open(QIODevice::ReadOnly))
        return;
    constexpr qint64 tail_bytes = qint64{64} * 1024;
    const auto offset = std::max<qint64>(0, size - tail_bytes);
    if (!file.seek(offset))
        return;
    auto lines = file.read(size - offset).split('\n');
    // The last piece is unfinished (or empty after the final newline); the
    // first is cut when the tail starts mid-file.
    lines.removeLast();
    if (offset > 0 && !lines.isEmpty())
        lines.removeFirst();
    const auto seen = state.step;
    bool new_input = false;
    QJsonObject last;
    for (const auto& line : lines) {
        if (line.trimmed().isEmpty())
            continue;
        const auto record = QJsonDocument::fromJson(line).object();
        if (record.isEmpty())
            continue;
        last = record;
        const auto index = record.value(QLatin1String("step_index"));
        if (!index.isDouble())
            continue;
        const auto step = static_cast<qint64>(index.toDouble());
        if (step <= seen)
            continue;
        state.step = std::max(state.step, step);
        if (record.value(QLatin1String("type")).toString() == QLatin1String("USER_INPUT"))
            new_input = true;
    }
    // History already written when first seen marks nothing.
    if (first_sight)
        return;
    if (new_input)
        item->setDotVisible(false);
    const auto step = last.value(QLatin1String("step_index"));
    const bool final_reply =
        last.value(QLatin1String("type")).toString() == QLatin1String("PLANNER_RESPONSE") &&
        last.value(QLatin1String("status")).toString() == QLatin1String("DONE") &&
        last.value(QLatin1String("tool_calls")).toArray().isEmpty() &&
        !last.value(QLatin1String("content")).toString().trimmed().isEmpty() && step.isDouble() &&
        static_cast<qint64>(step.toDouble()) > seen;
    if (!final_reply)
        return;
    emit needsYou(item, markNeedsYou(item, Need::finished));
    emit turnFinished(item);
}

QJsonArray Workspace::saveClosed() const {
    QJsonArray saved;
    for (const auto& closed : closed_) {
        const auto& launch = closed.plan.launch;
        saved.append(QJsonObject{
            {QStringLiteral("category"), closed.category},
            {QStringLiteral("title"), closed.title},
            {QStringLiteral("harness"), closed.harness},
            {QStringLiteral("remote"), closed.remote},
            {QStringLiteral("program"), launch.program},
            {QStringLiteral("arguments"), QJsonArray::fromStringList(launch.arguments)},
            {QStringLiteral("directory"), launch.directory},
            {QStringLiteral("mode"),
             launch.agent == session::AgentMode::claude  ? QStringLiteral("claude")
             : launch.agent == session::AgentMode::codex ? QStringLiteral("codex")
                                                         : QStringLiteral("terminal")},
            {QStringLiteral("managedResume"),
             QJsonObject{{QStringLiteral("index"), closed.plan.managed_resume_index},
                         {QStringLiteral("identity"), closed.plan.managed_resume_identity}}}});
    }
    return saved;
}

void Workspace::restoreClosed(const QJsonArray& closed) {
    if (fixture_mode_ || !closed_.empty())
        return;
    for (const auto& value : closed) {
        try {
            const auto object = value.toObject();
            const auto harness = object.value(QStringLiteral("harness")).toString();
            const auto title = object.value(QStringLiteral("title")).toString();
            const auto mode = object.value(QStringLiteral("mode")).toString();
            session::LaunchSpec launch{object.value(QStringLiteral("program")).toString(),
                                       savedArguments(object.value(QStringLiteral("arguments"))),
                                       object.value(QStringLiteral("directory")).toString(),
                                       {100, 30},
                                       mode == QLatin1String("claude") ? session::AgentMode::claude
                                       : mode == QLatin1String("codex")
                                           ? session::AgentMode::codex
                                           : session::AgentMode::terminal};
            if (!find_harness(harness) || !validName(title) ||
                !QFileInfo(launch.program).isAbsolute() || launch.program.size() > 4096 ||
                launch.program.contains(QChar::Null) || !QFileInfo(launch.directory).isAbsolute() ||
                launch.directory.size() > 4096 || launch.directory.contains(QChar::Null))
                continue;
            // A resume pair lapis added stays lapis's only when it still matches.
            const auto managed = object.value(QStringLiteral("managedResume")).toObject();
            ResumeLaunch plan{launch, managed.value(QStringLiteral("index")).toInt(-1),
                              managed.value(QStringLiteral("identity")).toString()};
            if (!managedResumeMatches(plan.launch.arguments, plan.managed_resume_index,
                                      resumeOption(harness), plan.managed_resume_identity)) {
                plan.managed_resume_index = -1;
                plan.managed_resume_identity.clear();
            }
            // The program may have moved or the folder deleted while no window
            // was open; validate_launch owns that refusal, like the registry.
            plan.launch = session::validate_launch(plan.launch);
            closed_.push_back({object.value(QStringLiteral("category")).toString().left(80), title,
                               harness, std::move(plan),
                               object.value(QStringLiteral("remote")).toBool()});
        } catch (const std::exception&) {
            continue; // savedArguments rejects malformed arguments
        }
        if (closed_.size() >= 10)
            break;
    }
    if (!closed_.empty())
        emit closedChanged();
}
} // namespace lapis::desktop
