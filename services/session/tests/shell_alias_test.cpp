#include "platform/posix/executable.hpp"
#include "shell_alias.hpp"
#include "shell_alias_support.hpp"
#include "terminal_hooks.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QScopeGuard>
#include <csignal>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <stdexcept>
#include <sys/wait.h>
#include <utility>
#include <vector>

namespace {
using lapis::session::AliasPlan;
using lapis::session::AliasSettings;
using lapis::session::AliasTable;
using lapis::session::TerminalHookChannel;
using lapis::session::TerminalHookEvent;
// The pieces the alias tests share.
using namespace lapis::session::tests;

// The keys a Codex command line sets, and the profile it names, before `--`;
// the service reads the same of its own Codex agents.
void codex_words() {
    using lapis::session::codex_config_keys;
    using lapis::session::codex_profile;
    require(codex_config_keys(
                {QStringLiteral("--sandbox"), QStringLiteral("x"), QStringLiteral("-c"),
                 QStringLiteral("a=1"), QStringLiteral("--config"), QStringLiteral("b = 2"),
                 QStringLiteral("--config=c=3"), QStringLiteral("-cd=4"), QStringLiteral("-c=e=5"),
                 QStringLiteral("--"), QStringLiteral("-c"), QStringLiteral("f=6")}) ==
            (QStringList{QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c"),
                         QStringLiteral("d"), QStringLiteral("e")}));
    require(codex_config_keys({QStringLiteral("-c")}).isEmpty());
    require(codex_profile({QStringLiteral("-p"), QStringLiteral("work")}) ==
            QStringLiteral("work"));
    require(codex_profile({QStringLiteral("--profile=fast")}) == QStringLiteral("fast"));
    require(codex_profile({QStringLiteral("-pfast")}) == QStringLiteral("fast"));
    require(codex_profile({QStringLiteral("-p=fast")}) == QStringLiteral("fast"));
    require(codex_profile({QStringLiteral("-p"), QStringLiteral("bad name")}).isEmpty());
    require(codex_profile({QStringLiteral("-p"), QStringLiteral("one"), QStringLiteral("--"),
                           QStringLiteral("-p"), QStringLiteral("two")}) == QStringLiteral("one"));
    require(codex_profile({QStringLiteral("--model"), QStringLiteral("x")}).isEmpty());
}

// The settings read back as they were written; what is not such settings, or
// names a CLI or a nonce cannot have, is refused rather than guessed.
void settings_read_back_and_refuse_drift() {
    using lapis::session::alias_settings_text;
    using lapis::session::parse_alias_settings;
    using lapis::session::valid_alias_name;
    require(valid_alias_name(QStringLiteral("codex")) && valid_alias_name(QStringLiteral("pi-2")));
    for (const auto& name : {QString(), QStringLiteral("Codex"), QStringLiteral("a b"),
                             QStringLiteral("a_b"), QStringLiteral("pi.js"), QString(17, 'a')})
        require(!valid_alias_name(name));

    auto table = parse_alias_settings(settings());
    require(present(table).size() == 3);
    require(present(table).value(QStringLiteral("codex")) ==
            AliasSettings{.arguments = {},
                          .mode = {mode()},
                          .mode_options = {QStringLiteral("--full-auto"), mode(),
                                           QStringLiteral("--sandbox"),
                                           QStringLiteral("--ask-for-approval")},
                          .program = QString(),
                          .overlay = QString(),
                          .hooks = QString(),
                          .nonce = QLatin1String(nonce)});
    const auto& pi = present(table).value(QStringLiteral("pi"));
    require(pi.hooks == QStringLiteral("omp") && pi.overlay == QStringLiteral("/lapis/omp.js") &&
            pi.arguments == QStringList({QStringLiteral("--thinking"), QStringLiteral("high")}));
    auto again = parse_alias_settings(alias_settings_text(present(table)));
    require(present(again).size() == present(table).size());
    for (auto entry = present(table).cbegin(); entry != present(table).cend(); ++entry)
        require(present(again).value(entry.key()) == entry.value());
    // A setting lapis does not know is left alone, for a window that is newer.
    auto newer = parse_alias_settings(
        QStringLiteral(R"({"codex":{"args":[],"settings-of-the-future":[1]}})"));
    require(present(newer).value(QStringLiteral("codex")).arguments.isEmpty());

    const auto refused = [](const QString& text) { return !parse_alias_settings(text); };
    require(refused(QString()) && refused(QStringLiteral("[]")) &&
            refused(QStringLiteral("{\"codex\":7}")) &&
            refused(QStringLiteral("{\"codex\":{\"unknown\":[1,2,3") +
                    QString(qsizetype{70} * 1024, ' ')));
    for (const auto* name : {"Codex", "a b", "a_b", "pi.js", "0123456789abcdefg"})
        require(refused(QStringLiteral("{\"%1\":{}}").arg(QLatin1String(name))));
    for (const auto* body : {"{\"args\":\"--yolo\"}", "{\"args\":[\"\"]}", "{\"args\":[3]}",
                             "{\"modeOptions\":[\"--x\",\"\"]}", "{\"program\":7}",
                             "{\"hooks\":\"Omp\"}", "{\"hooks\":\"a b\"}", "{\"nonce\":\"short\"}",
                             "{\"nonce\":\"0123456789ABCDEF0123456789ABCDEF\"}",
                             "{\"nonce\":\"0000000000000000000000000000000g\"}"})
        require(refused(QStringLiteral("{\"codex\":%1}").arg(QLatin1String(body))));
    QString eight;
    for (int index = 0; index < 8; ++index)
        eight += QStringLiteral("\"c%1\":{},").arg(index);
    require(refused(QStringLiteral("{%1}\"last\":{}}").arg(eight)));
    require(parse_alias_settings(QStringLiteral("{%1}").arg(eight.chopped(1))).has_value());
}

// Typing codex runs this Mac's Codex as lapis starts it. What lapis adds comes
// first, where Codex takes it also before a subcommand; lapis's approval mode
// goes only to the interactive screen, which an opening prompt starts too.
void codex_commands() {
    Shell shell;
    const auto real = stand_in(shell.real.path(), QStringLiteral("codex"), "exit 0\n");
    const auto plan = shell.plan(QStringLiteral("codex"), {});
    require(plan.front && plan.program == real && plan.nonce == QLatin1String(nonce));
    require(plan.arguments.size() == 5 && lapis_first(plan) && adds(plan, mode()) &&
            plan.arguments.at(4) == mode());
    require(
        plan.arguments.at(3) ==
        QStringLiteral(
            R"(notify=["sh","-c","exec python3 -c \"$LAPIS_HOOK_RELAY\" codex \"$1\" 2>/dev/null","lapis"])"));
    require(plan.environment.value(QStringLiteral("LAPIS_ALIAS_ACTIVE")) == QStringLiteral("1"));
    require(plan.environment.value(QStringLiteral("LAPIS_HOOK_NONCE")) == QLatin1String(nonce));
    require(!plan.environment.value(QStringLiteral("PATH")).contains(shell.aliases) &&
            plan.environment.value(QStringLiteral("PATH")).contains(shell.real.path()));
    require(!plan.environment.contains(QStringLiteral("LAPIS_CODEX_PROFILE")));

    for (const auto& typed :
         std::initializer_list<QStringList>{{},
                                            {QStringLiteral("fix the bug")},
                                            {QStringLiteral("resume"), QStringLiteral("--last")},
                                            {QStringLiteral("fork")},
                                            {QStringLiteral("--"), QStringLiteral("--full-auto")},
                                            {QStringLiteral("--model"), QStringLiteral("gpt")}}) {
        const auto screen = shell.plan(QStringLiteral("codex"), typed);
        require(screen.front && lapis_first(screen) && adds(screen, mode()));
        require(typed_last(screen, typed));
    }
    for (const auto& typed : std::initializer_list<QStringList>{
             {QStringLiteral("exec"), QStringLiteral("run the tests")},
             {QStringLiteral("-C"), QStringLiteral("/tmp"), QStringLiteral("exec"),
              QStringLiteral("run the tests")},
             {QStringLiteral("--cd"), QStringLiteral("/tmp"), QStringLiteral("exec")},
             {QStringLiteral("-m"), QStringLiteral("gpt-5"), QStringLiteral("exec")},
             {QStringLiteral("e")},
             {QStringLiteral("review")},
             {QStringLiteral("mcp"), QStringLiteral("list")},
             {QStringLiteral("login")},
             {QStringLiteral("sandbox"), QStringLiteral("sh")},
             {QStringLiteral("doctor")}}) {
        const auto own = shell.plan(QStringLiteral("codex"), typed);
        require(own.front && lapis_first(own) && !adds(own, mode()));
        require(typed_last(own, typed));
    }
    // A command that names its own mode, notify program or update setting
    // keeps it.
    for (const auto& typed : std::initializer_list<QStringList>{
             {QStringLiteral("--full-auto")},
             {mode()},
             {QStringLiteral("--sandbox"), QStringLiteral("read-only")},
             {QStringLiteral("-c"), QStringLiteral("approval_policy=never")},
             {QStringLiteral("--config=sandbox_mode=workspace-write")},
             {QStringLiteral("-capproval_policy=untrusted")}}) {
        const auto own = shell.plan(QStringLiteral("codex"), typed);
        require(lapis_first(own) && typed_last(own, typed));
        require(own.arguments.count(mode()) == typed.count(mode()));
    }
    const QStringList notify_own{QStringLiteral("-c"), QStringLiteral("notify=[\"true\"]")};
    const auto with_notify = shell.plan(QStringLiteral("codex"), notify_own);
    require(adds(with_notify, mode()) && typed_last(with_notify, notify_own));
    require(!brings_notify(with_notify) &&
            with_notify.arguments.count(QStringLiteral("notify=[\"true\"]")) == 1);
    const QStringList update_own{QStringLiteral("-c"),
                                 QStringLiteral("check_for_update_on_startup=true")};
    const auto with_update = shell.plan(QStringLiteral("codex"), update_own);
    require(typed_last(with_update, update_own));
    require(!with_update.arguments.contains(QStringLiteral("check_for_update_on_startup=false")));
    const QStringList literal{QStringLiteral("--"), QStringLiteral("-c"),
                              QStringLiteral("approval_policy=never")};
    const auto prompt = shell.plan(QStringLiteral("codex"), literal);
    require(adds(prompt, mode()) && typed_last(prompt, literal));

    // The person's configured arguments go first to every run: to a
    // subcommand, and to a command that names its own mode. What they set is
    // kept, as a typed word's is.
    auto configured = shell.environment;
    configured.insert(
        QStringLiteral("LAPIS_ALIAS_DIR"),
        shell.table(QStringLiteral(R"({"codex":{"args":["-p","work"],"mode":["--yolo"],)"
                                   R"("modeOptions":["--yolo","--full-auto"]}})")));
    const auto after_lapis = [&](const QStringList& typed) {
        const auto words = shell.plan(QStringLiteral("codex"), typed, configured);
        require(lapis_first(words));
        return words.arguments.mid(4);
    };
    require(after_lapis({}) == QStringList{QStringLiteral("-p"), QStringLiteral("work"), mode()});
    require(
        after_lapis({QStringLiteral("--full-auto")}) ==
        QStringList{QStringLiteral("-p"), QStringLiteral("work"), QStringLiteral("--full-auto")});
    require(after_lapis({QStringLiteral("exec"), QStringLiteral("run it")}) ==
            QStringList{QStringLiteral("-p"), QStringLiteral("work"), QStringLiteral("exec"),
                        QStringLiteral("run it")});
    require(shell.plan(QStringLiteral("codex"), {}, configured)
                .environment.value(QStringLiteral("LAPIS_CODEX_PROFILE")) ==
            QStringLiteral("work"));
    auto own_settings = configured;
    own_settings.insert(QStringLiteral("LAPIS_ALIAS_DIR"),
                        shell.table(QStringLiteral(R"({"codex":{"args":["-c","notify=[\"true\"]"],)"
                                                   R"("mode":["--yolo"]}})")));
    const auto kept = shell.plan(QStringLiteral("codex"), {}, own_settings);
    require(!brings_notify(kept) && kept.arguments.count(QStringLiteral("notify=[\"true\"]")) == 1);

