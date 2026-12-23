#include "shell_alias.hpp"
#include "hook_relay.hpp"
#include "platform/posix/executable.hpp"
#include "platform/posix/private_file.hpp"

#include <QProcessEnvironment>
#include <QRandomGenerator>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <string_view>
#include <sys/event.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace lapis::session {
namespace {
constexpr qsizetype max_settings_bytes = qsizetype{64} * 1024;
constexpr qsizetype max_aliases = 8; // one terminal binds no more (terminal_hooks.hpp)
constexpr qsizetype max_words = 32;
constexpr qsizetype max_word_bytes = 4096;
constexpr qsizetype max_name_bytes = 16;
constexpr int nonce_hex_digits = 32;

// The files a lapis Shell's startup reads, written into the alias folder and
// naming it by $LAPIS_ALIAS_DIR, so they hold no path of this Mac. bash starts
// on bashrc in place of its own startup files; zsh starts with ZDOTDIR set to
// the zsh folder. Both end by reading env.sh.
constexpr std::string_view bashrc =
    R"sh(# lapis writes this file. A lapis Shell starts bash on it in place of
# the personal startup files: the ones a login shell reads, then lapis's env.sh.
[ -r /etc/profile ] && . /etc/profile
for __lapis_profile in "$HOME/.bash_profile" "$HOME/.bash_login" "$HOME/.profile"; do
    if [ -r "$__lapis_profile" ]; then
        . "$__lapis_profile"
        break
    fi
done
unset __lapis_profile
. "$LAPIS_ALIAS_DIR/env.sh"
# A tool that puts its own folders first on PATH at each prompt (nvm, mise,
# direnv) would hide the aliases again, so first place stays lapis's, without
# PATH growing by it.
__lapis_first() {
    case $PATH in
        "$LAPIS_ALIAS_DIR":*) ;;
        *) PATH="$LAPIS_ALIAS_DIR:${PATH//"$LAPIS_ALIAS_DIR":/}"; export PATH ;;
    esac
}
# An older bash runs the first element only of an array PROMPT_COMMAND, so
# the words are joined for it.
if declare -p PROMPT_COMMAND 2>/dev/null | grep -q 'declare -a' &&
    ((BASH_VERSINFO[0] > 5 || (BASH_VERSINFO[0] == 5 && BASH_VERSINFO[1] >= 1))); then
    PROMPT_COMMAND+=(__lapis_first)
else
    PROMPT_COMMAND="${PROMPT_COMMAND:+$PROMPT_COMMAND
}__lapis_first"
fi
)sh";
constexpr std::string_view env_sh =
    R"sh(# lapis writes this file; a lapis Shell reads it last. Startup files put their
# own folders back in front of PATH, where the real programs would hide lapis's
# aliases (they are in LAPIS_ALIAS_DIR), so that folder goes first again.
PATH="$LAPIS_ALIAS_DIR:$PATH"
export PATH
)sh";
constexpr std::string_view zshenv =
    R"zsh(# lapis writes this file. A lapis Shell starts zsh with ZDOTDIR set to this
# folder, so the files in it read your own startup files from LAPIS_USER_ZDOTDIR
# and run lapis's env.sh last.
LAPIS_USER_ZDOTDIR="${LAPIS_USER_ZDOTDIR:-$HOME}"
if [[ -r "$LAPIS_USER_ZDOTDIR/.zshenv" ]]; then
    builtin source "$LAPIS_USER_ZDOTDIR/.zshenv"
    # A .zshenv may move ZDOTDIR (an XDG layout, say): your other files follow it.
    if [[ "$ZDOTDIR" != "$LAPIS_ALIAS_DIR/zsh" ]]; then
        LAPIS_USER_ZDOTDIR="${ZDOTDIR:-$HOME}"
        export LAPIS_USER_ZDOTDIR
        ZDOTDIR="$LAPIS_ALIAS_DIR/zsh"
    fi
fi
)zsh";
constexpr std::string_view zprofile = R"zsh(# lapis writes this file; see the .zshenv beside it.
[[ -r "$LAPIS_USER_ZDOTDIR/.zprofile" ]] && builtin source "$LAPIS_USER_ZDOTDIR/.zprofile"
)zsh";
constexpr std::string_view zshrc =
    R"zsh(# lapis writes this file; see the .zshenv beside it. Your ZDOTDIR is back in
# place first, so a .zshrc that names files by it finds yours, and the files zsh
# reads after this one (.zlogin) come from it.
ZDOTDIR="$LAPIS_USER_ZDOTDIR"
if [[ -r "$ZDOTDIR/.zshrc" ]]; then
    builtin source "$ZDOTDIR/.zshrc"
fi
[[ -r "$LAPIS_ALIAS_DIR/env.sh" ]] && builtin source "$LAPIS_ALIAS_DIR/env.sh"
# A tool that puts its own folders first on PATH at each prompt (nvm, mise,
# direnv) would hide the aliases again, so first place stays lapis's, without
# PATH growing by it.
__lapis_first() {
    [[ $PATH == "$LAPIS_ALIAS_DIR":* ]] ||
        path=("$LAPIS_ALIAS_DIR" "${(@)path:#$LAPIS_ALIAS_DIR}")
}
precmd_functions+=(__lapis_first)
)zsh";

struct StartupFile {
    QStringView name;
    std::string_view text;
};
const std::array startup_files{
    StartupFile{u"env.sh", env_sh},          StartupFile{u"zsh/.zshenv", zshenv},
    StartupFile{u"zsh/.zprofile", zprofile}, StartupFile{u"zsh/.zshrc", zshrc},
    StartupFile{u"bashrc", bashrc},
};
// The shell's alias settings, each with the nonce its frames carry, as its
// service wrote them into the alias folder.
constexpr QStringView settings_file = u"aliases.json";

// What the alias process got for the CLI and passes on (SIGTERM or SIGHUP sent
// to that process alone), read once waitpid is interrupted by it.
volatile sig_atomic_t forwarded = 0;
extern "C" void note_forwarded(int number) { forwarded = number; }

// The signals a waiting alias sends on to its CLI: the two a person sends to
// end a run, and the other catchable ones whose default action ends a process.
// A hardware fault of the alias itself, an abort, or a debugger's trap is the
// alias's own and stays where it is.
constexpr int forwarded_signals[]{SIGHUP,  SIGTERM, SIGUSR1,   SIGUSR2, SIGALRM, SIGPIPE,
                                  SIGXCPU, SIGXFSZ, SIGVTALRM, SIGPROF, SIGSYS};

