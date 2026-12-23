// A lapis Shell through the real window, service and shell, in its own binary:
// the workspace suite's fixtures that start real agents are shared through
// workspace_test_support.hpp.
#include "workspace.hpp"
#include "workspace_test_support.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QProcess>
#include <QScopeGuard>
#include <QTemporaryDir>

#include <exception>
#include <iostream>

using namespace lapis::desktop;
using lapis::desktop::tests::closedFully;
using lapis::desktop::tests::require;
using lapis::desktop::tests::screenText;
using lapis::desktop::tests::waitFor;
using lapis::desktop::tests::writeExecutable;

namespace {
// A lapis Shell runs the installed CLI when its name is typed in it. The
// window's alias settings reach the agent's session service; the service's
// alias starts the CLI with lapis's words first (its notify program, the
// configured arguments, then the approval mode, and only when the command names
// none, then what was typed); the person's own notify program still runs; the
// agent's mark follows the CLI in front and returns when it exits; and a
// finished turn pings as a started Codex agent's. The real service, a real
// bash and a stand-in Codex.
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void localShellRunsTheAlias() {
    using lapis::desktop::Agent;
    QTemporaryDir directory(QStringLiteral("/tmp/lapis-local-shell-XXXXXX"));
    require(directory.isValid(), "local Shell directory");
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    require(root.mkpath(QStringLiteral("bin")) && root.mkpath(QStringLiteral("project")),
            "fixture folders");
    const auto path = qgetenv("PATH");
    // The Shell's startup reads this home, so the person's own files are not.
    const auto home = root.filePath(QStringLiteral("home"));
    const auto codex_home = root.filePath(QStringLiteral("codex-home"));
    const auto thread = QStringLiteral("019a0000-0000-7000-8000-00000000aba5e");
    const auto starts = root.filePath(QStringLiteral("codex-starts"));
    const auto profile_marker = root.filePath(QStringLiteral("profile-notify-ran"));
    require(root.mkpath(home) && root.mkpath(codex_home), "a home for the Shell and one for Codex");
    writeExecutable(root.filePath(QStringLiteral("bin/profile-notify")),
                    "#!/bin/sh\nprintf '%s' \"$1\" > '" + QFile::encodeName(profile_marker) +
                        "'\n");
    QFile profile_config(root.filePath(QStringLiteral("codex-home/work.config.toml")));
    require(profile_config.open(QIODevice::WriteOnly), "write the selected Codex profile");
    profile_config.write("notify = [\"" +
                         QFile::encodeName(root.filePath(QStringLiteral("bin/profile-notify"))) +
                         "\"]\n");
    profile_config.close();
    // lapis's settings come first, the notify program among them. Codex runs
    // it with the event as the last argument after each finished turn, and
    // keeps the thread's rollout under CODEX_HOME.
    writeExecutable(root.filePath(QStringLiteral("bin/codex")), R"(#!/usr/bin/env python3
import json, os, subprocess, sys, time
args = sys.argv[1:]
with open(os.environ["LAPIS_TEST_STARTS"], "a") as starts:
    starts.write(json.dumps(args) + "\n")
own = [a for a in args if a.startswith("notify=")]
if not own:
    sys.exit(3)
notify = json.loads(own[0].split("=", 1)[1])
thread = os.environ["LAPIS_TEST_THREAD"]
day = os.path.join(os.environ["CODEX_HOME"], "sessions", "2026", "11", "09")
os.makedirs(day, exist_ok=True)
with open(os.path.join(day, f"rollout-2026-11-09T12-00-00-{thread}.jsonl"), "a") as rollout:
    meta = {"type": "session_meta", "payload": {"id": thread, "source": "cli"}}
    rollout.write(json.dumps(meta) + "\n")
print("codex ready", flush=True)
for n, line in enumerate(sys.stdin, 1):
    if line.strip() == "exit":
        sys.exit(0)
    for i in range(30):
        print(f"working {i}", flush=True)
        time.sleep(0.05)
    done = {"type": "agent-turn-complete", "thread-id": thread, "turn-id": f"t{n}",
            "input-messages": [line.strip()], "last-assistant-message": "private reply"}
    subprocess.run(notify + [json.dumps(done)], start_new_session=True)
    print(f"turn done {n}", flush=True)
)");
    struct Saved {
        const char* name{};
        QByteArray value{};
        bool set{};
    };
    const auto keep = [](const char* name) {
        return Saved{name, qgetenv(name), qEnvironmentVariableIsSet(name)};
    };
    const auto saved = {keep("HOME"), keep("SHELL"), keep("CODEX_HOME")};
    qputenv("HOME", QFile::encodeName(home));
    qputenv("SHELL", "/bin/bash");
    qputenv("CODEX_HOME", QFile::encodeName(codex_home));
    qputenv("LAPIS_TEST_STARTS", QFile::encodeName(starts));
    qputenv("LAPIS_TEST_THREAD", thread.toUtf8());
    qputenv("PATH", QFile::encodeName(root.filePath(QStringLiteral("bin"))) + ':' + path);
    const auto restore = qScopeGuard([&] {
        for (const auto& variable : saved)
            if (variable.set)
                qputenv(variable.name, variable.value);
            else
                qunsetenv(variable.name);
        qunsetenv("LAPIS_TEST_STARTS");
        qunsetenv("LAPIS_TEST_THREAD");
        qputenv("PATH", path);
    });
    const auto started = [&starts] {
        QStringList lines;
        QFile file(starts);
        if (file.open(QIODevice::ReadOnly))
            for (const auto& line : file.readAll().split('\n'))
                if (!line.isEmpty())
                    lines.append(QString::fromLocal8Bit(line));
        return lines;
    };
    // The words of the run recorded at `index`.
    const auto words = [&started](qsizetype index) {
        QStringList run;
        for (const auto& word : QJsonDocument::fromJson(started().value(index).toUtf8()).array())
            run << word.toString();
        return run;
    };
    // lapis's two Codex settings lead every run, its notify program second.
    const auto leads_with_lapis = [](const QStringList& run) {
        return run.size() >= 4 && run.at(0) == QStringLiteral("-c") &&
               run.at(1) == QStringLiteral("check_for_update_on_startup=false") &&
               run.at(2) == QStringLiteral("-c") && run.at(3).startsWith(QStringLiteral("notify="));
    };
    WorkspaceOptions options;
    options.storagePath = root.filePath(QStringLiteral("workspace.json"));
    options.restoreAgents = true;
    // Session services outlive the window by design, so the test ends each one
    // it started and waits for it to exit, on a failed requirement too.
    const auto servicesListening = [&root] {
        for (const auto& name : root.entryList({QStringLiteral("*.sock")}, QDir::System)) {
            QLocalSocket probe;
            probe.connectToServer(root.filePath(name));
            if (probe.waitForConnected(250))
                return true;
        }
        return false;
    };
    const auto stop_services = qScopeGuard([&] {
        if (!servicesListening())
            return;
        // Only this fixture's directory names these processes.
        qWarning() << "local-shell: stopping session services left in" << root.path();
        QProcess::execute(QStringLiteral("/usr/bin/pkill"),
                          {QStringLiteral("-f"), root.path() + QLatin1Char('/')});
        static_cast<void>(waitFor([&] { return !servicesListening(); }, 5000));
    });
    {
        QHash<QString, int> pings;
        Workspace workspace(WorkspaceMode::live, options);
        const auto close_owned = qScopeGuard([&] {
            for (const auto& value : workspace.agents())
                if (auto* item = value.value<Agent*>()) {
                    static_cast<void>(waitFor(
                        [item] {
                            return item->reachable() ||
                                   item->connectionState() == QStringLiteral("ended");
                        },
                        10000));
                    static_cast<void>(workspace.closeAgent(item->agentId()));
                }
            static_cast<void>(waitFor([&] { return closedFully(workspace); }, 10000));
            static_cast<void>(waitFor([&] { return !servicesListening(); }, 10000));
        });
        QObject::connect(&workspace, &Workspace::turnFinished,
                         [&pings](Agent* item) { ++pings[item->agentId()]; });
        workspace.setHarnessArguments(
            {{QStringLiteral("codex"), {QStringLiteral("-p"), QStringLiteral("work")}}});
        require(workspace.createAgent(root.filePath(QStringLiteral("project")),
                                      QStringLiteral("local shell"), QStringLiteral("shell")),
                "a lapis Shell");
        auto* shell = workspace.focusedAgent();
        require(shell != nullptr && shell->harnessId() == QStringLiteral("shell") &&
                    shell->markHarness() == QStringLiteral("shell") &&
                    shell->frontHarness().isEmpty(),
                "the Shell is an agent with the Shell's mark");
        const auto id = shell->agentId();
        shell->setOutputTimingForTesting({.settle_ms = 0, .burst_ms = 1500, .quiet_ms = 4000});
        const auto shows = [&shell](const QString& text) {
            return screenText(shell->snapshot()).contains(text);
        };
        require(waitFor([&] { return shell->inputReady(); }, 15000),
                "the Shell's service attaches");
        // The terminal echoes what is typed at once, so only the answer says
        // the shell is reading.
        require(shell->sendText("echo ready-$((6*7))\r"), "type in the Shell");
        require(waitFor([&] { return shows(QStringLiteral("ready-42")); }, 15000),
                "the Shell reads what is typed");

        require(shell->sendText("codex typed-word\r"), "type a CLI's name");
        require(waitFor(
                    [&] {
                        return shows(QStringLiteral("codex ready")) &&
                               shell->markHarness() == QStringLiteral("codex") &&
                               shell->frontHarness() == QStringLiteral("codex");
                    },
                    15000),
                "lapis's alias starts the CLI, and the mark follows it");
        require(shell->harnessId() == QStringLiteral("shell") && started().size() == 1,
                "the Shell is still the agent, and Codex started once");
        require(
            leads_with_lapis(words(0)) &&
                words(0).mid(4) ==
                    QStringList({QStringLiteral("-p"), QStringLiteral("work"),
                                 QStringLiteral("--dangerously-bypass-approvals-and-sandbox"),
                                 QStringLiteral("typed-word")}),
            "lapis's settings, the configured arguments, the approval mode, then what was typed");
        require(shell->sendText("next prompt\r"), "type a Codex prompt in the Shell");
        require(waitFor([&] { return pings.value(id) == 1; }, 15000) &&
                    shell->statusKind() == QStringLiteral("finished"),
                "the CLI's notify program finishes the turn, once");
        require(waitFor([&] { return QFileInfo::exists(profile_marker); }, 10000),
                "the selected profile's own notify program still runs");
        const auto screen = screenText(shell->snapshot());
        require(!screen.contains(QStringLiteral("7717")) &&
                    !screen.contains(QStringLiteral("lapis-")),
                "neither the notify nor the alias's sequences reach the screen");

        require(shell->sendText("exit\r"), "end the CLI");
        require(waitFor(
                    [&] {
                        return shell->frontHarness().isEmpty() &&
                               shell->markHarness() == QStringLiteral("shell");
                    },
                    15000),
                "the mark returns to the Shell's when the CLI exits");
        require(workspace.agent(id) == shell && shell->inputReady() &&
                    shell->connectionState() != QStringLiteral("ended"),
                "the Shell stays open");

        require(shell->sendText("codex --full-auto again\r"),
                "type the CLI's name with its own mode");
        require(waitFor([&] { return started().size() == 2; }, 15000) &&
                    waitFor([&] { return shell->markHarness() == QStringLiteral("codex"); }, 15000),
                "the CLI starts again");
        require(leads_with_lapis(words(1)) &&
                    words(1).mid(4) ==
                        QStringList({QStringLiteral("-p"), QStringLiteral("work"),
                                     QStringLiteral("--full-auto"), QStringLiteral("again")}),
                "a command that names its own mode adds none; the configured arguments stay");
        require(shell->sendText("exit\r") &&
                    waitFor([&] { return shell->markHarness() == QStringLiteral("shell"); }, 15000),
                "the mark returns again");
        require(workspace.closeAgent(id), "close the Shell");
        require(waitFor([&workspace] { return closedFully(workspace); }, 10000),
                "the Shell closes");
        require(waitFor([&] { return !servicesListening(); }, 10000), "its session service exits");
    }
}

// A local lapis Shell starts with the login and interactive flags first, as
// its words go to another machine: after the `--` of configured arguments
// they would be words for the shell to act on, not flags to start it with. A
// stand-in login shell says what it was asked with.
void aLocalShellTakesTheLoginFlagsFirst() {
    using lapis::desktop::Agent;
    QTemporaryDir directory(QStringLiteral("/tmp/lapis-shell-words-XXXXXX"));
    require(directory.isValid(), "local Shell words directory");
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    const auto home = root.filePath(QStringLiteral("home"));
    const auto project = root.filePath(QStringLiteral("project"));
    require(root.mkpath(home) && root.mkpath(project), "fixture folders");
    writeExecutable(root.filePath(QStringLiteral("shell")),
                    "#!/bin/sh\necho \"asked: $*\"\nwhile read -r line; do\n"
                    "    [ \"$line\" = exit ] && exit 0\ndone\n");
    struct Saved {
        const char* name{};
        QByteArray value{};
        bool set{};
    };
    const auto keep = [](const char* name) {
        return Saved{name, qgetenv(name), qEnvironmentVariableIsSet(name)};
    };
    const auto saved = {keep("HOME"), keep("SHELL")};
    // The Shell's startup reads this home, so the person's own files are not.
    qputenv("HOME", QFile::encodeName(home));
    qputenv("SHELL", QFile::encodeName(root.filePath(QStringLiteral("shell"))));
    const auto restore = qScopeGuard([&] {
        for (const auto& variable : saved)
            if (variable.set)
                qputenv(variable.name, variable.value);
            else
                qunsetenv(variable.name);
    });
    WorkspaceOptions options;
    options.storagePath = root.filePath(QStringLiteral("workspace.json"));
    options.restoreAgents = true;
    options.harnessArguments = {{QStringLiteral("shell"),
                                 {QStringLiteral("--rcfile"), QStringLiteral("/the/other.rc"),
                                  QStringLiteral("--"), QStringLiteral("kept word")}}};
    const auto listening = [&root] {
        for (const auto& name : root.entryList({QStringLiteral("*.sock")}, QDir::System)) {
            QLocalSocket probe;
            probe.connectToServer(root.filePath(name));
            if (probe.waitForConnected(250))
                return true;
        }
        return false;
    };
    {
        Workspace workspace(WorkspaceMode::live, options);
        // Session services outlive the window by design, so the test ends the
        // one it started and waits for it to exit, on a failed requirement too.
        const auto stop_services = qScopeGuard([&] {
            if (!listening())
                return;
            // Only this fixture's directory names these processes.
            qWarning() << "shell-words: stopping session services left in" << root.path();
            QProcess::execute(QStringLiteral("/usr/bin/pkill"),
                              {QStringLiteral("-f"), root.path() + QLatin1Char('/')});
            static_cast<void>(waitFor([&] { return !listening(); }, 5000));
        });
        require(workspace.createAgent(project, QStringLiteral("words"), QStringLiteral("shell")),
                "a lapis Shell with configured words");
        auto* shell = workspace.focusedAgent();
        require(shell != nullptr, "the Shell is the agent started");
        const auto id = shell->agentId();
        require(waitFor([shell] { return shell->inputReady(); }, 15000),
                "the Shell's service attaches");
        require(waitFor(
                    [shell] {
                        return screenText(shell->snapshot())
                            .contains(QStringLiteral("asked: -l -i --rcfile /the/other.rc -- kept "
                                                     "word"));
                    },
                    15000),
                "the login and interactive flags come first, before the configured words");
        require(shell->sendText("exit\n") &&
                    waitFor([shell] { return shell->connectionState() == QStringLiteral("ended"); },
                            15000),
                "the Shell ends by what was typed");
        require(workspace.closeAgent(id) &&
                    waitFor([&workspace] { return closedFully(workspace); }, 10000),
                "the Shell closes");
    }
}

} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("lapis"));
    try {
        localShellRunsTheAlias();
        aLocalShellTakesTheLoginFlagsFirst();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
    std::cout << "shell workspace test passed\n";
    return 0;
}
