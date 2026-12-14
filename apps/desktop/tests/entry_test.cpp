// The outside-in entry: `lapis [FOLDER]` typed in another terminal. What the
// command line is read as, what the window holding the workspace does with the
// request over its own socket, and two real desktop binaries handing a folder
// from one to the other.
#include "entry.hpp"
#include "launch_options.hpp"
#include "workspace.hpp"
#include "workspace_control.hpp"
#include "workspace_test_support.hpp"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QProcess>
#include <QProcessEnvironment>
#include <QScopeGuard>
#include <QSemaphore>
#include <QStringList>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

namespace {
using lapis::desktop::Agent;
using lapis::desktop::AgentDefaults;
using lapis::desktop::Entry;
using lapis::desktop::Workspace;
using lapis::desktop::WorkspaceControl;
using lapis::desktop::WorkspaceMode;
using lapis::desktop::WorkspaceOptions;
using lapis::desktop::tests::closedFully;
using lapis::desktop::tests::require;
using lapis::desktop::tests::waitFor;
using lapis::desktop::tests::writeExecutable;

// A private folder with a short path, as sockets need one.
struct Folder {
    explicit Folder(const char* what) : area(QStringLiteral("/tmp/lapis-entry-XXXXXX")) {
        require(area.isValid(), what);
    }
    // A closed agent's session service writes once more into the folder as it
    // goes, which can defeat the removal: it is tried again until it holds.
    ~Folder() {
        for (int attempt = 0; attempt < 50 && QFileInfo::exists(area.path()); ++attempt) {
            area.remove();
            if (QFileInfo::exists(area.path()))
                QThread::msleep(100);
        }
    }
    Folder(const Folder&) = delete;
    Folder& operator=(const Folder&) = delete;
    QTemporaryDir area;
    [[nodiscard]] QDir root() const { return QDir(QFileInfo(area.path()).canonicalFilePath()); }
    [[nodiscard]] QString made(const QDir& base, const QString& name) const {
        const auto folder = base.filePath(name);
        require(QDir().mkpath(folder), "make a folder");
        return folder;
    }
};

// What lapis prints while a case reads its command line.
QStringList* printed = nullptr;
void keep(QtMsgType type, const QMessageLogContext&, const QString& message) {
    if (printed != nullptr && type != QtDebugMsg)
        printed->append(message);
}

// The desktop's parser on `words`, which begin with the program's name.
struct CommandLine {
    explicit CommandLine(const QStringList& words) : typed(words) {
        parser.setOptionsAfterPositionalArgumentsMode(
            QCommandLineParser::ParseAsPositionalArguments);
        lapis::desktop::add_options(parser);
        require(parser.parse(words), "the command line parses");
    }
    QCommandLineParser parser;
    QStringList typed;
};

struct Read {
    bool plain{};
    QString directory;
    std::optional<int> exit;
};

Read read(const QStringList& words) {
    CommandLine line(words);
    Entry entry;
    Read result;
    result.exit = lapis::desktop::read_entry(line.parser, line.typed, entry);
    result.plain = entry.plain;
    result.directory = entry.directory;
    return result;
}

QStringList programWords(const QStringList& words) {
    CommandLine line(words);
    return lapis::desktop::launch_words(line.parser, line.typed);
}

// A word before `--` is the folder to open (for `.`, the terminal's own
// folder); with none the launch is plain, and with an agent mode or a
// qualification the word is a program's first, as it always was.
void theFolderIsReadFromTheCommandLine() {
    Folder fixture("command line folder");
    const auto root = fixture.root();
    const auto project = fixture.made(root, QStringLiteral("project"));
    QFile file(root.filePath(QStringLiteral("a-file")));
    require(file.open(QIODevice::WriteOnly), "write what is not a folder");
    file.close();
    const QDir here(QDir::current());
    require(QDir::setCurrent(project), "enter the project folder");
    const auto leave =
        qScopeGuard([&] { static_cast<void>(QDir::setCurrent(here.absolutePath())); });
    QStringList messages;
    printed = &messages;
    const auto unprint = qScopeGuard([] { printed = nullptr; });
    const auto before = qInstallMessageHandler(keep);
    const auto restore = qScopeGuard([&] { qInstallMessageHandler(before); });

    auto launch = read({"lapis"});
    require(launch.plain && launch.directory.isEmpty() && !launch.exit,
            "lapis alone is a plain launch");
    launch = read({"lapis", "."});
    require(launch.plain && launch.directory == project && !launch.exit,
            "lapis . opens the terminal's folder");
    launch = read({"lapis", ".."});
    require(launch.plain && launch.directory == root.absolutePath() && !launch.exit,
            "a relative folder is resolved from the terminal's own");
    launch = read({"lapis", "--compact", "."});
    require(launch.plain && launch.directory == project && !launch.exit,
            "a window option goes with the folder");
    launch = read({"lapis", "nope"});
    require(launch.exit == 2 &&
                messages.constLast().contains(QStringLiteral("nope is not a folder")),
            "a folder that is not one ends the launch with its reason");
    launch = read({"lapis", "a-file"});
    require(launch.exit == 2 && messages.constLast().contains(QStringLiteral("is not a folder")),
            "a file is not a folder to open");
    launch = read({"lapis", "one", "two"});
    require(launch.exit == 2 && messages.constLast().contains(QStringLiteral(
                                    "lapis opens one folder, its options before it: not one two")),
            "one folder, not two, and the options before it");
    launch = read({"lapis", ".", "--compact"});
    require(launch.exit == 2 &&
                messages.constLast().contains(QStringLiteral("its options before it")),
            "what follows a folder is a word on this command line, so the options go first");
    launch = read({"lapis", "--serve", "."});
    require(!launch.plain && launch.exit == 2 &&
                messages.constLast().contains(QStringLiteral("not with --serve")),
            "a folder is not named to a launch without a window");
    launch = read({"lapis", "--serve"});
    require(!launch.plain && !launch.exit, "a launch without a window goes on as before");
    launch = read({"lapis", "--registry", "/elsewhere/workspace.json", "."});
    require(launch.exit == 2 &&
                messages.constLast().contains(QStringLiteral("not with --registry")),
            "a registry is named to a launch without a window, not with a folder");
    launch = read({"lapis", "--registry", "/elsewhere/workspace.json"});
    require(launch.plain && !launch.exit, "without a folder it goes on as before");

    require(programWords({"lapis", "--codex", "--", "codex", "--resume"}) ==
                QStringList({QStringLiteral("codex"), QStringLiteral("--resume")}),
            "an agent mode's words are a program's");
    require(programWords({"lapis", "--codex", "codex"}) == QStringList({QStringLiteral("codex")}),
            "before -- too");
    require(programWords({"lapis", "--development-shell", "--", "zsh"}) ==
                QStringList({QStringLiteral("zsh")}),
            "and a qualification's");
    require(programWords({"lapis", "--", "codex"}) == QStringList({QStringLiteral("codex")}),
            "a program without a mode is left to the launch checks, which refuse it");
    require(programWords({"lapis", "--codex", "--", ".", "--resume"}).size() == 2,
            "with an agent mode a folder's name is the program's");
    launch = read({"lapis", "--codex", "--", "codex"});
    require(!launch.plain, "an explicit agent is not a plain launch");
    launch = read({"lapis", ".", "--", "codex"});
    require(!launch.plain && !launch.exit,
            "a folder with a program is neither, and not refused here");
}

// With no lapis holding the workspace, the one typed opens the window itself.
void nothingRunningLeavesTheLaunchToThisLapis() {
    Folder fixture("an empty workspace");
    const auto root = fixture.root();
    WorkspaceOptions options;
    options.storagePath = root.filePath(QStringLiteral("workspace.json"));
    Entry entry;
    entry.plain = true;
    entry.directory = fixture.made(root, QStringLiteral("project"));
    require(!lapis::desktop::hand_to_owner(options, entry).has_value(),
            "nothing holds the workspace: this lapis opens the window");
}

// A stand-in for a lapis that holds the workspace's socket without answering:
// on a thread of its own, because the lapis asking waits without an event
// loop, and so with none of its own. It takes each connection as it comes and
// ends it at once, or holds it and never answers.
class SocketHolder {
  public:
    enum class Manner : std::uint8_t { ends, silent };

