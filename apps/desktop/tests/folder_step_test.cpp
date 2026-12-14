// The new-agent form's folder step in the real window: typing searches the
// folders below the roots with the ones agents work in first, Return starts
// the agent in the highlighted folder, and Tab completes it into the field.
// A live workspace, so an agent really starts: a lapis Shell, the login shell.
#include "app_window.hpp"
#include "folder_search.hpp"
#include "terminal_surface.hpp"
#include "workspace.hpp"
#include "workspace_test_support.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QLocalSocket>
#include <QMap>
#include <QProcess>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QVariantList>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string_view>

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

bool until(const std::function<bool()>& ready, int milliseconds = 15000) {
    QElapsedTimer clock;
    clock.start();
    while (!ready() && clock.elapsed() < milliseconds)
        pump(5);
    return ready();
}

QQuickItem* requiredVisual(QQuickWindow& window, const QString& name) {
    const std::function<QQuickItem*(QQuickItem*)> find = [&](QQuickItem* item) -> QQuickItem* {
        if (item->objectName() == name)
            return item;
        for (auto* child : item->childItems())
            if (auto* found = find(child))
                return found;
        return nullptr;
    };
    auto* found = find(window.contentItem());
    require(found != nullptr, "a control of the new-agent form is missing");
    return found;
}

// `open`: wait for the popup to settle either way.
void waitPopup(QObject& dialog, bool open) {
    const auto* property = open ? "opened" : "visible";
    until([&] { return dialog.property(property).toBool() == open; }, 5000);
    require(dialog.property(property).toBool() == open, "the new-agent form did not settle");
    pump(40);
}

void sendKey(QQuickWindow& window, int key) {
    QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier);
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &press);
    QCoreApplication::sendEvent(&window, &release);
    pump(40);
}

// The paths of the form's folder rows.
QStringList rowPaths(QQuickWindow& window) {
    QStringList paths;
    const auto rows =
        requiredVisual(window, QStringLiteral("folderResults"))->property("model").toList();
    for (const auto& row : rows)
        paths.append(row.toMap().value(QStringLiteral("path")).toString());
    return paths;
}

// What the folder rows show, the first row first.
QStringList rowLabels(QQuickWindow& window) {
    QMap<int, QString> labels;
    const auto content = requiredVisual(window, QStringLiteral("folderResults"))
                             ->property("contentItem")
                             .value<QQuickItem*>();
    require(content != nullptr, "the folder rows' list has a content item");
    for (auto* row : content->childItems())
        if (row->property("text").isValid())
            labels.insert(row->property("index").toInt(), row->property("text").toString());
    return labels.values();
}

// The forms' second step for the Shell, with the field holding `text`.
void reachTheFolderStep(QQuickWindow& window, QObject& dialog, const QString& text) {
    require(QMetaObject::invokeMethod(&window, "openNewAgentDialog"), "the form opens");
    waitPopup(dialog, true);
    int shell = -1;
    const auto harnesses = dialog.property("harnesses").toList();
    for (int index = 0; index < harnesses.size(); ++index)
        if (harnesses.at(index).toMap().value(QStringLiteral("id")).toString() ==
            QStringLiteral("shell"))
            shell = index;
    require(shell >= 0, "the Shell is offered");
    require(QMetaObject::invokeMethod(&dialog, "chooseHarness", Q_ARG(QVariant, QVariant(shell))),
            "the Shell is chosen");
    pump(60);
    require(dialog.property("phase").toInt() == 1, "the folder step");
    auto* field = requiredVisual(window, QStringLiteral("agentDirectoryField"));
    require(field->setProperty("text", text), "the field holds the text");
}

