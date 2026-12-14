// The keys that reached the Commands palette alone, now bound: what each
// shows in the palette, what a key does in the real window, and every agent
// listed there to go to by its name or folder. The production QML over a live
// workspace, so two Shells really start.
#include "app_window.hpp"
#include "config.hpp"
#include "folder_search.hpp"
#include "shortcut_registry.hpp"
#include "terminal_surface.hpp"
#include "workspace.hpp"
#include "workspace_test_support.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QLocalSocket>
#include <QProcess>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QVariantList>

#include <qpa/qwindowsysteminterface.h>

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace lapis::desktop;
using lapis::desktop::tests::closedFully;
using lapis::desktop::tests::require;
using lapis::desktop::tests::waitFor;

void pump(int milliseconds) {
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}

// A key as the platform plugin delivers it, synchronously: Qt's shortcut map
// first, then the key event. True when a shortcut of the window took it.
bool key(QQuickWindow& window, const QString& sequence, ulong& timestamp) {
    const auto combination = QKeySequence(sequence)[0];
    if (QWindowSystemInterface::handleShortcutEvent(&window, timestamp++, combination.key(),
                                                    combination.keyboardModifiers(), 0, 0, 0,
                                                    QString()))
        return true;
    QWindowSystemInterface::handleKeyEvent<QWindowSystemInterface::SynchronousDelivery>(
        &window, timestamp++, QEvent::KeyPress, combination.key(), combination.keyboardModifiers());
    return false;
}

QVariantMap entry(const QVariantList& entries, const QString& id) {
    for (const auto& value : entries)
        if (value.toMap().value(QStringLiteral("id")).toString() == id)
            return value.toMap();
    return {};
}

QVariantList paletteOf(QQuickWindow& window) {
    QVariant held;
    require(QMetaObject::invokeMethod(&window, "commandEntries", Q_RETURN_ARG(QVariant, held)),
            "read the Commands palette");
    return held.toList();
}

// Each command that the palette alone reached shows its key there, the
// registry's; every agent is listed to go to by its name, with its folder to
// find it by; the one on the stage is listed as already there; and another's
// entry goes to it.
void thePaletteShowsEachKey(QQuickWindow& window, const QVariantList& entries, Workspace& workspace,
                            const Agent& first, const Agent& second, const QString& first_folder) {
    const auto& registry = shortcut_registry();
    for (const auto* name : {"toggleVisual", "requests", "reloadTab", "reloadCategory",
                             "reloadWindow", "toggleAppearance", "openTools"}) {
        const auto action = std::find_if(registry.cbegin(), registry.cend(),
                                         [name](const ShortcutAction& candidate) {
                                             return candidate.action == QLatin1String(name);
                                         });
        require(action != registry.cend(), "the command is in the registry");
        QVariant text;
        require(QMetaObject::invokeMethod(&window, "sequenceText", Q_RETURN_ARG(QVariant, text),
                                          Q_ARG(QVariant, QVariant(action->sequences))),
                "the key as the window shows it");
        require(entry(entries, QString::fromLatin1(name)).value(QStringLiteral("shortcut")) ==
                        text &&
                    !text.toString().isEmpty(),
                "the palette shows the command's key");
    }
#ifdef Q_OS_MACOS
    require(entry(entries, QStringLiteral("toggleVisual"))
                    .value(QStringLiteral("shortcut"))
                    .toString() == QString::fromUtf8("⌘⇧V"),
            "Command-Shift-V is the thread or the terminal");
#endif
    const auto go = entry(entries, QStringLiteral("agent:") + first.agentId());
    require(go.value(QStringLiteral("label")).toString() == QStringLiteral("Go to one") &&
                go.value(QStringLiteral("keywords")).toString() == first_folder &&
                go.value(QStringLiteral("enabled")).toBool(),
            "the other agent is listed to go to");
    const auto shown = entry(entries, QStringLiteral("agent:") + second.agentId());
    require(!shown.value(QStringLiteral("enabled")).toBool() &&
                shown.value(QStringLiteral("reason")).toString() == QStringLiteral("Already shown"),
            "the agent on the stage is listed, as shown");
    require(QMetaObject::invokeMethod(
                &window, "runCommand",
                Q_ARG(QVariant, QVariant(QStringLiteral("agent:") + first.agentId()))),
            "the palette's entry runs");
    require(workspace.focusedAgent() != nullptr &&
                workspace.focusedAgent()->agentId() == first.agentId(),
            "it goes to that agent");
}