    for (const auto& [typed, profile] : std::initializer_list<std::pair<QStringList, QString>>{
             {{QStringLiteral("-p"), QStringLiteral("work")}, QStringLiteral("work")},
             {{QStringLiteral("--profile=fast")}, QStringLiteral("fast")},
             {{QStringLiteral("-p"), QStringLiteral("bad name")}, QString()},
             {{}, QString()}}) {
        const auto named = shell.plan(QStringLiteral("codex"), typed);
        require(named.environment.value(QStringLiteral("LAPIS_CODEX_PROFILE")) == profile);
    }

    // A CLI that the alias started starts another: the real program, as typed.
    auto nested = shell.environment;
    nested.insert(QStringLiteral("LAPIS_ALIAS_ACTIVE"), QStringLiteral("1"));
    const auto inner = shell.plan(QStringLiteral("codex"), {QStringLiteral("--version")}, nested);
    require(!inner.front && inner.nonce.isEmpty());
    require(inner.environment.contains(QStringLiteral("LAPIS_HOOK_NONCE")) &&
            inner.environment.value(QStringLiteral("LAPIS_HOOK_NONCE")).isEmpty() &&
            inner.environment.contains(QStringLiteral("LAPIS_INVOCATION")) &&
            inner.environment.value(QStringLiteral("LAPIS_INVOCATION")).isEmpty());
    require(inner.arguments == QStringList{QStringLiteral("--version")});