// The alias process only waits for the CLI: an interrupt is the CLI's to
// answer (it reaches the CLI through the terminal too), and a signal sent to
// the waiting process alone goes on to the CLI, so the end frame is written
// however the CLI ends. Set before the start frame, so no signal can end the
// waiting in between.
void wait_like_a_parent() {
    ::signal(SIGINT, SIG_IGN);
    ::signal(SIGQUIT, SIG_IGN);
    struct sigaction forward{};
    forward.sa_handler = note_forwarded;
    for (const auto number : forwarded_signals)
        ::sigaction(number, &forward, nullptr);
}

bool plain_profile_name(const QString& value) {
    if (value.isEmpty())
        return false;
    for (const auto& character : value)
        if ((character < QLatin1Char('0') || character > QLatin1Char('9')) &&
            (character < QLatin1Char('A') || character > QLatin1Char('Z')) &&
            (character < QLatin1Char('a') || character > QLatin1Char('z')) &&
            character != QLatin1Char('_') && character != QLatin1Char('-'))
            return false;
    return true;
}

// std::strerror is not thread safe; the error_code machinery is the
// project's errno-to-message convention.
std::string errno_message(int value = errno) {
    return std::error_code(value, std::generic_category()).message();
}

bool valid_nonce(const QString& value) {
    return value.size() == nonce_hex_digits &&
           std::all_of(value.cbegin(), value.cend(), [](QChar character) {
               if (character.row() != 0)
                   return false;
               const auto cell = static_cast<char>(character.cell());
               return (cell >= '0' && cell <= '9') || (cell >= 'a' && cell <= 'f');
           });
}

// A word without a NUL, of at most `limit` UTF-8 bytes.
bool bounded(const QString& value, qsizetype limit) {
    return !value.contains(QChar::Null) && value.toUtf8().size() <= limit;
}

// The words of one list setting; none when the setting is malformed.
std::optional<QStringList> read_words(const QJsonObject& object, QStringView key) {
    const auto value = object.value(key);
    if (value.isUndefined())
        return QStringList{};
    if (!value.isArray() || value.toArray().size() > max_words)
        return std::nullopt;
    QStringList words;
    for (const auto& word : value.toArray()) {
        if (!word.isString() || word.toString().isEmpty() ||
            !bounded(word.toString(), max_word_bytes))
            return std::nullopt;
        words.append(word.toString());
    }
    return words;
}

// The `key=value` settings a Codex command line passes with -c or --config
// before `--`; the words after that are literal prompt data.
QStringList config_settings(const QStringList& arguments) {
    QStringList settings;
    for (qsizetype index = 0; index < arguments.size(); ++index) {
        const auto& argument = arguments.at(index);
        if (argument == QLatin1String("--"))
            break;
        if ((argument == QLatin1String("-c") || argument == QLatin1String("--config")) &&
            index + 1 < arguments.size())
            settings.append(arguments.at(++index));
        else if (argument.startsWith(QLatin1String("--config=")))
            settings.append(argument.sliced(9));
        else if (argument.startsWith(QLatin1String("-c")) && argument.size() > 2)
            settings.append(argument.sliced(argument.at(2) == QLatin1Char('=') ? 3 : 2));
    }
    return settings;
}

// The words before a `--`.
QStringList options_only(const QStringList& arguments) {
    const auto literal = arguments.indexOf(QLatin1String("--"));
    return literal < 0 ? arguments : arguments.first(literal);
}

// Whether the typed command chooses its own approval mode.
bool chooses_mode(const AliasSettings& settings, const QString& adapter, const QStringList& typed) {
    for (const auto& argument : options_only(typed))
        if (settings.mode_options.contains(argument.section(QLatin1Char('='), 0, 0)))
            return true;
    if (adapter == QLatin1String("codex"))
        for (const auto& key : codex_config_keys(typed))
            if (key == QLatin1String("approval_policy") || key == QLatin1String("sandbox_mode"))
                return true;
    return false;
}

// The subcommands of the CLIs as their `--help` lists them: a word after the
// name that does not start the interactive screen. A word that is not one of
// them is an opening prompt, which does start it. scripts/check_cli_launch.py
// compares these with the installed CLIs.
struct CliWords {
    std::initializer_list<QStringView> subcommands;
    // Subcommands that open the screen all the same.
    std::initializer_list<QStringView> opens_screen;
    // Options that make a run answer and exit.
    std::initializer_list<QStringView> prints;
};
constexpr CliWords codex_words{{u"agents",
                                u"exec",
                                u"e",
                                u"review",
                                u"login",
                                u"logout",
                                u"mcp",
                                u"plugin",
                                u"app-server",
                                u"remote-control",
                                u"app",
                                u"completion",
                                u"update",
                                u"doctor",
                                u"sandbox",
                                u"debug",
                                u"queue",
                                u"archive",
                                u"delete",
                                u"migrate-rollouts",
                                u"migrate-nfs-db",
                                u"unarchive",
                                u"exec-server",
                                u"features",
                                u"help"},
                               {u"resume", u"fork"},
                               {u"--version", u"--help"}};
constexpr CliWords claude_words{
    {u"agents",  u"attach", u"auth", u"auto",   u"doctor",      u"gateway", u"import",
     u"install", u"logs",   u"mcp",  u"plugin", u"plugins",     u"purge",   u"respawn",
     u"rm",      u"setup",  u"stop", u"kill",   u"ultrareview", u"update",  u"upgrade"},
    {},
    {u"-p", u"--print", u"--version"}};
constexpr CliWords omp_words{
    {u"install", u"remove", u"uninstall", u"update", u"list", u"config", u"auth", u"mcp"},
    {},
    {u"-p", u"--print", u"--version"}};

bool has_option(const QStringList& words, std::initializer_list<QStringView> options) {
    return std::any_of(words.cbegin(), words.cend(), [&](const auto& word) {
        return std::find(options.begin(), options.end(), QStringView(word)) != options.end();
    });
}

bool is_one_of(std::initializer_list<QStringView> words, const QString& word) {
    return std::find(words.begin(), words.end(), QStringView(word)) != words.end();
}