// A Shell starts in the folder Return is pressed on; Tab only completes.
void returnStartsTheAgentInTheHighlightedFolder() {
    using lapis::desktop::Agent;
    QTemporaryDir directory(QStringLiteral("/tmp/lpstep-XXXXXX"));
    require(directory.isValid(), "the folder step's temporary folder");
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    // The Shell's startup reads this home, so the person's own files are not.
    const auto home = root.filePath(QStringLiteral("home"));
    const auto work = home + QStringLiteral("/work");
    const auto notes = work + QStringLiteral("/b/lapis-notes");
    const auto target = work + QStringLiteral("/a/lapis-search-target");
    require(root.mkpath(notes) && root.mkpath(target) && root.mkpath(work + QStringLiteral("/c")),
            "the folders of the tree");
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
    // Session services outlive the window by design, so the test ends the one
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
    const auto stopServices = qScopeGuard([&] {
        if (!servicesListening())
            return;
        // Only this fixture's directory names these processes.
        qWarning() << "folder-step: stopping session services left in" << root.path();
        QProcess::execute(QStringLiteral("/usr/bin/pkill"),
                          {QStringLiteral("-f"), root.path() + QLatin1Char('/')});
        static_cast<void>(waitFor([&] { return !servicesListening(); }, 5000));
    });
    FolderLibrary library(home);
    // Work was done in the notes folder, so it comes first.
    QHash<QString, double> heat{{notes, 5.0}};
    library.setHeat([&heat] { return heat; });
    library.setRoots({QStringLiteral("~")});
    library.refresh();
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
                                   .folders = &library});
        require(view.load(), "the production QML loads");
        auto* window = view.window();
        require(window != nullptr, "the window exists");
        window->resize(1280, 900);
        window->show();
        pump(60);
        auto* dialog = window->findChild<QObject*>(QStringLiteral("agentDialog"));
        require(dialog != nullptr, "the new-agent form exists");
        require(until([&] { return library.ready() && !library.walking(); }),
                "the roots are walked");

        // The field names the work folder and a word: no child of it has the
        // word, two folders below do, the one with work in it first.
        reachTheFolderStep(*window, *dialog, work + QStringLiteral("/lapis"));
        require(until([&] { return rowPaths(*window).size() == 2; }), "two search results");
        require(rowPaths(*window) == QStringList{notes, target}, "the warm folder first");
        require(until([&] { return rowLabels(*window).size() == 2; }) &&
                    rowLabels(*window) ==
                        QStringList{folder_label(notes, home), folder_label(target, home)},
                "a row shows its label, which ends in one slash");
        auto* field = requiredVisual(*window, QStringLiteral("agentDirectoryField"));
        sendKey(*window, Qt::Key_Down);
        sendKey(*window, Qt::Key_Return);
        waitPopup(*dialog, false);
        require(until([&] { return workspace.agents().size() == 1; }, 10000), "an agent starts");
        const auto started = workspace.agents().constFirst().value<Agent*>();
        require(started != nullptr && started->harnessId() == QStringLiteral("shell") &&
                    QDir(started->directory()).canonicalPath() == notes,
                "a Shell in the highlighted folder, not in what the field said");

        // Tab completes the highlighted folder into the field and stays.
        reachTheFolderStep(*window, *dialog, work + QStringLiteral("/lapis"));
        require(until([&] { return rowPaths(*window).size() == 2; }), "the same two results");
        sendKey(*window, Qt::Key_Down);
        sendKey(*window, Qt::Key_Down);
        sendKey(*window, Qt::Key_Tab);
        require(field->property("text").toString() == target + QLatin1Char('/') &&
                    dialog->property("visible").toBool() && field->hasActiveFocus(),
                "Tab completes the second folder into the field");
        require(until([&] { return rowPaths(*window).isEmpty(); }),
                "the completed folder has no children");
        require(QMetaObject::invokeMethod(dialog, "close"), "the form closes");
        waitPopup(*dialog, false);
        require(workspace.agents().size() == 1, "Tab started nothing");

        // Without a word, the field lists the children of its folder as
        // before, the one with work below it first.
        reachTheFolderStep(*window, *dialog, work + QLatin1Char('/'));
        require(until([&] {
                    return rowPaths(*window) == QStringList{work + QStringLiteral("/b"),
                                                            work + QStringLiteral("/a"),
                                                            work + QStringLiteral("/c")};
                }),
                "the children of the typed folder, the warm one first");
        require(until([&] { return rowLabels(*window).size() == 3; }) &&
                    rowLabels(*window) == QStringList{QStringLiteral("b/"), QStringLiteral("a/"),
                                                      QStringLiteral("c/")},
                "a child's row shows its name and one slash");
        require(QMetaObject::invokeMethod(dialog, "close"), "the form closes");
        waitPopup(*dialog, false);
        window->close();
        pump(60);
    }
    std::cout << "folder_step_test: search, Return and Tab in the real form\n";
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
            std::cerr << "Usage: lapis_folder_step_tests [--background]\n";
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
    QCoreApplication::setApplicationName(QStringLiteral("lapis-folder-step-tests"));
    QCoreApplication::setOrganizationName(QStringLiteral("lapis"));
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    qmlRegisterUncreatableType<lapis::desktop::Agent>("Lapis", 1, 0, "Agent", "Owned by workspace");
    qmlRegisterType<lapis::desktop::TerminalSurface>("Lapis", 1, 0, "TerminalSurface");
    const auto drain = qScopeGuard([] {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    });
    try {
        returnStartsTheAgentInTheHighlightedFolder();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "folder_step_test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