    // No Codex on PATH: nothing runs, and nothing is added to the command.
    auto bare = shell.environment;
    bare.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
    const auto missing = shell.plan(QStringLiteral("codex"), {QStringLiteral("--version")}, bare);
    require(missing.program.isEmpty());
    require(missing.arguments == QStringList{QStringLiteral("--version")});
    // The program the window resolved stands in for a PATH that lacks the CLI.
    auto resolved = bare;
    resolved.insert(QStringLiteral("LAPIS_ALIAS_DIR"),
                    shell.table(QStringLiteral(R"({"codex":{"program":"%1"}})").arg(real)));
    const auto known = shell.plan(QStringLiteral("codex"), {}, resolved);
    require(known.program == real && known.front && !adds(known, mode()));
    require(!known.environment.contains(QStringLiteral("LAPIS_HOOK_NONCE")));
    require(
        !lapis::session::plan_alias(QStringLiteral("gemini"), {}, shell.environment, shell.self));
}

// Typing claude starts Claude Code as lapis starts it on another machine: its
// hooks report through the terminal. A command with settings of its own keeps
// them.
void claude_commands() {
    Shell shell;
    stand_in(shell.real.path(), QStringLiteral("claude"), "exit 0\n");
    for (const auto& typed : std::initializer_list<QStringList>{
             {},
             {QStringLiteral("explain this")},
             {QStringLiteral("--continue")},
             {QStringLiteral("--"), QStringLiteral("--dangerously-skip-permissions")},
             {QStringLiteral("--"), QStringLiteral("--settings")}}) {
        const auto plan = shell.plan(QStringLiteral("claude"), typed);
        require(plan.front && adds(plan, skip()) && hook_settings(plan));
        // lapis's settings come first, then the approval mode, then the words typed.
        require(plan.arguments.at(0) == QStringLiteral("--settings") &&
                plan.arguments.at(2) == skip() && typed_last(plan, typed));
        require(plan.arguments.count(skip()) == typed.count(skip()) + 1);
        require(plan.environment.value(QStringLiteral("LAPIS_HOOK_NONCE")) == QLatin1String(nonce));
    }
    // A subcommand or a run that answers and exits takes no approval mode.
    for (const auto& typed : std::initializer_list<QStringList>{
             {QStringLiteral("-p"), QStringLiteral("hi")},
             {QStringLiteral("--print")},
             {QStringLiteral("mcp"), QStringLiteral("add"), QStringLiteral("x")},
             {QStringLiteral("--permission-mode"), QStringLiteral("plan")},
             {QStringLiteral("doctor")},
             {QStringLiteral("explain this"), QStringLiteral("-p")}}) {
        const auto plan = shell.plan(QStringLiteral("claude"), typed);
        require(plan.front && !adds(plan, skip()) && hook_settings(plan));
        require(typed_last(plan, typed));
    }
    for (const auto& typed : std::initializer_list<QStringList>{
             {QStringLiteral("--settings"), QStringLiteral("mine.json")},
             {QStringLiteral("--settings={\"a\":1}")},
             {QStringLiteral("--bare")},
             {QStringLiteral("--safe-mode")},
             {QStringLiteral("install"), QStringLiteral("--settings")}}) {
        const auto plan = shell.plan(QStringLiteral("claude"), typed);
        require(plan.front && !hook_settings(plan) && typed_last(plan, typed));
    }
    auto no_relay = shell.environment;
    no_relay.remove(QStringLiteral("LAPIS_HOOK_RELAY"));
    const auto plain = shell.plan(QStringLiteral("claude"), {}, no_relay);
    require(plain.arguments == QStringList{skip()});
}

// OMP goes by the name of its binary (pi): its alias reports as omp and loads
// lapis's extension beside the person's own overlays.
void omp_goes_by_its_own_name() {
    Shell shell;
    stand_in(shell.real.path(), QStringLiteral("pi"), "exit 0\n");
    const auto overlay = QStringLiteral("/lapis/omp.js");
    const auto thinking = QStringList{QStringLiteral("--thinking"), QStringLiteral("high")};
    const auto plan = shell.plan(QStringLiteral("pi"), {QStringLiteral("hello")});
    require(plan.front && typed_last(plan, {QStringLiteral("hello")}));
    require(plan.arguments.mid(0, thinking.size()) == thinking);
    require(plan.environment.value(QStringLiteral("PI_CONFIG_FILES")) == overlay);
    require(plan.environment.value(QStringLiteral("LAPIS_HOOK_NONCE")) == QLatin1String(nonce));
    // A subcommand, a run that answers and exits, and a command that names its
    // own tools take no approval mode; the extension loads all the same.
    for (const auto& typed :
         std::initializer_list<QStringList>{{QStringLiteral("list")},
                                            {QStringLiteral("--print"), QStringLiteral("x")},
                                            {QStringLiteral("--tools"), QStringLiteral("read")},
                                            {QStringLiteral("config")}}) {
        const auto own = shell.plan(QStringLiteral("pi"), typed);
        // The person's configured arguments go to every run of the CLI.
        require(own.arguments == thinking + typed);
        require(own.environment.value(QStringLiteral("PI_CONFIG_FILES")) == overlay);
    }
    auto overlays = shell.environment;
    overlays.insert(QStringLiteral("PI_CONFIG_FILES"), QStringLiteral("a.js:b.js"));
    const auto beside = shell.plan(QStringLiteral("pi"), {QStringLiteral("list")}, overlays);
    require(beside.environment.value(QStringLiteral("PI_CONFIG_FILES")) ==
            QStringLiteral("a.js:b.js:") + overlay);
    overlays.insert(QStringLiteral("PI_CONFIG_FILES"), overlay);
    const auto already = shell.plan(QStringLiteral("pi"), {QStringLiteral("list")}, overlays);
    require(!already.environment.contains(QStringLiteral("PI_CONFIG_FILES")));
}