// Whether the typed command starts the CLI's interactive screen, which alone
// takes lapis's approval mode: with or without an opening prompt, or resuming.
// A subcommand or a run that answers and exits keeps its own. A CLI whose
// words lapis does not know takes the mode only when typed as options alone.
// Options whose word after them is a value, never a subcommand of their own.
// The CLI comes first and its option second, as the table below is read.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
bool takes_a_value(const QString& adapter, const QString& option) {
    static constexpr std::array values{u"-m",
                                       u"--model",
                                       u"-c",
                                       u"--config",
                                       u"--profile",
                                       u"-a",
                                       u"--ask-for-approval",
                                       u"-s",
                                       u"--sandbox",
                                       u"--permission-mode",
                                       u"--settings",
                                       u"--add-dir",
                                       u"--agent",
                                       u"--agents",
                                       u"--approval-mode"};
    if (std::find(values.begin(), values.end(), QStringView(option)) != values.end())
        return true;
    if (adapter != QLatin1String("codex"))
        return false;
    // Codex's own, as its help lists them with a value: -p is its profile
    // (Claude's and OMP's -p is --print, a print that never reaches here),
    // and -C's or --cd's directory before exec is the usual spelling.
    static constexpr std::array codex_values{
        u"-p",    u"--profile",        u"-C",       u"--cd",
        u"-i",    u"--image",          u"--enable", u"--disable",
        u"--env", u"--local-provider", u"--remote", u"--remote-auth-token-env"};
    return std::find(codex_values.begin(), codex_values.end(), QStringView(option)) !=
           codex_values.end();
}

bool own_screen(const QString& adapter, const QStringList& typed) {
    const auto* words = adapter == QLatin1String("codex")    ? &codex_words
                        : adapter == QLatin1String("claude") ? &claude_words
                        : adapter == QLatin1String("omp")    ? &omp_words
                                                             : nullptr;
    const auto options = options_only(typed);
    if (options.isEmpty())
        return true;
    if (words && has_option(options, words->prints))
        return false;
    // A global option before a subcommand does not hide it: the first word that
    // is neither an option nor an option's value is the subcommand, or the
    // prompt. Options alone start the screen, as a bare run does.
    qsizetype index = 0;
    while (index < options.size() && options.at(index).startsWith(QLatin1Char('-'))) {
        const auto name = options.at(index).section(QLatin1Char('='), 0, 0);
        if (!options.at(index).contains(QLatin1Char('=')) && takes_a_value(adapter, name) &&
            index + 1 < options.size())
            ++index;
        ++index;
    }
    if (index >= options.size())
        return true;
    if (!words)
        return false;
    const auto& first = options.at(index);
    return is_one_of(words->opens_screen, first) || !is_one_of(words->subcommands, first);
}

QString path_without(const ProgramSearch& search) {
    const auto& path = search.path;
    const auto& directory = search.alias_directory;
    QStringList kept;
    for (const auto& entry : path.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        // As the real program is looked up: an empty entry would be the
        // working folder, where nothing of lapis's is looked for.
        if (QDir::cleanPath(entry) != directory)
            kept.append(entry);
    }
    return kept.join(QLatin1Char(':'));
}

bool make_private_directory(const QString& path, QString& error) {
    const auto name = QFile::encodeName(path);
    struct stat info{};
    if (::lstat(name.constData(), &info) != 0) {
        if (errno != ENOENT || ::mkdir(name.constData(), 0700) != 0) {
            error = QStringLiteral("%1 cannot be made a folder").arg(path);
            return false;
        }
    } else if (!S_ISDIR(info.st_mode) || info.st_uid != ::getuid() ||
               (static_cast<unsigned int>(info.st_mode) & 0077U) != 0U) {
        // A link, another user's folder or one others can read: nothing of
        // lapis's goes in it, and it is never chmodded.
        error = QStringLiteral("%1 is not a folder of yours that only you can read").arg(path);
        return false;
    }
    if (::chmod(name.constData(), 0700) != 0) {
        error = QStringLiteral("%1 cannot be made private").arg(path);
        return false;
    }
    return true;
}
// One run of an alias, as 32 hex figures: two runs of one CLI in a shell
// are told apart by it, in frames and in hook reports.
QString invocation_id() {
    auto* const random = QRandomGenerator::system();
    return QString::number(random->generate64(), 16).rightJustified(16, QLatin1Char('0')) +
           QString::number(random->generate64(), 16).rightJustified(16, QLatin1Char('0'));
}

} // namespace

bool valid_alias_name(const QString& name) {
    if (name.isEmpty() || name.size() > max_name_bytes)
        return false;
    return std::all_of(name.cbegin(), name.cend(), [](QChar character) {
        if (character.row() != 0)
            return false;
        const auto value = static_cast<char>(character.cell());
        return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '-';
    });
}

void clear_child_session_markers() {
    // A lapis agent is a top-level session of its harness. With Claude Code's
    // markers a new agent reports to the parent's messaging socket and does
    // not save its transcript, and other harnesses similarly detect a parent
    // agent, sandbox or tool bridge. Only markers a harness sets for its own
    // children are removed; user settings such as CLAUDE_CODE_EFFORT_LEVEL or
    // GROK_DEFAULT_MODEL stay intact.
    for (const char* name :
         {// Claude Code, and the cross-harness marker it sets.
          "CLAUDECODE", "CLAUDE_CODE_CHILD_SESSION", "CLAUDE_CODE_SESSION_ID",
          "CLAUDE_CODE_SESSION_ATTENDED", "CLAUDE_CODE_ENTRYPOINT", "CLAUDE_CODE_EXECPATH",
          "CLAUDE_CODE_MESSAGING_SOCKET", "CLAUDE_CODE_MESSAGING_TOKEN", "CLAUDE_PID",
          "CLAUDE_EFFORT", "AI_AGENT",
          // Codex sandboxed commands.
          "CODEX_SANDBOX", "CODEX_SANDBOX_NETWORK_DISABLED",
          // Grok, OpenCode and OMP child sessions and tool bridges.
          "GROK_AGENT", "GROK_SESSION_ID", "OPENCODE", "OPENCODE_PID", "PI_SESSION_FILE",
          "PI_TOOL_BRIDGE_SESSION", "PI_TOOL_BRIDGE_URL", "PI_TOOL_BRIDGE_TOKEN"})
        qunsetenv(name);
}