void theKeysAreBoundAndThePaletteListsEveryAgent() {
    QTemporaryDir directory(QStringLiteral("/tmp/lpkeys-XXXXXX"));
    require(directory.isValid(), "the key bindings' temporary folder");
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    // The Shells' startup reads this home, so the person's own files are not.
    const auto home = root.filePath(QStringLiteral("home"));
    require(QDir().mkpath(home), "the home folder");
    struct Saved {
        const char* name{};
        QByteArray value{};
        bool set{};
    };
    const auto keep = [](const char* name) {
        return Saved{name, qgetenv(name), qEnvironmentVariableIsSet(name)};
    };
    const auto saved = {keep("HOME"), keep("SHELL")};
    qputenv("HOME", QFile::encodeName(home));
    qputenv("SHELL", "/bin/bash");
    const auto restore = qScopeGuard([&] {
        for (const auto& variable : saved)
            if (variable.set)
                qputenv(variable.name, variable.value);
            else
                qunsetenv(variable.name);
    });
    const auto config_path = root.filePath(QStringLiteral("lapis.json"));
    QFile config_file(config_path);
    require(config_file.open(QIODevice::WriteOnly | QIODevice::Truncate), "write the config");
    config_file.write(R"({"version": 1})");
    config_file.close();
    Config config;
    config.setSourcePathForTesting(config_path);
    require(config.load(), "a config of this test's own loads");
    // Session services outlive the window by design, so the test ends the two
    // it started and waits for them to exit, on a failed requirement too.
    const auto servicesListening = [&root] {
        for (const auto& name : root.entryList({QStringLiteral("*.sock")}, QDir::System)) {
            QLocalSocket probe;
            probe.connectToServer(root.filePath(name));
            if (probe.waitForConnected(250))
                return true;
        }
        return false;
    };
    const auto stopServices = qScopeGuard([&] {
        if (!servicesListening())
            return;
        // Only this fixture's directory names these processes.
        qWarning() << "key_bindings: stopping session services left in" << root.path();
        QProcess::execute(QStringLiteral("/usr/bin/pkill"),
                          {QStringLiteral("-f"), root.path() + QLatin1Char('/')});
        static_cast<void>(waitFor([&] { return !servicesListening(); }, 5000));
    });
    FolderLibrary library(home);
    WorkspaceOptions options;
    options.storagePath = root.filePath(QStringLiteral("workspace.json"));
    options.restoreAgents = true;
    {
        Workspace workspace(WorkspaceMode::live, options);
        const auto closeOwned = qScopeGuard([&] {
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
        AppWindow view(workspace, {.source = QUrl::fromLocalFile(QStringLiteral(LAPIS_QML_SOURCE)),
                                   .compact = true,
                                   .screen = QString(),
                                   .config = &config,
                                   .folders = &library});
        require(view.load(), "the production QML loads");
        auto* window = view.window();
        require(window != nullptr, "the window exists");
        window->resize(1280, 900);
        window->show();
        pump(60);
        // Two Shells in two folders: the second is on the stage.
        const auto one = QDir(home).filePath(QStringLiteral("one"));
        const auto two = QDir(home).filePath(QStringLiteral("two"));
        require(QDir().mkpath(one) && QDir().mkpath(two), "two folders to work in");
        require(workspace.createAgent(one, QStringLiteral("one"), QStringLiteral("shell"), {}, {},
                                      {}, true) &&
                    workspace.createAgent(two, QStringLiteral("two"), QStringLiteral("shell"), {},
                                          {}, {}, true),
                "two Shells start");
        const auto agents = workspace.agents();
        require(agents.size() == 2, "the workspace holds both");
        const auto* first = agents.constFirst().value<Agent*>();
        const auto* second = agents.constLast().value<Agent*>();
        require(first != nullptr && second != nullptr && workspace.focusedAgent() != nullptr &&
                    workspace.focusedAgent()->agentId() == second->agentId(),
                "the second Shell is on the stage");

        thePaletteShowsEachKey(*window, paletteOf(*window), workspace, *first, *second, one);

        // The key itself, as the platform delivers it: the appearance switches,
        // and the key of a command that cannot run now opens nothing.
        const auto light = [window] {
            return window->property("visualSettings")
                .toMap()
                .value(QStringLiteral("light"))
                .toBool();
        };
        ulong timestamp = 1;
        const bool before = light();
#ifdef Q_OS_MACOS
        require(key(*window, QStringLiteral("Meta+Alt+D"), timestamp), "Command-Option-D is taken");
        pump(60);
        require(light() != before, "it switches between dark and light");
        require(key(*window, QStringLiteral("Meta+Shift+A"), timestamp),
                "Command-Shift-A is taken");
        require(key(*window, QStringLiteral("Meta+Alt+T"), timestamp), "Command-Option-T is taken");
        pump(60);
        require(window->property("interactionArmed").toBool(),
                "with no request to review and no tools pane here, those keys open no dialog");
#else
        static_cast<void>(before);
        static_cast<void>(timestamp);
#endif
        window->close();
        pump(60);
    }
    std::cout << "key_bindings_test: the keys are bound, and the palette lists every agent\n";
}
} // namespace

int main(int argc, char** argv) {
    // --background: offscreen with the software scene graph, so the test never
    // shows a window or takes focus on the machine someone is using.
    bool background = false;
    for (int index = 1; index < argc; ++index) {
        if (std::string_view(argv[index]) == "--background")
            background = true;
        else {
            std::cerr << "Usage: lapis_key_bindings_tests [--background]\n";
            return EXIT_FAILURE;
        }
    }
    if (background) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
        QQuickWindow::setSceneGraphBackend("software");
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    } else {
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
    }
    QCoreApplication::setAttribute(Qt::AA_MacDontSwapCtrlAndMeta);
    QGuiApplication application(argc, argv);
    application.setQuitOnLastWindowClosed(false);
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
    QCoreApplication::setApplicationName(QStringLiteral("lapis-key-bindings-tests"));
    QCoreApplication::setOrganizationName(QStringLiteral("lapis"));
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    qmlRegisterUncreatableType<lapis::desktop::Agent>("Lapis", 1, 0, "Agent", "Owned by workspace");
    qmlRegisterType<lapis::desktop::TerminalSurface>("Lapis", 1, 0, "TerminalSurface");
    const auto drain = qScopeGuard([] {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    });
    try {
        theKeysAreBoundAndThePaletteListsEveryAgent();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "key_bindings_test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