// The program behind an alias is the first executable of that name on PATH,
// past the folder of lapis's links and this binary wherever a link reaches it.
void the_real_program_is_found_behind_the_alias() {
    Shell shell;
    require(shell.self == QCoreApplication::applicationFilePath());
    const auto real = stand_in(shell.real.path(), QStringLiteral("codex"), "exit 0\n");
    Folder elsewhere;
    Folder empty;
    require(QFile::link(shell.self, elsewhere.file(QStringLiteral("codex"))));
    write(empty.file(QStringLiteral("codex")), "not executable\n");
    lapis::session::ProgramSearch search;
    search.self = shell.self;
    search.alias_directory = shell.aliases;
    for (const auto& path :
         {shell.aliases + QLatin1Char(':') + elsewhere.path() + QLatin1Char(':') + empty.path() +
              QLatin1Char(':') + shell.real.path(),
          elsewhere.path() + QLatin1Char(':') + shell.real.path(),
          shell.real.path() + QLatin1Char(':') + elsewhere.path()}) {
        search.path = path;
        require(lapis::session::real_program(QStringLiteral("codex"), search, QString()) == real);
    }
    search.path = empty.path() + QLatin1Char(':') + elsewhere.path();
    require(lapis::session::real_program(QStringLiteral("codex"), search, QString()).isEmpty());
    require(lapis::session::real_program(QStringLiteral("codex"), search, real) == real);
    require(lapis::session::real_program(QStringLiteral("codex"), search,
                                         elsewhere.file(QStringLiteral("codex")))
                .isEmpty());
    require(lapis::session::real_program(QStringLiteral("claude"), search, QString()).isEmpty());
    // Without its own path nothing is looked up: this binary could not leave
    // itself out, and the window's program is not returned in its place.
    search.self = QString();
    require(lapis::session::real_program(QStringLiteral("codex"), search, real).isEmpty());
}

// The alias's frames are hook events the service authenticates by the nonce
// and strips from the screen; they reach the service through the terminal
// device the service named, and through nothing else.
void frames_reach_the_service_through_the_terminal() {
    using lapis::session::alias_frame;
    using lapis::session::write_alias_frame;
    Terminal terminal;
    const auto started = alias_frame(QLatin1String(nonce), true);
    const auto ended = alias_frame(QLatin1String(nonce), false);
    const auto event = [](const QByteArray& frame) {
        const QByteArrayView view(frame);
        const auto payload = view.sliced(
            view.indexOf(';', sizeof("\x1b]7717;lapis-event;") - 1 + sizeof(nonce) - 1) + 1);
        require(payload.back() == '\x07');
        return QJsonDocument::fromJson(QByteArray::fromBase64(payload.chopped(1).toByteArray()))
            .object();
    };
    require(event(started) == QJsonObject({{"event", "start"}, {"type", "lapis-alias"}}));
    require(event(ended) == QJsonObject({{"event", "end"}, {"type", "lapis-alias"}}));

    require(!write_alias_frame(QString(), started));
    require(!write_alias_frame(QDir::tempPath(), started));
    require(
        !write_alias_frame(QDir::temp().filePath(QStringLiteral("lapis-no-such-tty")), started));
    TerminalHookChannel channel;
    std::vector<TerminalHookEvent> events;
    // A frame no CLI is bound for is swallowed, and reaches no one.
    require(channel.filter(started, events).isEmpty() && events.empty());
    require(channel.bind("codex", nonce));
    require(channel.bind("claude", QByteArray(32, 'f')));
    require(channel.filter("a" + started + "b" + ended + "c", events) == "abc");
    require(events.size() == 2);
    require(events.at(0).cli == QStringLiteral("codex") &&
            events.at(0).source.value("event") == QStringLiteral("start") &&
            events.at(0).source.value("type") == QStringLiteral("lapis-alias"));
    require(events.at(1).cli == QStringLiteral("codex") &&
            events.at(1).source.value("event") == QStringLiteral("end"));
    events.clear();
    require(channel.filter(alias_frame(QByteArray(32, 'f'), true), events).isEmpty() &&
            events.size() == 1 && events.front().cli == QStringLiteral("claude"));

    require(write_alias_frame(terminal.name, started) && write_alias_frame(terminal.name, ended));
    events.clear();
    require(channel.filter(terminal.taken(), events).isEmpty() && events.size() == 2);
}