std::optional<AliasTable> parse_alias_settings(const QString& text) {
    if (text.isEmpty() || !bounded(text, max_settings_bytes))
        return std::nullopt;
    QJsonParseError parse{};
    const auto document = QJsonDocument::fromJson(text.toUtf8(), &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    const auto object = document.object();
    if (object.size() > max_aliases)
        return std::nullopt;
    const auto refused = [](const QJsonObject& settings, const QString& key, qsizetype limit) {
        const auto value = settings.value(key);
        return !value.isUndefined() && (!value.isString() || !bounded(value.toString(), limit));
    };
    AliasTable table;
    for (auto entry = object.constBegin(); entry != object.constEnd(); ++entry) {
        if (!valid_alias_name(entry.key()) || !entry.value().isObject())
            return std::nullopt;
        const auto settings = entry.value().toObject();
        for (const auto* key : {"program", "overlay", "hooks", "nonce"})
            if (refused(settings, QLatin1String(key), max_word_bytes))
                return std::nullopt;
        AliasSettings parsed;
        const auto arguments = read_words(settings, u"args");
        const auto mode = read_words(settings, u"mode");
        const auto mode_options = read_words(settings, u"modeOptions");
        if (!arguments || !mode || !mode_options)
            return std::nullopt;
        parsed.arguments = *arguments;
        parsed.mode = *mode;
        parsed.mode_options = *mode_options;
        parsed.program = settings.value(u"program").toString();
        parsed.overlay = settings.value(u"overlay").toString();
        parsed.hooks = settings.value(u"hooks").toString();
        parsed.nonce = settings.value(u"nonce").toString();
        if ((!parsed.nonce.isEmpty() && !valid_nonce(parsed.nonce)) ||
            (!parsed.hooks.isEmpty() && !valid_alias_name(parsed.hooks)))
            return std::nullopt;
        table.insert(entry.key(), std::move(parsed));
    }
    return table;
}

QString alias_settings_text(const AliasTable& table) {
    QJsonObject object;
    for (auto entry = table.cbegin(); entry != table.cend(); ++entry) {
        const auto words = [](const QStringList& list) {
            QJsonArray array;
            for (const auto& word : list)
                array.append(word);
            return array;
        };
        object.insert(entry.key(), QJsonObject{{"args", words(entry->arguments)},
                                               {"mode", words(entry->mode)},
                                               {"modeOptions", words(entry->mode_options)},
                                               {"program", entry->program},
                                               {"overlay", entry->overlay},
                                               {"hooks", entry->hooks},
                                               {"nonce", entry->nonce}});
    }
    return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

QStringList codex_config_keys(const QStringList& arguments) {
    QStringList keys;
    for (const auto& setting : config_settings(arguments))
        keys.append(setting.section(QLatin1Char('='), 0, 0).trimmed());
    return keys;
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

QString real_program(const QString& cli, const ProgramSearch& search, const QString& fallback) {
    // Only a CLI's name is looked up: a word with a slash would name a file anywhere.
    if (!valid_alias_name(cli))
        return QString();
    // Without its own path this binary could not leave itself out: a link to
    // it first on PATH would be run as the CLI, and would run this again.
    if (search.self.isEmpty())
        return QString();
    const auto own = QFileInfo(search.self).canonicalFilePath();
    const auto own_path = QDir::cleanPath(search.self);
    // This binary, by the path it is running under and, when it still
    // resolves, by its real path (a link to it). Only calls the system makes
    // without the file manager, which ends a forked process before its exec.
    const auto is_self = [&own, &own_path](const QFileInfo& candidate) {
        return candidate.absoluteFilePath() == own_path ||
               (!own.isEmpty() && candidate.canonicalFilePath() == own);
    };
    for (const auto& entry : search.path.split(QLatin1Char(':'), Qt::SkipEmptyParts)) {
        const QString directory =
            QDir::isAbsolutePath(entry)
                ? QDir::cleanPath(entry)
                : QDir::cleanPath(QDir::currentPath() + QLatin1Char('/') + entry);
        if (directory == search.alias_directory)
            continue;
        const QFileInfo candidate(QDir(directory).filePath(cli));
        if (!candidate.isFile() || !candidate.isExecutable() || is_self(candidate))
            continue;
        return candidate.absoluteFilePath();
    }
    const QFileInfo known(fallback);
    // The window's program is never this binary: an alias that ran an alias
    // would only start the service.
    if (!known.isFile() || !known.isExecutable() || is_self(known))
        return QString();
    return known.absoluteFilePath();
}

// lapis's own words for the CLI, and what its run keeps in its environment.
// They go first, where every CLI takes them also before a subcommand.
void instrument(AliasPlan& plan, QStringList& front, const AliasSettings& settings,
                const QString& adapter, const QStringList& arguments,
                const QProcessEnvironment& environment) {
    const auto relay = environment.value(QStringLiteral("LAPIS_HOOK_RELAY"));
    const auto asked_options = options_only(arguments);
    if (adapter == QLatin1String("codex")) {
        // As lapis starts Codex: its update prompt off, and lapis's notify
        // program first, which tells the service when a turn ends and then
        // runs the person's own.
        const auto keys = codex_config_keys(arguments);
        if (!keys.contains(QLatin1String("check_for_update_on_startup")))
            front += QStringList{QStringLiteral("-c"),
                                 QStringLiteral("check_for_update_on_startup=false")};
        plan.notify = false;
        if (!relay.isEmpty() && !keys.contains(QLatin1String("notify"))) {
            plan.notify = true;
            front += QStringList{
                QStringLiteral("-c"),
                QStringLiteral(
                    R"(notify=["sh","-c","exec python3 -c \"$LAPIS_HOOK_RELAY\" codex \"$1\" 2>/dev/null","lapis"])")};
        }
        const auto profile = codex_profile(arguments);
        if (!profile.isEmpty())
            plan.environment.insert(QStringLiteral("LAPIS_CODEX_PROFILE"), profile);
    } else if (adapter == QLatin1String("claude") && !relay.isEmpty() &&
               !has_option(asked_options, {u"--bare", u"--safe-mode"}) &&
               std::none_of(asked_options.cbegin(), asked_options.cend(), [](const auto& word) {
                   return word == QLatin1String("--settings") ||
                          word.startsWith(QLatin1String("--settings="));
               })) {
        // As lapis starts Claude Code on another machine: hooks that report
        // through the agent's terminal. A command with settings of its own
        // keeps them, and lapis then sees none of its turns.
        front += QStringList{
            QStringLiteral("--settings"),
            QString::fromUtf8(lapis::claude::hook_settings(
                QStringLiteral(R"(python3 -c "$LAPIS_HOOK_RELAY" claude 2>/dev/null || true)"),
                lapis::claude::skips_dangerous_rm_prompts()))};
    } else if (adapter == QLatin1String("omp") && !settings.overlay.isEmpty()) {
        // OMP reports through the extension lapis's overlay loads; a user's
        // own overlays are kept.
        const auto existing = environment.value(QStringLiteral("PI_CONFIG_FILES"));
        if (!existing.split(QLatin1Char(':')).contains(settings.overlay))
            plan.environment.insert(QStringLiteral("PI_CONFIG_FILES"),
                                    existing.isEmpty()
                                        ? settings.overlay
                                        : existing + QLatin1Char(':') + settings.overlay);
    }
}

// The settings of a lapis Shell's aliases, from its service's private alias
// folder. They are in no environment: every program started in the shell would
// otherwise inherit each CLI's nonce, which is what makes a frame trusted.
std::optional<AliasTable> read_alias_settings(const QProcessEnvironment& environment) {
    const auto directory = environment.value(QStringLiteral("LAPIS_ALIAS_DIR"));
    if (directory.isEmpty())
        return std::nullopt;
    QFile file(QDir(directory).filePath(settings_file.toString()));
    if (!file.open(QIODevice::ReadOnly) || file.size() > max_settings_bytes)
        return std::nullopt;
    return parse_alias_settings(QString::fromUtf8(file.readAll()));
}

std::optional<AliasPlan> plan_alias(const QString& cli, const QStringList& arguments,
                                    const QProcessEnvironment& environment, const QString& self) {
    const auto table = read_alias_settings(environment);
    if (!table || !table->contains(cli))
        return std::nullopt;
    const auto& settings = table->value(cli);
    // Whose runs these are: codex, claude or omp, the name itself unless the
    // settings say a CLI goes by another (pi is omp).
    const auto adapter = settings.hooks.isEmpty() ? cli : settings.hooks;
    ProgramSearch search;
    search.path = environment.value(QStringLiteral("PATH"));
    search.alias_directory = QDir::cleanPath(environment.value(QStringLiteral("LAPIS_ALIAS_DIR")));
    search.self = self;
    AliasPlan plan;
    plan.program = real_program(cli, search, settings.program);
    plan.arguments = arguments;
    if (plan.program.isEmpty())
        return plan;
    // The CLI lapis's alias started is the one in front of the shell. An alias
    // that CLI itself starts (a script it runs, a shell it opens) only runs the
    // real program: its turns are not this agent's.
    if (environment.contains(QStringLiteral("LAPIS_ALIAS_ACTIVE"))) {
        // A run the CLI in front started is not this agent's, and is given no
        // means to report as it: the identity it inherited is emptied here.
        plan.environment.insert(QStringLiteral("LAPIS_HOOK_NONCE"), QString());
        plan.environment.insert(QStringLiteral("LAPIS_INVOCATION"), QString());
        return plan;
    }
    plan.front = true;
    plan.nonce = settings.nonce;
    plan.invocation = invocation_id();
    plan.environment.insert(QStringLiteral("LAPIS_ALIAS_ACTIVE"), QStringLiteral("1"));
    // A nested lookup of the CLI's name must find the real program.
    plan.environment.insert(QStringLiteral("PATH"), path_without(search));
    if (is_one_of({u"codex", u"claude", u"omp"}, adapter) && valid_nonce(settings.nonce)) {
        plan.environment.insert(QStringLiteral("LAPIS_HOOK_NONCE"), settings.nonce);
        // What a hook reports names the run it belongs to.
        plan.environment.insert(QStringLiteral("LAPIS_INVOCATION"), plan.invocation);
    }

    // The person's configured arguments go to every run, as to a started
    // agent, and what they set is kept as a typed word's is: the whole command
    // decides what is already chosen.
    QStringList own = settings.arguments;
    const auto command = own + arguments;
    QStringList front;
    instrument(plan, front, settings, adapter, command, environment);
    // lapis's approval mode goes only to the interactive screen, and only when
    // the command chooses none of its own.
    if (own_screen(adapter, arguments) && !chooses_mode(settings, adapter, command))
        own += settings.mode;
    plan.arguments = front + own + arguments;
    return plan;
}

QByteArray alias_frame(const QString& nonce, bool started, const QString& invocation, bool notify) {
    QJsonObject event{{"event", started ? "start" : "end"}, {"type", "lapis-alias"}};
    // Which run of the alias is speaking: an older run ending is not this one.
    if (!invocation.isEmpty())
        event.insert(QStringLiteral("inv"), invocation);
    // Lapis's notify program was installed in front of the CLI's own.
    if (notify)
        event.insert(QStringLiteral("notify"), true);
    return QByteArrayLiteral("\x1b]7717;lapis-event;") + nonce.toLatin1() + ';' +
           QJsonDocument(event).toJson(QJsonDocument::Compact).toBase64() + '\x07';
}

std::optional<int> alias_invocation(int argc, char** argv) {
    const auto environment = QProcessEnvironment::systemEnvironment();
    QString cli;
    int first = 1;
    // A CLI typed with `--lapis-alias` in its words keeps them: only a name
    // that is no alias (the service binary under its own name) takes that form.
    const auto invoked =
        argc > 0 ? QFileInfo(QString::fromLocal8Bit(argv[0])).fileName() : QString();
    const auto table = read_alias_settings(environment);
    const bool aliased = table && table->contains(invoked);
    // A link of a lapis Shell whose settings cannot be read is still that
    // Shell's alias, not a start of the service: the real program runs, as
    // typed, or the run says it is not found.
    const auto invoked_info = argc > 0 ? QFileInfo(QString::fromLocal8Bit(argv[0])) : QFileInfo();
    const auto alias_folder = environment.value(QStringLiteral("LAPIS_ALIAS_DIR"));
    const bool through_alias_link =
        !alias_folder.isEmpty() &&
        invoked_info.absolutePath() == QDir(alias_folder).absolutePath() &&
        invoked_info.canonicalFilePath() == posix::executable_path();
    if (!aliased && !through_alias_link && argc > 2 &&
        QByteArrayView(argv[1]) == QByteArrayView("--lapis-alias")) {
        cli = QString::fromLocal8Bit(argv[2]);
        first = 3;
    } else if (aliased || through_alias_link) {
        cli = invoked;
    }
    if (cli.isEmpty())
        return std::nullopt;
    QStringList typed;
    for (int index = first; index < argc; ++index)
        typed.append(QString::fromLocal8Bit(argv[index]));
    return run_alias(cli, typed, environment, posix::executable_path());
}

// Whether a write that took nothing is tried again: an interrupted call
// always; a full terminal only while an end frame may still wait, and the
// service is given a moment to read it.
bool again(int error, bool wait, std::chrono::steady_clock::time_point give_up_at,
           struct pollfd& ready) {
    if (error == EINTR)
        return true;
    if (!(error == EAGAIN || error == EWOULDBLOCK) || !wait)
        return false;
    return std::chrono::steady_clock::now() < give_up_at && ::poll(&ready, 1, 50) > 0;
}

bool write_alias_frame(const QString& terminal, const QByteArray& frame, bool wait) {
    // The device the service named, and nothing a shell could put in its place.
    if (!terminal.startsWith(QLatin1String("/dev/")) ||
        QFileInfo(terminal).canonicalFilePath() != terminal)
        return false;
    const auto descriptor = ::open(QFile::encodeName(terminal).constData(),
                                   O_WRONLY | O_NOCTTY | O_NOFOLLOW | O_NONBLOCK);
    if (descriptor < 0)
        return false;
    struct stat info{};
    // A character device that is no terminal (/dev/null) would take the frame
    // and tell no one.
    bool written =
        ::fstat(descriptor, &info) == 0 && S_ISCHR(info.st_mode) && ::isatty(descriptor) == 1;
    struct pollfd ready_for_output{descriptor, POLLOUT, 0};
    const auto give_up_at = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    qsizetype offset = 0;
    while (written && offset < frame.size()) {
        const auto count = ::write(descriptor, frame.constData() + offset,
                                   static_cast<std::size_t>(frame.size() - offset));
        if (count > 0)
            offset += count;
        else if (count < 0 &&
                 again(errno, wait, give_up_at, ready_for_output)) // an interrupted write,
            continue; // or a full terminal an end frame waits for
        else
            written = false; // a full terminal drops the frame rather than wait
    }
    ::close(descriptor);
    return written;
}

namespace {
// What running `cli` typed as `arguments` does: through its alias when the
// settings have one, else (a link an older lapis left) the real program as
// typed.
AliasPlan alias_plan(const QString& cli, const QStringList& arguments,
                     const QProcessEnvironment& environment, const QString& self) {
    if (auto plan = plan_alias(cli, arguments, environment, self))
        return *plan;
    AliasPlan plain;
    ProgramSearch search;
    search.path = environment.value(QStringLiteral("PATH"));
    search.alias_directory = environment.value(QStringLiteral("LAPIS_ALIAS_DIR"));
    search.self = self;
    plain.program = real_program(cli, search, QString());
    plain.arguments = arguments;
    return plain;
}
// Pointers into `stored`, ending with a null, as exec takes them.
std::vector<char*> pointers(QList<QByteArray>& stored) {
    std::vector<char*> words;
    for (auto& word : stored)
        words.push_back(word.data());
    words.push_back(nullptr);
    return words;
}
// `value` as the words a program is started with: its program, then `arguments`.
std::vector<char*> command_words(const QString& program, const QStringList& arguments,
                                 QList<QByteArray>& stored) {
    stored.append(QFile::encodeName(program));
    for (const auto& argument : arguments)
        stored.append(QFile::encodeName(argument));
    return pointers(stored);
}
// The environment a CLI is started with: this process's as it is now (the
// parent agent's markers have just been removed from it), with `changes` in
// place of the variables they name.
QList<QByteArray> environment_lines(const QHash<QString, QString>& changes) {
    QList<QByteArray> lines;
    const auto changed = [&changes](QByteArrayView line) {
        const auto end = line.indexOf('=');
        if (end < 0)
            return false;
        const auto name = line.first(end);
        for (auto change = changes.cbegin(); change != changes.cend(); ++change)
            if (QByteArrayView(change.key().toLocal8Bit()) == name)
                return true;
        return false;
    };
    for (const auto& variable : QProcessEnvironment::systemEnvironment().toStringList())
        if (!changed(variable.toLocal8Bit()))
            lines.append(variable.toLocal8Bit());
    for (auto change = changes.cbegin(); change != changes.cend(); ++change)
        lines.append(change.key().toLocal8Bit() + '=' + change.value().toLocal8Bit());
    return lines;
}
// Waits for the CLI this process started, says it is gone (when `nonce` names
// an alias the service knows), and ends as the CLI did: by its status, or by
// the signal that ended it, as the shell would report a CLI that ran alone.
// A CLI that cannot be waited for is reported as not found rather than as a
// run that ended well.
// Ends this process as one that was sent `number` and ran alone: the signal
// is set to its default and raised. Should raising return, the status is the
// one a shell reports for it.
int end_by_signal(int number) {
    ::signal(number, SIG_DFL);
    ::raise(number);
    return 128 + number;
}
// Waits for the CLI this process started, says it is gone (when `nonce` names
// an alias the service knows), and ends as the CLI did: by its status, or by
// the signal that ended it, as the shell would report a CLI that ran alone.
// A CLI that cannot be waited for is reported as not found rather than as a
// run that ended well.
// macOS has no sigtimedwait: the held signals are noted by a kqueue while
// they stay blocked, repeats coalesced. A queue that could not be made is -1.
int queue_of(pid_t child) {
    const int queue = ::kqueue();
    if (queue < 0)
        return -1;
    // The CLI's exit is an event of the same queue, so the wait blocks on
    // that or on a signal, and wakes for nothing else.
    struct kevent exit{};
    EV_SET(&exit, static_cast<uintptr_t>(child), EVFILT_PROC, EV_ADD | EV_ENABLE, NOTE_EXIT, 0,
           nullptr);
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    static_cast<void>(::kevent(queue, &exit, 1, nullptr, 0, nullptr));
    for (const auto number : forwarded_signals) {
        struct kevent change{};
        EV_SET(&change, static_cast<uintptr_t>(number), EVFILT_SIGNAL, EV_ADD | EV_ENABLE, 0, 0,
               nullptr);
        // NOLINTNEXTLINE(concurrency-mt-unsafe)
        static_cast<void>(::kevent(queue, &change, 1, nullptr, 0, nullptr));
    }
    return queue;
}

// Waits for the next held signal or for the CLI's exit, and sends a signal
// on. This process's own pending copy of it is waited away first, so the
// mask put back after the wait does not deliver it here as well.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
void take_next(int queue, pid_t child) {
    struct kevent event{};
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    if (::kevent(queue, nullptr, 0, &event, 1, nullptr) <= 0 || event.filter != EVFILT_SIGNAL)
        return;
    const auto number = static_cast<int>(event.ident);
    sigset_t one{}, pending{};
    sigemptyset(&one);
    sigaddset(&one, number);
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    ::sigpending(&pending);
    if (sigismember(&pending, number) == 1) {
        int taken = 0;
        // NOLINTNEXTLINE(concurrency-mt-unsafe)
        static_cast<void>(::sigwait(&one, &taken)); // ours leaves the pending set too
    }
    if (forwarded == number)
        forwarded = 0;
    ::kill(child, number);
}

int await_cli(pid_t child, const QString& terminal, const QString& nonce,
              const QString& invocation) {
    int status = 0;
    pid_t waited = 0;
    // A signal that came before the mask goes up goes on first.
    if (forwarded != 0) {
        ::kill(child, forwarded);
        forwarded = 0;
    }
    // Held from here on: a signal that comes while the CLI is waited for is
    // taken from the pending set and sent on, never left to a handler that
    // could not run before the wait ended.
    sigset_t held{}, previous{};
    sigemptyset(&held);
    for (const auto number : forwarded_signals)
        sigaddset(&held, number);
    const int queue = queue_of(child);
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    const bool masked = queue >= 0 && ::sigprocmask(SIG_BLOCK, &held, &previous) == 0;
    for (;;) {
        // Without the mask, a signal the handler noted during the wait goes on
        // now, as the CLI's own; the wait below then begins again.
        if (!masked && forwarded != 0) {
            ::kill(child, forwarded);
            forwarded = 0;
        }
        waited = ::waitpid(child, &status, masked ? WNOHANG : 0);
        if (waited > 0 || (waited < 0 && errno != EINTR))
            break;
        if (waited < 0 || !masked)
            continue;
        take_next(queue, child); // nothing ended yet: a signal or the exit wakes it
    }
    if (queue >= 0)
        ::close(queue);
    if (masked)
        static_cast<void>(
            ::sigprocmask(SIG_SETMASK, &previous, nullptr)); // NOLINT(concurrency-mt-unsafe)
    // Written however the wait ended: the CLI is not in front any more.
    if (valid_nonce(nonce))
        static_cast<void>(write_alias_frame(terminal, alias_frame(nonce, false, invocation), true));
    // A signal still held was never sent on: the CLI was gone when it came, so
    // this process was sent it alone, and ends as it would have.
    if (forwarded != 0) {
        const int number = forwarded;
        forwarded = 0;
        return end_by_signal(number);
    }
    if (waited < 0)
        return 127;
    if (WIFSIGNALED(status))
        return end_by_signal(WTERMSIG(status));
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128;
}
} // namespace

int run_alias(const QString& cli, const QStringList& arguments,
              const QProcessEnvironment& environment, const QString& self) {
    auto plan =
        alias_plan(cli, arguments, environment, self); // an unregistered run loses its means
    if (plan.program.isEmpty()) {
        std::fprintf(stderr, "lapis: %s is not on PATH\n", qPrintable(cli));
        return 127;
    }
    // As for an agent lapis launches itself.
    if (plan.front)
        clear_child_session_markers();
    // Before the start frame: a signal after it must still meet its end frame.
    wait_like_a_parent();
    const auto terminal = environment.value(QStringLiteral("LAPIS_HOOK_TTY"));
    QString nonce;
    if (plan.front && valid_nonce(plan.nonce) &&
        write_alias_frame(terminal, alias_frame(plan.nonce, true, plan.invocation, plan.notify)))
        nonce = plan.nonce;
    else if (plan.front) {
        // Not registered with the service: the run is unmanaged. Its reports
        // would be refused as no run's, so it is not given the means to make them.
        plan.environment.insert(QStringLiteral("LAPIS_HOOK_NONCE"), QString());
        plan.environment.insert(QStringLiteral("LAPIS_INVOCATION"), QString());
    }
    // The words and the environment are made here, so the child only execs.
    QList<QByteArray> stored;
    const auto words = command_words(plan.program, plan.arguments, stored);
    QList<QByteArray> lines = environment_lines(plan.environment);
    const auto environment_words = pointers(lines);
    // Held across the fork, so a TERM or HUP cannot run the handler in the
    // child before it has put the defaults back.
    sigset_t held{}, previous{};
    sigemptyset(&held); // a macro on macOS, as its kin below
    sigaddset(&held, SIGTERM);
    sigaddset(&held, SIGHUP);
    // The alias is one thread by design: the mask is process state this
    // function alone holds across the fork.
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    const bool masked = ::sigprocmask(SIG_BLOCK, &held, &previous) == 0;
    const pid_t child = ::fork();
    if (child == 0) {
        ::signal(SIGINT, SIG_DFL);
        ::signal(SIGQUIT, SIG_DFL);
        ::signal(SIGTERM, SIG_DFL);
        ::signal(SIGHUP, SIG_DFL);
        if (masked)
            // NOLINTNEXTLINE(concurrency-mt-unsafe)
            static_cast<void>(::sigprocmask(SIG_SETMASK, &previous, nullptr));
        ::execve(words.front(), words.data(), environment_words.data());
        std::fprintf(stderr, "lapis: %s\n", errno_message().c_str());
        ::_exit(127);
    }
    if (masked)
        // NOLINTNEXTLINE(concurrency-mt-unsafe)
        static_cast<void>(::sigprocmask(SIG_SETMASK, &previous, nullptr));
    if (child < 0) {
        std::fprintf(stderr, "lapis: %s\n", errno_message().c_str());
        if (!nonce.isEmpty())
            static_cast<void>(
                write_alias_frame(terminal, alias_frame(nonce, false, plan.invocation), true));
        return 126;
    }
    return await_cli(child, terminal, nonce, plan.invocation);
}

namespace {
// A link of lapis's to a CLI this shell no longer aliases (an earlier start
// made it, or a staged one was left behind) would keep the name from the real
// program: it goes. Nothing of the person's is touched.
void prune_lapis_links(const QString& directory, const AliasTable& table, const QString& self) {
    const auto entries = QDir(directory).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot |
                                                       QDir::Hidden | QDir::System);
    for (const auto& entry : entries) {
        if (!table.contains(entry.fileName()) && entry.isSymLink() && entry.symLinkTarget() == self)
            ::unlink(QFile::encodeName(entry.absoluteFilePath()).constData());
    }
}
} // namespace

// Every name of the table can be made a link: none is a file or a folder of
// the person's. A link there, whatever it points to (an earlier binary of
// lapis's at another path), is renamed over, as the install does. Checked
// before anything of a new generation is written.
bool names_can_be_links(const QString& directory, const AliasTable& table, const QString& self,
                        QString* error) {
    static_cast<void>(self);
    for (const auto& name : table.keys()) {
        const auto link = QDir(directory).filePath(name);
        const QFileInfo info(link);
        if (!info.isSymLink() && info.exists()) {
            if (error != nullptr)
                *error = QStringLiteral("%1 is not a lapis alias").arg(link);
            return false;
        }
    }
    return true;
}

// A link to this binary for every name of the table, renamed over the old
// one so a shell never sees a gap. Checked again here, as a name could have
// been taken between the check above and now.
bool install_links(const QString& directory, const AliasTable& table, const QString& self,
                   QString* error) {
    const auto target = QFile::encodeName(self);
    for (const auto& name : table.keys()) {
        const auto link = QDir(directory).filePath(name);
        const QFileInfo info(link);
        if (info.isSymLink()) {
            if (info.symLinkTarget() == self)
                continue; // a link an earlier start of this binary made
        } else if (info.exists()) {
            if (error != nullptr)
                *error = QStringLiteral("%1 is not a lapis alias").arg(link);
            return false;
        }
        const auto staged = QFile::encodeName(link + QStringLiteral(".new-%1").arg(::getpid()));
        ::unlink(staged.constData());
        if (::symlink(target.constData(), staged.constData()) != 0) {
            if (error != nullptr)
                *error = QStringLiteral("%1 cannot be made a link").arg(link);
            return false;
        }
        if (::rename(staged.constData(), QFile::encodeName(link).constData()) != 0) {
            ::unlink(staged.constData());
            if (error != nullptr)
                *error = QStringLiteral("%1 cannot be replaced").arg(link);
            return false;
        }
    }
    return true;
}

bool prepare_alias_directory(const QString& directory, const AliasTable& table, const QString& self,
                             QString* error) {
    const auto fail = [&](const QString& why) {
        if (error != nullptr)
            *error = why;
        return false;
    };
    QString why;
    if (!make_private_directory(directory, why))
        return fail(why);
    if (!make_private_directory(QDir(directory).filePath(QStringLiteral("zsh")), why))
        return fail(why);
    // A file of lapis's as it should be: never a link, and written only when
    // it differs.
    const auto keep = [&fail, &why](const QString& path, const QByteArray& text) {
        const QFileInfo info(path);
        if (info.isSymLink())
            return fail(QStringLiteral("%1 is a symbolic link").arg(path));
        QFile current(path);
        if (info.exists() && current.open(QIODevice::ReadOnly) && current.readAll() == text)
            return true;
        return posix::write_private_file(path, text, &why) ||
               fail(QStringLiteral("%1: %2").arg(path, why));
    };
    // The files first: a link that appeared before them would start a shell
    // with nothing to read. The settings, with their nonces, are among them
    // and in no environment: a program started in the shell would inherit
    // them.
    for (const auto& file : startup_files)
        if (!keep(QDir(directory).filePath(file.name.toString()),
                  QByteArray(file.text.data(), static_cast<qsizetype>(file.text.size()))))
            return false;
    if (!keep(QDir(directory).filePath(settings_file.toString()),
              alias_settings_text(table).toUtf8()))
        return false;
    // Every name is checked before anything of the new generation is
    // written: the directory of the last start stays whole and usable.
    if (!names_can_be_links(directory, table, self, &why))
        return fail(why);
    if (!install_links(directory, table, self, &why))
        return fail(why);
    prune_lapis_links(directory, table, self);
    return true;
}

ShellStart shell_start(const QString& program, const QStringList& asked,
                       const QString& alias_directory) {
    ShellStart start;
    const auto name = QFileInfo(program).fileName();
    if (name == QLatin1String("bash")) {
        // bash reads lapis's bashrc in place of the personal startup files,
        // which it reads as a login shell would (-l is dropped for it), then
        // lapis's env.sh. Its words go first: bash takes --rcfile only before
        // -i.
        start.arguments = {QStringLiteral("--rcfile"),
                           QDir(alias_directory).filePath(QStringLiteral("bashrc"))};
        for (qsizetype index = 0; index < asked.size(); ++index) {
            const auto& argument = asked.at(index);
            if (argument == QLatin1String("-c") || argument == QLatin1String("-s") ||
                argument == QLatin1String("--")) {
                // The command, and every word of it, is the person's own.
                start.arguments += asked.sliced(index);
                break;
            }
            if (argument == QLatin1String("--rcfile") || argument == QLatin1String("--init-file"))
                ++index; // And the file named for it.
            else if (argument != QLatin1String("-l") && argument != QLatin1String("--login") &&
                     argument != QLatin1String("--norc") &&
                     !argument.startsWith(QLatin1String("--rcfile=")) &&
                     !argument.startsWith(QLatin1String("--init-file=")))
                start.arguments.append(argument);
        }
    } else if (name.startsWith(QLatin1String("zsh"))) {
        // zsh reads the files in lapis's zsh folder in place of the person's
        // own; they read those from where ZDOTDIR was, and put ZDOTDIR back.
        start.arguments = asked;
        start.environment.insert(QStringLiteral("ZDOTDIR"),
                                 QDir(alias_directory).filePath(QStringLiteral("zsh")));
        const auto user = qEnvironmentVariable("ZDOTDIR");
        if (!user.isEmpty())
            start.environment.insert(QStringLiteral("LAPIS_USER_ZDOTDIR"), user);
    } else {
        // Any other shell has the aliases first as it starts; what its own
        // startup files then do with PATH is its own.
        start.arguments = asked;
        const auto path = qEnvironmentVariable("PATH");
        start.environment.insert(QStringLiteral("PATH"),
                                 alias_directory + QLatin1Char(':') +
                                     (path.isEmpty() ? QStringLiteral("/usr/bin:/bin") : path));
    }
    return start;
}
} // namespace lapis::session