    SocketHolder(const QString& path, Manner manner) {
        thread_ = std::thread([path, manner, this] {
            QLocalServer server;
            QList<QLocalSocket*> held;
            const auto release = qScopeGuard([&] { qDeleteAll(held); });
            listening_.store(server.listen(path));
            ready_.release();
            while (!stop_.load(std::memory_order_acquire)) {
                if (!server.waitForNewConnection(50))
                    continue;
                while (auto* socket = server.nextPendingConnection()) {
                    if (manner == Manner::silent)
                        held.append(socket);
                    else
                        delete socket; // A local socket is aborted as it dies.
                }
            }
        });
        ready_.acquire();
        require(listening_.load(), "the stand-in's socket");
    }
    ~SocketHolder() {
        stop_.store(true, std::memory_order_release);
        if (thread_.joinable())
            thread_.join();
    }
    SocketHolder(const SocketHolder&) = delete;
    SocketHolder& operator=(const SocketHolder&) = delete;

  private:
    QSemaphore ready_{};
    std::atomic<bool> listening_{};
    std::atomic<bool> stop_{};
    std::thread thread_;
};

// A socket held by something that ends the connection without an answer is no
// owner: this lapis opens the window. One held by something that stays
// connected and silent is alive, so a second window must not be opened over
// the workspace it holds: this lapis ends, saying so.
void aSocketThatDoesNotAnswerIsNotARefusal() {
    Folder fixture("a socket without a window");
    const auto root = fixture.root();
    WorkspaceOptions options;
    options.storagePath = root.filePath(QStringLiteral("workspace.json"));
    Entry entry;
    entry.plain = true;
    entry.directory = fixture.made(root, QStringLiteral("project"));
    const auto control = WorkspaceControl::path(options.storagePath);
    {
        const SocketHolder ending(control, SocketHolder::Manner::ends);
        require(
            !lapis::desktop::hand_to_owner(options, entry).has_value(),
            "a connection ended without an answer is not a refusal: this lapis opens the window");
    }
    QStringList messages;
    printed = &messages;
    const auto unprint = qScopeGuard([] { printed = nullptr; });
    const auto before = qInstallMessageHandler(keep);
    const auto restore = qScopeGuard([&] { qInstallMessageHandler(before); });
    const SocketHolder silent(control, SocketHolder::Manner::silent);
    const auto answer = lapis::desktop::hand_to_owner(options, entry, 700);
    require(answer == 1 && messages.constLast().contains(QStringLiteral("has not answered in 1 s")),
            "still connected and silent is alive: this lapis ends without opening another window");
}

// Stand-in CLIs first on PATH: an agent's real run stays up, while the update
// and status lapis asks of a CLI end at once. No stand-in outlives a minute.
QByteArray installStandIns(const QDir& root) {
    require(root.mkpath(QStringLiteral("bin")), "the stand-ins' folder");
    for (const auto* name : {"claude", "kimi"})
        writeExecutable(root.filePath(QStringLiteral("bin/") + QLatin1String(name)),
                        "#!/bin/sh\ncase \"$1\" in update|--version) exit 0;; esac\n"
                        "echo \"ready in $(pwd)\"\nexec sleep 60\n");
    const auto path = qgetenv("PATH");
    qputenv("PATH", QFile::encodeName(root.filePath(QStringLiteral("bin"))) + ':' + path);
    return path;
}

// A request to the process that owns the workspace, answered while this
// thread's event loop runs.
QJsonObject askWorkspace(const QString& registry, const QJsonObject& request) {
    QLocalSocket socket;
    socket.connectToServer(WorkspaceControl::path(registry));
    require(waitFor([&socket] { return socket.state() == QLocalSocket::ConnectedState; }, 3000),
            "the workspace takes requests");
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    QByteArray answer;
    require(waitFor(
                [&] {
                    answer += socket.readAll();
                    return answer.contains('\n');
                },
                5000),
            "the workspace answers");
    return QJsonDocument::fromJson(answer.trimmed()).object();
}

QJsonObject openRequest(const QString& folder) {
    return {{QStringLiteral("version"), 1},
            {QStringLiteral("request"), QStringLiteral("open")},
            {QStringLiteral("directory"), folder}};
}

QString canonical(const QString& folder) { return QFileInfo(folder).canonicalFilePath(); }

// Over the window's own socket: the agent already open in the folder is shown,
// or one starts there with the CLI the config names for new agents, else the
// first the picker offers that is installed. The window is asked to come
// forward each time, and a request naming no folder is refused.
void theWindowOpensTheFolderItIsAskedFor() {
    Folder fixture("the window's workspace");
    const auto root = fixture.root();
    const auto path = installStandIns(root);
    const auto restore_path = qScopeGuard([&] { qputenv("PATH", path); });
    const auto project = fixture.made(root, QStringLiteral("project"));
    const auto other = fixture.made(root, QStringLiteral("other"));
    const auto third = fixture.made(root, QStringLiteral("third"));
    WorkspaceOptions options;
    options.storagePath = root.filePath(QStringLiteral("workspace.json"));
    Workspace workspace(WorkspaceMode::live, options);
    require(workspace.workspaceError().isEmpty(), "the workspace opens");
    // An agent closes at once only once it is attached, and the session
    // service outlives a window that ends first: each is waited for.
    const auto attached = [&workspace] {
        const auto agents = workspace.agents(); // one list: its two ends belong together
        return std::all_of(agents.cbegin(), agents.cend(), [](const QVariant& value) {
            const auto* item = value.value<Agent*>();
            return item != nullptr && item->inputReady();
        });
    };
    const auto cleanup = qScopeGuard([&] {
        waitFor([&] { return attached(); }, 15000);
        for (const auto& value : workspace.agents())
            if (auto* item = value.value<Agent*>())
                static_cast<void>(workspace.closeAgent(item->agentId()));
        waitFor([&] { return closedFully(workspace); }, 15000);
    });
    WorkspaceControl control(workspace, false);
    int shown = 0;
    QObject::connect(&control, &WorkspaceControl::showRequested, &workspace, [&shown] { ++shown; });
    const auto ask = [&options](const QString& folder) {
        return askWorkspace(options.storagePath, openRequest(folder));
    };
    const auto id_of = [&workspace] {
        const auto* agent = workspace.focusedAgent();
        return agent == nullptr ? QString() : agent->agentId();
    };

    // The config names a CLI that is installed.
    AgentDefaults defaults;
    defaults.harness = QStringLiteral("kimi");
    workspace.setAgentDefaults(defaults);
    const auto first = ask(project).value(QStringLiteral("id")).toString();
    const auto* agent = workspace.agent(first);
    require(!first.isEmpty() && agent != nullptr && agent->harnessId() == QStringLiteral("kimi"),
            "the window starts an agent in the folder with the configured CLI");
    require(workspace.agentFolder(first) == canonical(project) && id_of() == first,
            "it works in that folder and is shown");
    require(waitFor([&] { return shown == 1; }, 1000), "the window is asked to come forward");
    // Asked again: the same agent, shown; none started.
    require(ask(project).value(QStringLiteral("id")).toString() == first &&
                workspace.agents().size() == 1 && id_of() == first && shown == 2,
            "the agent already open in the folder is shown again");
    // By a link to the folder: the same agent.
    require(QFile::link(project, root.filePath(QStringLiteral("link"))), "link to the folder");
    require(ask(root.filePath(QStringLiteral("link"))).value(QStringLiteral("id")).toString() ==
                    first &&
                workspace.agents().size() == 1 && id_of() == first && shown == 3,
            "a folder through a link is that folder");
    // Another folder: a second agent, shown.
    const auto second = ask(other).value(QStringLiteral("id")).toString();
    require(!second.isEmpty() && second != first &&
                workspace.agentFolder(second) == canonical(other) && id_of() == second &&
                shown == 4,
            "another folder gets its own agent, shown");
    // The window alone.
    const auto alone = ask(QString());
    require(alone.value(QStringLiteral("ok")).toBool() &&
                alone.value(QStringLiteral("id")).toString().isEmpty() &&
                workspace.agents().size() == 2 && id_of() == second && shown == 5,
            "lapis alone asks for the window and changes nothing else");
    // The config names a CLI lapis does not offer: the first offered that is
    // installed starts the agent.
    defaults.harness = QStringLiteral("a-cli-lapis-does-not-know");
    workspace.setAgentDefaults(defaults);
    const auto last = ask(third).value(QStringLiteral("id")).toString();
    agent = workspace.agent(last);
    require(agent != nullptr && agent->harnessId() == QStringLiteral("claude") &&
                workspace.agentFolder(last) == canonical(third) && workspace.agents().size() == 3 &&
                id_of() == last && shown == 6,
            "the first CLI the picker offers that is installed starts it, shown");
    // What names no folder is refused, with its reason; nothing starts.
    const auto missing =
        askWorkspace(options.storagePath, {{QStringLiteral("version"), 1},
                                           {QStringLiteral("request"), QStringLiteral("open")}});
    require(!missing.value(QStringLiteral("ok")).toBool() &&
                missing.value(QStringLiteral("error")).toString() ==
                    QStringLiteral("Missing directory"),
            "a request without a folder field is refused");
    const auto nowhere = ask(root.filePath(QStringLiteral("nope")));
    require(!nowhere.value(QStringLiteral("ok")).toBool() &&
                nowhere.value(QStringLiteral("error"))
                    .toString()
                    .contains(QStringLiteral("is not a folder")) &&
                workspace.agents().size() == 3 && shown == 6,
            "a folder that is not one is refused, and the window is not asked for");
}

// The windowless host has no window to show. It says so, and the lapis that
// asked opens a window of its own and takes the workspace over.
void theWindowlessHostSaysItHasNoWindow() {
    Folder fixture("the host's workspace");
    const auto root = fixture.root();
    const auto path = installStandIns(root);
    const auto restore_path = qScopeGuard([&] { qputenv("PATH", path); });
    WorkspaceOptions options;
    options.storagePath = root.filePath(QStringLiteral("workspace.json"));
    options.headless = true;
    Workspace workspace(WorkspaceMode::live, options);
    require(workspace.workspaceError().isEmpty(), "the workspace opens");
    WorkspaceControl host(workspace, true);
    int shown = 0;
    QObject::connect(&host, &WorkspaceControl::showRequested, &workspace, [&shown] { ++shown; });
    const auto answer = askWorkspace(options.storagePath,
                                     openRequest(fixture.made(root, QStringLiteral("project"))));
    require(!answer.value(QStringLiteral("ok")).toBool() &&
                answer.value(QStringLiteral("host")).toBool() &&
                !answer.value(QStringLiteral("error")).toString().isEmpty() && shown == 0 &&
                workspace.agents().isEmpty(),
            "the host refuses, says it is a host, and starts nothing");
}

// Whether a lapis takes requests on `control` now.
bool accepts(const QString& control) {
    QLocalSocket probe;
    probe.connectToServer(control);
    return probe.waitForConnected(500);
}

// Until a lapis takes requests on `control`. The fixture asks its condition
// once more when it turns true, and under a sanitizer a second probe straight
// after the first was refused while that lapis was still opening: the first
// success is kept and not asked for again.
bool untilAccepting(const QString& control) {
    bool accepted = false;
    return waitFor(
        [&control, &accepted] {
            if (!accepted)
                accepted = accepts(control);
            return accepted;
        },
        30000);
}

struct Recorded {
    QString id;
    QString directory;
    QString harness;
    bool operator==(const Recorded&) const = default;
};

// What the registry holds: its agents, and the agents being closed.
std::pair<std::vector<Recorded>, int> recorded(const QString& registry) {
    QFile file(registry);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto root = QJsonDocument::fromJson(file.readAll()).object();
    std::vector<Recorded> agents;
    for (const auto& value : root.value(QStringLiteral("agents")).toArray()) {
        const auto agent = value.toObject();
        agents.push_back({agent.value(QStringLiteral("id")).toString(),
                          agent.value(QStringLiteral("directory")).toString(),
                          agent.value(QStringLiteral("harness")).toString()});
    }
    return {agents, root.value(QStringLiteral("closing")).toArray().size()};
}

// A real desktop binary, started as this case starts each: with the window's
// environment, in `folder` when one is named, its output kept with its errors.
void startDesktop(QProcess& process, const QProcessEnvironment& environment, const QString& folder,
                  const QStringList& words) {
    process.setProcessEnvironment(environment);
    process.setProcessChannelMode(QProcess::MergedChannels);
    if (!folder.isEmpty())
        process.setWorkingDirectory(folder);
    process.start(QStringLiteral(LAPIS_DESKTOP_PATH), words);
}

// A lapis typed in a terminal ends by itself: its exit code and its words.
std::pair<int, QByteArray> typedDesktop(const QProcessEnvironment& environment,
                                        const QString& folder, const QStringList& words) {
    QProcess process;
    startDesktop(process, environment, folder, words);
    const bool ended = process.waitForFinished(60000);
    return {ended ? process.exitCode() : -1, process.readAll()};
}

// The agents close as the phone closes them, and are gone from the registry.
// An agent is refused until its session is attached, so each is asked again
// until the window takes it, and not once more after that: waitFor asks its
// condition once more when it turns true.
void closeAgents(const QString& registry) {
    for (const auto& agent : recorded(registry).first) {
        QJsonObject answer;
        bool closed = false;
        waitFor(
            [&] {
                if (!closed) {
                    answer = askWorkspace(
                        registry, {{QStringLiteral("version"), 1},
                                   {QStringLiteral("request"), QStringLiteral("closeAgent")},
                                   {QStringLiteral("id"), agent.id}});
                    closed = answer.value(QStringLiteral("ok")).toBool();
                }
                return closed;
            },
            30000);
        if (!closed)
            throw std::runtime_error(
                "close the stand-in agents: " +
                QJsonDocument(answer).toJson(QJsonDocument::Compact).toStdString());
    }
    require(
        waitFor([&] { return recorded(registry) == std::pair(std::vector<Recorded>{}, 0); }, 30000),
        "every agent has closed");
}

// Two real desktop binaries, offscreen: the first holds the workspace as the
// windowless host, then as a window. Each `lapis` typed in a folder hands it to
// the one running and exits; the window starts the agent there, or shows the
// one already open. A folder that cannot be opened ends the typed lapis itself.
void aSecondLapisHandsItsFolderToTheOneRunning() {
    Folder fixture("two binaries' workspace");
    const auto root = fixture.root();
    const auto path = installStandIns(root);
    const auto restore_path = qScopeGuard([&] { qputenv("PATH", path); });
    const auto home = fixture.made(root, QStringLiteral("home"));
    const auto registry = home + QStringLiteral("/runtime/workspace.json");
    const auto control = WorkspaceControl::path(registry);
    const auto project = fixture.made(root, QStringLiteral("project"));
    const auto other = fixture.made(root, QStringLiteral("other"));
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert(QStringLiteral("LAPIS_HOME"), home);
    environment.insert(QStringLiteral("QT_QPA_PLATFORM"), QStringLiteral("offscreen"));
    environment.insert(QStringLiteral("QT_QUICK_BACKEND"), QStringLiteral("software"));
    const auto start = [&](QProcess& process, const QString& folder, const QStringList& words) {
        startDesktop(process, environment, folder, words);
    };
    const auto typed = [&](const QString& folder, const QStringList& words) {
        return typedDesktop(environment, folder, words);
    };
    // `--no-harness-updates`: no CLI's update runs first, so an agent starts at once.
    const QStringList dot{QStringLiteral("--no-harness-updates"), QStringLiteral(".")};

    // Only the windowless host runs. It has no window, so the lapis typed in
    // the folder opens one and takes the workspace over.
    QProcess host;
    start(host, QString(), {QStringLiteral("--serve")});
    const auto end_host = qScopeGuard([&] {
        if (host.state() != QProcess::NotRunning) {
            host.kill();
            host.waitForFinished(5000);
        }
    });
    require(untilAccepting(control), "the host serves the workspace");
    QProcess window;
    start(window, project, dot);
    // A failed requirement says what became of the window and what it printed.
    const auto check = [&](bool holds, const char* what) {
        if (holds)
            return;
        window.waitForFinished(2000);
        throw std::runtime_error(std::string(what) + " [window state " +
                                 std::to_string(static_cast<int>(window.state())) + ", exit " +
                                 std::to_string(window.exitCode()) + "]\n" +
                                 window.readAll().toStdString());
    };
    // What the window prints, read as it goes: the offscreen platform notes
    // each request to raise the window.
    QByteArray window_output;
    const auto raises = [&window, &window_output] {
        window_output += window.readAll();
        return window_output.count("does not support raise()");
    };
    const auto end_window = qScopeGuard([&] {
        if (window.state() != QProcess::NotRunning) {
            window.terminate();
            if (!window.waitForFinished(5000)) {
                window.kill();
                window.waitForFinished(5000);
            }
        }
    });
    check(host.waitForFinished(60000) && host.exitCode() == 0 &&
              host.readAll().contains("handed the workspace to a window"),
          "the host hands the workspace to the window that was asked for");
    // The window's process is marked started by an event of its own, which can
    // wait behind the host's exit under a sanitizer: the wait pumps for it.
    check(untilAccepting(control) &&
              waitFor([&] { return window.state() == QProcess::Running; }, 10000),
          "a window now holds the workspace");
    // The window opens the folder it was asked for as it opens.
    check(waitFor([&] { return recorded(registry).first.size() == 1; }, 30000),
          "the window starts an agent in the folder");
    auto agents = recorded(registry).first;
    check(agents.front().directory == canonical(project) &&
              agents.front().harness == QStringLiteral("claude"),
          "with a stand-in CLI, in the folder the lapis was typed in");

    // Typed in that folder again: the agent already open is shown, and the
    // window is asked to come forward.
    // The window shows itself after it has answered, so its word is waited for.
    const auto asked = [&](int times) { return waitFor([&] { return raises() == times; }, 5000); };
    const auto again = typed(project, dot);
    check(again.first == 0, "the second lapis hands the folder over and exits 0");
    agents = recorded(registry).first;
    check(agents.size() == 1 && agents.front().directory == canonical(project),
          "the agent already open in the folder is shown: no second one starts");
    check(asked(1), "the window is asked to come forward");
    // Another folder: its own agent.
    const auto elsewhere = typed(other, dot);
    agents = recorded(registry).first;
    check(elsewhere.first == 0 && agents.size() == 2 && agents.back().directory == canonical(other),
          "a lapis typed in another folder starts the agent there, and exits 0");
    check(asked(2), "the window is asked to come forward for it");
    // Alone: the window comes forward, and nothing else changes.
    const auto alone = typed(root.absolutePath(), {});
    agents = recorded(registry).first;
    check(alone.first == 0 && agents.size() == 2,
          "lapis alone hands the window request over, exits 0, and changes nothing else");
    check(asked(3), "the window is asked to come forward");
    // What cannot be opened ends the typed lapis, with its reason, before
    // anything runs; so does a folder named to a launch without a window.
    const auto missing = typed(root.absolutePath(), {QStringLiteral("nope")});
    const auto serving = typed(project, {QStringLiteral("--serve"), QStringLiteral(".")});
    agents = recorded(registry).first;
    check(missing.first == 2 && missing.second.contains("nope is not a folder") &&
              serving.first == 2 && serving.second.contains("not with --serve") &&
              agents.size() == 2 && raises() == 3 && window.state() == QProcess::Running,
          "a folder that is not one, or a launch without a window, is refused where it was typed");

    // The agents close as the phone closes them, before the window goes.
    closeAgents(registry);
}

void run(const std::pair<const char*, void (*)()>& test) {
    test.second();
    std::cout << "ok " << test.first << '\n';
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("lapis"));
    const std::pair<const char*, void (*)()> cases[] = {
        {"command line", theFolderIsReadFromTheCommandLine},
        {"nothing running", nothingRunningLeavesTheLaunchToThisLapis},
        {"a socket that does not answer", aSocketThatDoesNotAnswerIsNotARefusal},
        {"the window", theWindowOpensTheFolderItIsAskedFor},
        {"the host", theWindowlessHostSaysItHasNoWindow},
        {"two binaries", aSecondLapisHandsItsFolderToTheOneRunning},
    };
    try {
        for (const auto& test : cases)
            run(test);
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
    return 0;
}