// Run as an alias, the binary starts the real CLI with lapis's words, tells
// the service it is in front, and ends as the CLI did: by its status, by the
// signal that ended it, and never by a ^C the CLI went on through.
void the_alias_runs_the_cli_and_reports_its_end() {
    using lapis::session::alias_invocation;
    using lapis::session::prepare_alias_directory;
    using lapis::session::run_alias;
    Shell shell;
    auto table = lapis::session::parse_alias_settings(settings());
    QString error;
    require(prepare_alias_directory(shell.aliases, present(table), shell.self, &error) &&
            error.isEmpty());
    auto environment = shell.environment;
    // The folder of lapis's links is first on PATH, as in a lapis Shell.
    environment.insert(QStringLiteral("PATH"), shell.aliases + QLatin1Char(':') +
                                                   environment.value(QStringLiteral("PATH")));
    const auto cli = [&](const QByteArray& body) {
        return stand_in(shell.real.path(), QStringLiteral("codex"), body);
    };
    // What the tree of the shell carries, as the service passes it: the
    // terminal, and the markers of a parent agent's tool shell.
    const QHash<QString, QString> carried{
        {QStringLiteral("CODEX_SANDBOX"), QStringLiteral("network-only")},
        {QStringLiteral("CLAUDECODE"), QStringLiteral("1")},
        {QStringLiteral("CLAUDE_CODE_EFFORT_LEVEL"), QStringLiteral("high")}};
    const auto frames = [&environment, &shell, &carried](const QStringList& typed,
                                                         Terminal& terminal) {
        environment.insert(QStringLiteral("LAPIS_HOOK_TTY"), terminal.name);
        return in_child([&] {
            for (auto entry = carried.cbegin(); entry != carried.cend(); ++entry)
                qputenv(entry.key().toLocal8Bit(), entry.value().toLocal8Bit());
            qputenv("LAPIS_HOOK_TTY", terminal.name.toLocal8Bit());
            return run_alias(QStringLiteral("codex"), typed, environment, shell.self);
        });
    };
    Terminal terminal;
    cli("[ \"$LAPIS_HOOK_NONCE\" = " + QByteArray(nonce) +
        " ] && [ \"$LAPIS_ALIAS_ACTIVE\" = 1 ] || "
        "exit 9\n"
        "case $LAPIS_HOOK_TTY in /dev/*) ;; *) exit 8 ;; esac\n"
        "case $PATH in *\"/aliases\"*) exit 6 ;; esac\n"
        // A CLI lapis starts is a top-level session, as an agent's is: the
        // markers go, the person's settings stay.
        "[ -z \"$CODEX_SANDBOX\" ] && [ -z \"$CLAUDECODE\" ] && "
        "[ \"$CLAUDE_CODE_EFFORT_LEVEL\" = high ] || exit 5\n"
        "exit 7\n");
    const auto status = frames({QStringLiteral("exec"), QStringLiteral("x")}, terminal);
    require(WIFEXITED(status) && WEXITSTATUS(status) == 7);
    TerminalHookChannel channel;
    require(channel.bind("codex", nonce));
    std::vector<TerminalHookEvent> events;
    require(channel.filter(terminal.taken(), events).isEmpty());
    require(events.size() == 2 && events.front().source.value("event") == QStringLiteral("start") &&
            events.back().source.value("event") == QStringLiteral("end"));

    // A ^C the CLI goes on through ends neither the waiting nor the frames.
    Terminal interrupted;
    cli("trap '' INT QUIT\nkill -INT 0\nexit 3\n");
    const auto survived = frames({}, interrupted);
    require(WIFEXITED(survived) && WEXITSTATUS(survived) == 3);
    events.clear();
    require(channel.filter(interrupted.taken(), events).isEmpty() && events.size() == 2);

    // A CLI that a signal ended reports that signal, as if it had run alone.
    Terminal killed;
    cli("kill -TERM $$\n");
    const auto signalled = frames({}, killed);
    require(WIFSIGNALED(signalled) && WTERMSIG(signalled) == SIGTERM);
    events.clear();
    require(channel.filter(killed.taken(), events).isEmpty() && events.size() == 2);

    // Nothing to run, a name lapis does not alias, and the two ways in.
    auto none = environment;
    none.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
    const auto missing = in_child([&] {
        return run_alias(QStringLiteral("codex"), {QStringLiteral("--version")}, none, shell.self);
    });
    require(WIFEXITED(missing) && WEXITSTATUS(missing) == 127);
    stand_in(shell.real.path(), QStringLiteral("other"), "echo \"$*\" >/dev/null\nexit 4\n");
    const auto other = in_child([&] {
        return run_alias(QStringLiteral("other"), {QStringLiteral("as"), QStringLiteral("typed")},
                         environment, shell.self);
    });
    require(WIFEXITED(other) && WEXITSTATUS(other) == 4);
}

// The entry of the binary itself: reached through a link named after a CLI,
// or started as `--lapis-alias CLI`; and a CLI typed with those words in its
// own keeps them.
void the_binary_is_entered_by_a_link_or_by_its_flag() {
    using lapis::session::alias_invocation;
    using lapis::session::prepare_alias_directory;
    Shell shell;
    auto table = lapis::session::parse_alias_settings(settings());
    QString error;
    require(prepare_alias_directory(shell.aliases, present(table), shell.self, &error) &&
            error.isEmpty());
    stand_in(shell.real.path(), QStringLiteral("codex"), "exit 7\n");
    auto environment = shell.environment;
    // The folder of lapis's links is first on PATH, as in a lapis Shell.
    environment.insert(QStringLiteral("PATH"), shell.aliases + QLatin1Char(':') +
                                                   environment.value(QStringLiteral("PATH")));
    QHash<QByteArray, QByteArray> previous;
    for (const auto& key : environment.keys()) {
        const auto name = key.toLocal8Bit();
        previous.insert(name, qgetenv(name));
        qputenv(name, environment.value(key).toLocal8Bit());
    }
    const auto restore = qScopeGuard([&previous] {
        for (auto entry = previous.cbegin(); entry != previous.cend(); ++entry) {
            if (entry.value().isNull())
                qunsetenv(entry.key());
            else
                qputenv(entry.key(), entry.value());
        }
    });
    char link[] = "codex";
    char other_link[] = "claude";
    char program[] = "lapis_shell_alias_tests";
    char flag[] = "--lapis-alias";
    char word[] = "exec";
    char* as_link[] = {link, nullptr};
    char* as_self[] = {program, nullptr};
    char* named[] = {program, flag, link, word, nullptr};
    // `codex --lapis-alias claude exec`: the person's words for Codex.
    char* typed_flag[] = {link, flag, other_link, word, nullptr};
    require(!alias_invocation(1, as_self));
    for (auto** words : {as_link, named, typed_flag}) {
        const int count = words == as_link ? 1 : 4;
        const auto entered = in_child([&] {
            if (const auto status = alias_invocation(count, words))
                return *status;
            throw std::runtime_error("no alias for words the test expected one for");
        });
        require(WIFEXITED(entered) && WEXITSTATUS(entered) == 7);
    }
}

// A link of a lapis Shell whose settings cannot be read is still that Shell's
// alias: the real program runs as typed, and never a start of the service.
void a_link_whose_settings_cannot_be_read_runs_the_real_program() {
    using lapis::session::alias_invocation;
    Shell shell;
    Folder elsewhere;
    stand_in(elsewhere.path(), QStringLiteral("codex"), "exit 7\n");
    require(QDir().mkpath(shell.aliases) &&
            QFile::link(shell.self, QDir(shell.aliases).filePath(QStringLiteral("codex"))));
    auto environment = shell.environment;
    environment.insert(QStringLiteral("PATH"), elsewhere.path() + QLatin1Char(':') +
                                                   environment.value(QStringLiteral("PATH")));
    QHash<QByteArray, QByteArray> previous;
    for (const auto& key : environment.keys()) {
        const auto name = key.toLocal8Bit();
        previous.insert(name, qgetenv(name));
        qputenv(name, environment.value(key).toLocal8Bit());
    }
    const auto restore = qScopeGuard([&previous] {
        for (auto entry = previous.cbegin(); entry != previous.cend(); ++entry) {
            if (entry.value().isNull())
                qunsetenv(entry.key());
            else
                qputenv(entry.key(), entry.value());
        }
    });
    // The link is there and its settings are not readable: a truncated table.
    write(QDir(shell.aliases).filePath(QStringLiteral("aliases.json")), "{\"codex\":{\"mo");
    auto link_bytes = QFile::encodeName(QDir(shell.aliases).filePath(QStringLiteral("codex")));
    char* link = link_bytes.data();
    char* as_link[] = {link, nullptr};
    const int entered = in_child([&] {
        if (const auto status = alias_invocation(1, as_link))
            return *status;
        throw std::runtime_error("a link of a Shell was taken for a start of the service");
    });
    require(WIFEXITED(entered) && WEXITSTATUS(entered) == 7);
}

// A name with a slash, or one a CLI cannot have, is looked up nowhere; and a
// signal sent to the waiting alias process alone goes on to the CLI, whose
// end is still reported.
void a_name_is_only_a_name_and_a_signal_reaches_the_cli() {
    using lapis::session::prepare_alias_directory;
    using lapis::session::run_alias;
    Shell shell;
    auto table = lapis::session::parse_alias_settings(settings());
    QString error;
    require(prepare_alias_directory(shell.aliases, present(table), shell.self, &error) &&
            error.isEmpty());
    auto environment = shell.environment;
    environment.insert(QStringLiteral("PATH"), shell.aliases + QLatin1Char(':') +
                                                   environment.value(QStringLiteral("PATH")));
    // A file where a name with a slash would lead.
    write(shell.real.file(QStringLiteral("codex")), "exit 7\n", true);
    for (const auto* name : {"../real/codex", "/bin/ls", "real/codex", "Codex", "co dex"})
        require(lapis::session::real_program(QLatin1String(name),
                                             {environment.value("PATH"), shell.aliases, shell.self},
                                             shell.real.file(QStringLiteral("codex")))
                    .isEmpty());

    // The CLI, started, sends SIGTERM to the process waiting for it alone and
    // goes on: the waiting goes on to the CLI, whose end is still reported,
    // and the waiting ends as the CLI did. Not under ThreadSanitizer: its
    // runtime, in a process forked from one with threads, runs the signal's
    // handler only after the wait it interrupted (traced 2026-12-13), so the
    // signal cannot reach the CLI in time there. The alias itself is never
    // built with it.
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
    std::cout << "shell-alias: the signal case is not run under ThreadSanitizer\n";
    return;
#endif
#endif
    // The CLI says itself that the TERM reached it, which only the alias sends.
    stand_in(shell.real.path(), QStringLiteral("codex"),
             ("trap 'echo forwarded > \"" + shell.real.file(QStringLiteral("term")) +
              "\"; trap - TERM; kill -TERM $$' TERM\n"
              "waiting=$PPID\n(sleep 0.3; kill -TERM \"$waiting\") &\nsleep 3\n")
                 .toUtf8());
    TerminalHookChannel channel;
    require(channel.bind("codex", nonce));
    Terminal terminal;
    environment.insert(QStringLiteral("LAPIS_HOOK_TTY"), terminal.name);
    const auto forwarding =
        in_child([&] { return run_alias(QStringLiteral("codex"), {}, environment, shell.self); });
    require(WIFSIGNALED(forwarding) && WTERMSIG(forwarding) == SIGTERM);
    require(QFile::exists(shell.real.file(QStringLiteral("term"))));
    std::vector<TerminalHookEvent> events;
    require(channel.filter(terminal.taken(), events).isEmpty() && events.size() == 2 &&
            events.front().source.value("event") == QStringLiteral("start") &&
            events.back().source.value("event") == QStringLiteral("end"));

    // A CLI that takes the TERM and then ends by itself: the TERM reached it,
    // and the waiting ends as it did, not by the copy of the TERM left pending
    // in this process while the mask was held.
    require(QFile::remove(shell.real.file(QStringLiteral("term"))));
    stand_in(shell.real.path(), QStringLiteral("codex"),
             ("trap 'echo forwarded > \"" + shell.real.file(QStringLiteral("term")) +
              "\"' TERM\n"
              "waiting=$PPID\n(sleep 0.3; kill -TERM \"$waiting\") &\nsleep 1\nexit 0\n")
                 .toUtf8());
    Terminal second_terminal;
    environment.insert(QStringLiteral("LAPIS_HOOK_TTY"), second_terminal.name);
    const auto kept =
        in_child([&] { return run_alias(QStringLiteral("codex"), {}, environment, shell.self); });
    require(WIFEXITED(kept) && WEXITSTATUS(kept) == 0);
    require(QFile::exists(shell.real.file(QStringLiteral("term"))));
    events.clear();
    require(channel.filter(second_terminal.taken(), events).isEmpty() && events.size() == 2 &&
            events.back().source.value("event") == QStringLiteral("end"));
}

// The folder of links and startup files is made once for all lapis Shells, is
// private, and refuses to replace anything that is not its own.
void the_alias_folder_is_made_and_kept_safe() {
    using lapis::session::prepare_alias_directory;
    Folder runtime;
    const auto directory = runtime.file(QStringLiteral("aliases"));
    AliasTable table;
    table.insert(QStringLiteral("codex"), alias({}, QString(), QLatin1String(nonce)));
    table.insert(QStringLiteral("pi"), alias({}, QStringLiteral("omp")));
    const auto self = lapis::session::posix::executable_path();
    QString error;
    const QDir folder(directory);
    const auto entries = [&folder] {
        return folder.entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot);
    };
    require(prepare_alias_directory(directory, table, self, &error) && error.isEmpty());
    require(entries().size() == 6);
    for (const auto& path : {directory, folder.filePath(QStringLiteral("zsh"))})
        require(owner_only(path));
    // The settings, with their nonces, are a private file here and nowhere else.
    const auto settings_file = folder.filePath(QStringLiteral("aliases.json"));
    // 0600: reading and writing for the owner (which Qt reports again as the
    // user), nothing for anyone else.
    const auto secret = QFile::permissions(settings_file);
    const auto allowed = QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser;
    require(!(secret & ~allowed) && read(settings_file).contains(nonce) &&
            read(settings_file).contains("\"codex\"") && read(settings_file).contains("\"pi\""));
    require(
        read(folder.filePath(QStringLiteral("bashrc"))).contains("\"$LAPIS_ALIAS_DIR/env.sh\"") &&
        read(folder.filePath(QStringLiteral("bashrc"))).contains("\"$HOME/.bash_profile\"") &&
        read(folder.filePath(QStringLiteral("bashrc"))).contains("PROMPT_COMMAND") &&
        read(folder.filePath(QStringLiteral("env.sh")))
            .contains("PATH=\"$LAPIS_ALIAS_DIR:$PATH\"") &&
        read(folder.filePath(QStringLiteral("zsh/.zshenv"))).contains("LAPIS_USER_ZDOTDIR") &&
        read(folder.filePath(QStringLiteral("zsh/.zprofile"))).contains(".zprofile") &&
        read(folder.filePath(QStringLiteral("zsh/.zshrc")))
            .contains("ZDOTDIR=\"$LAPIS_USER_ZDOTDIR\"") &&
        read(folder.filePath(QStringLiteral("zsh/.zshrc"))).contains("precmd_functions+="));
    for (const auto* name : {"codex", "pi"})
        require(QFileInfo(folder.filePath(QLatin1String(name))).symLinkTarget() == self);
    // Again: nothing is left half-made, and the links stay as they were.
    require(prepare_alias_directory(directory, table, self, &error) && entries().size() == 6);

    // A link of lapis's to a CLI no longer aliased, and a staged link left
    // behind, go; a link of the person's stays.
    table.remove(QStringLiteral("pi"));
    const auto staged = folder.filePath(QStringLiteral("pi.new-123"));
    const auto persons = folder.filePath(QStringLiteral("theirs"));
    require(QFile::link(self, staged) && QFile::link(QStringLiteral("/bin/ls"), persons));
    require(prepare_alias_directory(directory, table, self, &error) && entries().size() == 6);
    require(!QFileInfo::exists(folder.filePath(QStringLiteral("pi"))) &&
            !QFileInfo::exists(staged) &&
            QFileInfo(persons).symLinkTarget() == QStringLiteral("/bin/ls") &&
            QFileInfo(folder.filePath(QStringLiteral("codex"))).symLinkTarget() == self);
    table.insert(QStringLiteral("pi"), alias({}, QStringLiteral("omp")));
    require(QFile::remove(persons));

    // A file of the person's where a link goes is never replaced.
    const auto link = folder.filePath(QStringLiteral("codex"));
    require(QFile::remove(link));
    write(link, "the person's own codex\n");
    require(!prepare_alias_directory(directory, table, self, &error));
    require(error.contains(QStringLiteral("not a lapis alias")) &&
            read(link) == "the person's own codex\n");
    require(QFile::remove(link));
    // A link at a name of the table, to an earlier binary of lapis's at
    // another path, is replaced: the name is lapis's, whatever it pointed to.
    require(QFile::link(QStringLiteral("/bin/ls"), link));
    error.clear();
    require(prepare_alias_directory(directory, table, self, &error) && error.isEmpty());
    require(QFileInfo(link).symLinkTarget() == self);
    // A startup file that is a link is not read in place of lapis's.
    const auto env = folder.filePath(QStringLiteral("env.sh"));
    require(QFile::remove(env) && QFile::link(self, env));
    require(!prepare_alias_directory(directory, table, self, &error));
    require(error.contains(QStringLiteral("symbolic link")));
    require(QFile::remove(env));
    require(prepare_alias_directory(directory, table, self, &error));
}

// A folder others can read, or a link in place of one, gets nothing of
// lapis's, and is never chmodded.
void an_exposed_folder_is_refused() {
    using lapis::session::prepare_alias_directory;
    Folder runtime;
    const auto elsewhere = runtime.file(QStringLiteral("elsewhere"));
    const auto directory = runtime.file(QStringLiteral("aliases"));
    require(QDir().mkpath(elsewhere) && QFile::link(elsewhere, directory));
    const auto self = lapis::session::posix::executable_path();
    QString error;
    AliasTable table;
    table.insert(QStringLiteral("codex"), alias());
    require(!prepare_alias_directory(directory, table, self, &error));
    require(error.contains(QStringLiteral("not a folder of yours")) &&
            QDir(elsewhere).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    // A folder others can read gets nothing of lapis's, and is never chmodded.
    require(QFile::remove(directory));
    const auto exposed =
        QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner | QFile::ReadGroup | QFile::ExeGroup;
    require(QDir().mkpath(directory) && QFile::setPermissions(directory, exposed));
    require(!prepare_alias_directory(directory, table, self, &error));
    require((QFile::permissions(directory) & exposed) == exposed && !owner_only(directory) &&
            QDir(directory).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
}

// The words lapis starts each shell with, for the ones the window asked for.
void shell_start_words() {
    using lapis::session::shell_start;
    const QString program = QStringLiteral("/opt/homebrew/bin/bash");
    const auto directory = QStringLiteral("/runtime/aliases");
    const auto bash = shell_start(program,
                                  {QStringLiteral("-l"), QStringLiteral("-i"),
                                   QStringLiteral("--rcfile"), QStringLiteral("/the/other.rc"),
                                   QStringLiteral("-O"), QStringLiteral("histverify")},
                                  directory);
    require(
        bash.arguments ==
        (QStringList{QStringLiteral("--rcfile"), QStringLiteral("/runtime/aliases/bashrc"),
                     QStringLiteral("-i"), QStringLiteral("-O"), QStringLiteral("histverify")}));
    require(bash.arguments.first() == QStringLiteral("--rcfile") && bash.environment.isEmpty());
    const auto zsh = shell_start(QStringLiteral("/bin/zsh"),
                                 {QStringLiteral("-l"), QStringLiteral("-i")}, directory);
    require(zsh.arguments == QStringList({QStringLiteral("-l"), QStringLiteral("-i")}));
    require(zsh.environment.value(QStringLiteral("ZDOTDIR")) ==
            QStringLiteral("/runtime/aliases/zsh"));
    require(!zsh.environment.contains(QStringLiteral("LAPIS_USER_ZDOTDIR")));
    const auto previous = qgetenv("ZDOTDIR");
    qputenv("ZDOTDIR", "/the/person's");
    const auto restore = qScopeGuard([&previous] {
        if (previous.isNull())
            qunsetenv("ZDOTDIR");
        else
            qputenv("ZDOTDIR", previous);
    });
    require(shell_start(QStringLiteral("zsh-5.9"), {}, directory)
                .environment.value(QStringLiteral("LAPIS_USER_ZDOTDIR")) ==
            QStringLiteral("/the/person's"));
    const auto fish = shell_start(QStringLiteral("/opt/homebrew/bin/fish"),
                                  {QStringLiteral("-l"), QStringLiteral("-i")}, directory);
    require(fish.arguments == QStringList({QStringLiteral("-l"), QStringLiteral("-i")}));
    require(
        fish.environment.value(QStringLiteral("PATH")).startsWith(directory + QLatin1Char(':')));
}

// The shells of this Mac start a lapis Shell so that it reads the person's
// own startup files and still finds the aliases first, though those put a
// folder of their own first on PATH when the shell starts and again at every
// prompt, as nvm, mise and direnv do.
void shells_put_the_aliases_first() {
    using lapis::session::prepare_alias_directory;
    using lapis::session::shell_start;
    struct ShellOnThisMac {
        const char* program;
        bool array_prompt; // The PROMPT_COMMAND of bash 5.1 and later.
    };
    unsigned exercised = 0;
    for (const auto& [program, array_prompt] :
         std::initializer_list<ShellOnThisMac>{{"/bin/bash", false},
                                               {"/opt/homebrew/bin/bash", true},
                                               {"/bin/zsh", false},
                                               {"/opt/homebrew/bin/zsh", false}}) {
        if (!QFileInfo::exists(QLatin1String(program)))
            continue; // Not installed here.
        ++exercised;
        const QString shell = QLatin1String(program);
        const bool bash = QFileInfo(shell).fileName() == QLatin1String("bash");
        Folder home;
        Folder real;
        Folder runtime;
        const auto aliases = runtime.file(QStringLiteral("aliases"));
        const auto self = lapis::session::posix::executable_path();
        AliasTable table;
        table.insert(QStringLiteral("codex"), alias({mode()}, QString(), QLatin1String(nonce)));
        QString error;
        require(prepare_alias_directory(aliases, table, self, &error) && error.isEmpty());
        stand_in(real.path(), QStringLiteral("codex"), R"sh(echo "real codex: $*"
)sh");
        write(home.file(QStringLiteral(".zshenv")), "export LAPIS_TEST_ZSHENV=read\n");
        write(home.file(QStringLiteral(".zprofile")), "export LAPIS_TEST_ZPROFILE=read\n");
        write(home.file(QStringLiteral(".zshrc")), "export PATH=\"$LAPIS_TEST_BIN:$PATH\"\n"
                                                   "nvmish() { path=(\"$LAPIS_TEST_BIN\" $path) }\n"
                                                   "precmd_functions+=(nvmish)\n");
        write(home.file(QStringLiteral(".zlogin")), "export LAPIS_TEST_ZLOGIN=read\n");
        write_text(
            home.file(QStringLiteral(".bash_profile")),
            "export PATH=\"$LAPIS_TEST_BIN:$PATH\"\n"
            "export LAPIS_TEST_PROFILE=read\n"
            "nvmish() { PATH=\"$LAPIS_TEST_BIN:$PATH\"; }\n"
            "PROMPT_COMMAND=" +
                (array_prompt ? QStringLiteral("(nvmish other)") : QStringLiteral("nvmish")) +
                "\n");
        const auto start =
            shell_start(shell, {QStringLiteral("-l"), QStringLiteral("-i")}, aliases);
        QProcessEnvironment environment;
        environment.insert(QStringLiteral("HOME"), home.path());
        environment.insert(QStringLiteral("PATH"), QStringLiteral("/usr/bin:/bin"));
        environment.insert(QStringLiteral("TERM"), QStringLiteral("dumb"));
        environment.insert(QStringLiteral("LAPIS_TEST_BIN"), real.path());
        environment.insert(QStringLiteral("LAPIS_ALIAS_DIR"), aliases);
        environment.insert(QStringLiteral("LAPIS_HOOK_RELAY"), QStringLiteral("print(1)"));
        for (auto entry = start.environment.cbegin(); entry != start.environment.cend(); ++entry)
            environment.insert(entry.key(), entry.value());
        const auto count =
            QStringLiteral("$(echo $PATH | tr : '\\n' | grep -c -x -e \"$LAPIS_ALIAS_DIR\")");
        const auto state =
            bash ? QStringLiteral("echo \"profile=$LAPIS_TEST_PROFILE count=%1\"").arg(count)
                 : QStringLiteral("echo \"zdot=$ZDOTDIR zshenv=$LAPIS_TEST_ZSHENV "
                                  "zprofile=$LAPIS_TEST_ZPROFILE "
                                  "zlogin=$LAPIS_TEST_ZLOGIN count=%1\"")
                       .arg(count);
        const auto output =
            run_shell(shell, start.arguments, environment,
                      QStringLiteral("command -v codex\ncodex --version\n:\n:\n:\n%1\n"
                                     "env | grep -q %2 && echo nonce-seen || echo nonce-private\n"
                                     "exit\n")
                          .arg(state, QLatin1String(nonce)));
        const auto lines = output.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
        require(lines.size() == 4);
        // The nonce is in the private file alone: a program started in the
        // shell does not inherit it.
        require(lines.at(3) == QStringLiteral("nonce-private"));
        require(lines.at(0) == QDir(aliases).filePath(QStringLiteral("codex")));
        require(lines.at(1).startsWith(
            QStringLiteral("real codex: -c check_for_update_on_startup=false -c notify=")));
        // A run that answers and exits takes no approval mode.
        require(!lines.at(1).contains(mode()) && lines.at(1).endsWith(QStringLiteral("--version")));
        require(lines.at(2).endsWith(QStringLiteral("count=1")) &&
                lines.at(2).contains(QStringLiteral("=read")));
        if (bash)
            require(lines.at(2).startsWith(QStringLiteral("profile=read")));
        else
            require(lines.at(2).startsWith(QStringLiteral("zdot=") + home.path()));
    }
    require(exercised >= 2); // bash and zsh, the shells of macOS.
}
} // namespace

int main(int argc, char** argv) {
    // This binary is also the alias's link in the tests below.
    if (const auto status = lapis::session::alias_invocation(argc, argv); status)
        return *status;
    QCoreApplication application{argc, argv};
    // The ZDOTDIR of the shell that runs the tests is not a fixture of them:
    // every test builds the environment its shell is to read.
    qunsetenv("ZDOTDIR");
    try {
        codex_words();
        settings_read_back_and_refuse_drift();
        codex_commands();
        claude_commands();
        omp_goes_by_its_own_name();
        the_real_program_is_found_behind_the_alias();
        a_link_whose_settings_cannot_be_read_runs_the_real_program();
        frames_reach_the_service_through_the_terminal();
        the_alias_runs_the_cli_and_reports_its_end();
        the_binary_is_entered_by_a_link_or_by_its_flag();
        a_name_is_only_a_name_and_a_signal_reaches_the_cli();
        the_alias_folder_is_made_and_kept_safe();
        an_exposed_folder_is_refused();
        shell_start_words();
        shells_put_the_aliases_first();
        std::cout << "shell-alias: ok\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
