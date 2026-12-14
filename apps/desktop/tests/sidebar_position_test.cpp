// The navigation at the top of the window: where lapis.json puts the sidebar
// ("sidebarPosition", "left" or "top") and what the window does with it. The
// config alone first, then the production QML over a workspace with the bar
// across the top (fixture agents, so nothing starts), then over a live one
// with two Shells.
#include "app_window.hpp"
#include "config.hpp"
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
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QMouseEvent>
#include <QProcess>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QVariantList>
#include <QWheelEvent>

#include <functional>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
using namespace lapis::desktop;
using lapis::desktop::tests::closedFully;
using lapis::desktop::tests::require;
using lapis::desktop::tests::waitFor;

// Where --capture saves the window, when it is asked to.
QString captures;
// Wide enough for the fixture's six sample agents and the test's own in the
// bar without scrolling.
constexpr int kWide = 1900;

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

QQuickItem* find(QQuickItem* root, const QString& name) {
    if (root->objectName() == name)
        return root;
    for (auto* child : root->childItems())
        if (auto* found = find(child, name))
            return found;
    return nullptr;
}

// The item named `name` in the window, or the test fails.
QQuickItem& item(QQuickWindow& window, const QString& name) {
    auto* found = find(window.contentItem(), name);
    require(found != nullptr, ("the window lacks " + name).toStdString().c_str());
    return *found;
}

QPointF centre(QQuickItem& target) {
    return target.mapToScene(QPointF(target.width() / 2, target.height() / 2));
}

// Qt reads a pointer's speed from the timestamps of its events, so every
// event this test sends carries its own.
quint64 stamp = 1'000'000;

void mouse(QQuickWindow& window, QEvent::Type type, const QPointF& at, Qt::MouseButtons buttons,
           Qt::MouseButton button) {
    QMouseEvent event(type, at, window.mapToGlobal(at), button, buttons, Qt::NoModifier);
    event.setTimestamp(stamp += 16);
    QCoreApplication::sendEvent(&window, &event);
}

// A click in the middle of `target`, as the window receives it.
void click(QQuickWindow& window, QQuickItem& target, Qt::MouseButton button = Qt::LeftButton) {
    const auto at = centre(target);
    require(at.x() >= 0 && at.x() <= window.width() && at.y() >= 0 && at.y() <= window.height(),
            "the click lands inside the window");
    mouse(window, QEvent::MouseButtonPress, at, button, button);
    pump(20);
    mouse(window, QEvent::MouseButtonRelease, at, Qt::NoButton, button);
    pump(80);
}

// Press on `item`, move to `to` in steps as a hand would, and release there.
void drag(QQuickWindow& window, QQuickItem& from, const QPointF& to) {
    const auto start = centre(from);
    // A move names no button, as the platform plugins send it.
    const auto send = [&](QEvent::Type type, QPointF at, Qt::MouseButtons buttons) {
        const auto button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
        QMouseEvent event(type, at, window.mapToGlobal(at), button, buttons, Qt::NoModifier);
        event.setTimestamp(stamp += 16);
        QCoreApplication::sendEvent(&window, &event);
        pump(8);
    };
    send(QEvent::MouseButtonPress, start, Qt::LeftButton);
    constexpr int kSteps = 12;
    for (int step = 1; step <= kSteps; ++step)
        send(QEvent::MouseMove, start + (to - start) * step / kSteps, Qt::LeftButton);
    send(QEvent::MouseButtonRelease, to, Qt::NoButton);
    pump(150);
}

// A wheel notch at `at`; `degrees` is negative for a wheel turned down.
void wheel(QQuickWindow& window, const QPointF& at, int degrees) {
    QWheelEvent event(at, window.mapToGlobal(at), QPoint(), QPoint(0, degrees), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(&window, &event);
    pump(80);
}

void capture(QQuickWindow& window, const QString& name) {
    if (captures.isEmpty())
        return;
    pump(250);
    const auto path = QDir(captures).filePath(name);
    const auto saved = "save " + path.toStdString();
    require(window.grabWindow().save(path), saved.c_str());
    std::cout << "sidebar_position_test: saved " << name.toStdString() << '\n';
}

[[nodiscard]] QString write_config(const QDir& directory, const QByteArray& contents) {
    const QString path = directory.filePath(QStringLiteral("lapis.json"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw std::runtime_error("could not create the test config");
    file.write(contents);
    file.close();
    return path;
}

[[nodiscard]] QJsonObject read_config(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error("could not read the test config");
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll());
    if (!document.isObject())
        throw std::runtime_error("test config is not a JSON object");
    return document.object();
}

QVariantList paletteOf(QQuickWindow& window) {
    QVariant held;
    require(QMetaObject::invokeMethod(&window, "commandEntries", Q_RETURN_ARG(QVariant, held)),
            "read the Commands palette");
    return held.toList();
}

QVariantMap entry(const QVariantList& entries, const QString& id) {
    for (const auto& value : entries)
        if (value.toMap().value(QStringLiteral("id")).toString() == id)
            return value.toMap();
    return {};
}

// The category `agent_id` is in, by id.
QString categoryOf(const Workspace& workspace, const QString& agent_id) {
    for (const auto& value : workspace.categories()) {
        const auto category = value.toMap();
        for (const auto& agent : category.value(QStringLiteral("agents")).toList())
            if (auto* held = agent.value<Agent*>(); held && held->agentId() == agent_id)
                return category.value(QStringLiteral("id")).toString();
    }
    return {};
}

// ----------------------------------------------------------------- the config

void thePositionIsReadSavedAndRefused() {
    QTemporaryDir directory;
    require(directory.isValid(), "the position's temporary folder");
    const QDir root(directory.path());
    const auto path = write_config(root, R"({"retained":true})");
    Config config;
    config.setSourcePathForTesting(path);
    require(config.load() && config.sidebarPosition() == QLatin1String("left"),
            "the sidebar starts on the left");
    require(config.defaults().value(QStringLiteral("sidebarPosition")).toString() ==
                QLatin1String("left"),
            "its built-in value is listed, for Reset");
    int changes = 0;
    QObject::connect(&config, &Config::changed, &config, [&] { ++changes; });
    require(!config.setSidebarPosition(QStringLiteral("right")) &&
                config.sidebarPosition() == QLatin1String("left") && changes == 0,
            "another name is refused without touching state");
    require(config.setSidebarPosition(QStringLiteral("top")) && changes == 1, "the top is chosen");
    require(config.setSidebarPosition(QStringLiteral("top")) && changes == 1,
            "the same position again changes nothing");
    const auto saved = read_config(path);
    require(saved.value(QStringLiteral("sidebarPosition")) == QLatin1String("top") &&
                saved.value(QStringLiteral("retained")).toBool(),
            "written to the file, with the rest as it was");
    Config restored;
    restored.setSourcePathForTesting(path);
    require(restored.load() && restored.sidebarPosition() == QLatin1String("top"),
            "the top survives a restart");
    static_cast<void>(write_config(root, "{broken"));
    require(!restored.setSidebarPosition(QStringLiteral("left")) &&
                restored.sidebarPosition() == QLatin1String("top"),
            "a save that fails rolls back");
    // A file that says anything else, or nothing, reads as the left.
    for (const char* contents :
         {R"({"sidebarPosition":"right"})", R"({"sidebarPosition":5})", "{}"}) {
        Config kept;
        kept.setSourcePathForTesting(write_config(root, contents));
        require(kept.load() && kept.sidebarPosition() == QLatin1String("left"),
                "another value reads as the left");
    }
    std::cout << "sidebar_position_test: the position is read, saved and refused as it should be\n";
}

// ------------------------------------------------------------------ the window

// A window over `workspace` whose lapis.json, in `root`, is `json`: shown
// offscreen, and closed when `body` returns.
template <typename Body>
void withWindow(Workspace& workspace, const QDir& root, const char* json, int width, Body body) {
    Config config;
    config.setSourcePathForTesting(write_config(root, json));
    require(config.load(), "a config of this test's own loads");
    FolderLibrary library(root.filePath(QStringLiteral("home")));
    AppWindow view(workspace, {.source = QUrl::fromLocalFile(QStringLiteral(LAPIS_QML_SOURCE)),
                               .compact = true,
                               .screen = QString(),
                               .config = &config,
                               .folders = &library});
    require(view.load(), "the production QML loads");
    auto* window = view.window();
    require(window != nullptr, "the window exists");
    window->resize(width, 900);
    window->show();
    pump(100);
    body(*window, config);
    window->close();
    pump(60);
}

// The bar across the top of the window, the sidebar gone, and the stage a
// gap under it with the window's whole width.
void theBarSitsOverTheStage(QQuickWindow& window) {
    const auto& bar = item(window, QStringLiteral("topBar"));
    require(bar.isVisible() && bar.x() == 8 && bar.y() == 8 && bar.width() == window.width() - 16 &&
                bar.height() == window.property("topBarHeight").toInt(),
            "the bar spans the top of the window");
    require(!find(window.contentItem(), QStringLiteral("topBarRow"))->property("contentX").toInt(),
            "the row starts at its beginning");
    require(!item(window, QStringLiteral("categoryRail")).isVisible() &&
                item(window, QStringLiteral("sidebarSlot")).width() == 0 &&
                !item(window, QStringLiteral("stageTitle")).isVisible(),
            "the sidebar, its slot and the title line give way to it");
    const auto& stage = item(window, QStringLiteral("focusedPane"));
    const auto gap = stage.mapToScene(QPointF()).y() - (bar.y() + bar.height());
    require(gap >= 4 && gap <= 8, "the stage starts one gap under the bar");
    require(stage.mapToScene(QPointF()).x() == 8 && stage.width() == window.width() - 16,
            "the stage has the window's whole width");
}

// Each category's name, then its agents, left to right in the sidebar's
// order; the agent on the stage and its category are the lit ones.
void theBarListsEveryGroupInOrder(QQuickWindow& window, const QString& side) {
    const auto at = [&](const QString& name) {
        return item(window, name).mapToScene(QPointF()).x();
    };
    const auto general = QStringLiteral("topCategory_general");
    const auto side_name = QStringLiteral("topCategory_") + side;
    require(at(general) < at(QStringLiteral("topAgent_one")) &&
                at(QStringLiteral("topAgent_one")) < at(QStringLiteral("topAgent_two")) &&
                at(QStringLiteral("topAgent_two")) < at(side_name) &&
                at(side_name) < at(QStringLiteral("topAgent_three")) &&
                at(QStringLiteral("topAgent_three")) <
                    at(QStringLiteral("topBarNewCategoryButton")),
            "each category's name, then its agents, in the sidebar's order");
    const auto top = item(window, QStringLiteral("topBarRow")).mapToScene(QPointF()).y();
    for (const auto* name : {"topCategory_general", "topAgent_one", "topAgent_three",
                             "topBarNewAgentButton", "topBarCommandsButton", "topBarNeedsYou"}) {
        const auto& found = item(window, QString::fromLatin1(name));
        require(found.mapToScene(QPointF()).y() == top &&
                    found.height() == window.property("tabHeight").toInt(),
                "every control sits on the row, as tall as the sidebar's buttons");
    }
    require(item(window, QStringLiteral("topAgentTitle_one")).property("text").toString() ==
                QLatin1String("one"),
            "a chip is titled as its sidebar row is");
    require(item(window, QStringLiteral("topAgent_two")).property("marked").toBool() &&
                !item(window, QStringLiteral("topAgent_one")).property("marked").toBool(),
            "the agent on the stage is the lit chip");
    require(item(window, general).property("marked").toBool() &&
                !item(window, side_name).property("marked").toBool(),
            "its category is the shown group");
    require(item(window, QStringLiteral("topAgentStatus_three")).property("shape").toString() ==
                QLatin1String("diamond"),
            "the agent waiting on you carries the request diamond");
}

// A click shows an agent or a category; the buttons open what the sidebar's do;
// a right click opens the agent's menu.
void theBarIsClicked(QQuickWindow& window, Workspace& workspace, const QString& side) {
    click(window, item(window, QStringLiteral("topAgent_three")));
    require(workspace.focusedAgent() != nullptr &&
                workspace.focusedAgent()->agentId() == QLatin1String("three") &&
                workspace.activeCategoryId() == side,
            "a click shows the agent, in its category");
    click(window, item(window, QStringLiteral("topCategory_general")));
    require(workspace.activeCategoryId() == QLatin1String("general") &&
                workspace.focusedAgent() != nullptr &&
                workspace.focusedAgent()->agentId() == QLatin1String("two"),
            "a click on a name shows that category");
    click(window, item(window, QStringLiteral("topAgent_two")), Qt::RightButton);
    auto* menu = window.findChild<QObject*>(QStringLiteral("agentMenu"));
    require(menu != nullptr && until([&] { return menu->property("visible").toBool(); }, 3000),
            "a right click opens the agent's menu");
    require(QMetaObject::invokeMethod(menu, "close"), "the menu closes");
    click(window, item(window, QStringLiteral("topBarNewAgentButton")));
    auto* form = window.findChild<QObject*>(QStringLiteral("agentDialog"));
    require(form != nullptr && until([&] { return form->property("opened").toBool(); }, 3000),
            "New agent opens the form");
    require(QMetaObject::invokeMethod(form, "close"), "the form closes");
    until([&] { return !form->property("visible").toBool(); }, 3000);
    click(window, item(window, QStringLiteral("topBarCommandsButton")));
    auto* commands = window.findChild<QObject*>(QStringLiteral("commandsDialog"));
    require(commands != nullptr &&
                until([&] { return commands->property("visible").toBool(); }, 3000),
            "Commands opens the palette");
    require(QMetaObject::invokeMethod(commands, "close"), "the palette closes");
    until([&] { return !commands->property("visible").toBool(); }, 3000);
}

// Commands and Settings each move the navigation to the other side, and
// Command-B hides it there as it does beside the stage.
void commandsAndSettingsMoveIt(QQuickWindow& window, Config& config) {
    const auto& bar = item(window, QStringLiteral("topBar"));
    const auto& rail = item(window, QStringLiteral("categoryRail"));
    const auto shown = entry(paletteOf(window), QStringLiteral("sidebarPosition"));
    require(shown.value(QStringLiteral("label")).toString() ==
                    QLatin1String("Sidebar on the left") &&
                shown.value(QStringLiteral("enabled")).toBool(),
            "Commands offers the other side");
    require(QMetaObject::invokeMethod(&window, "runCommand",
                                      Q_ARG(QVariant, QVariant(QStringLiteral("sidebarPosition")))),
            "the entry runs");
    const auto beside = [&] {
        const auto& slot = item(window, QStringLiteral("sidebarSlot"));
        const auto& stage = item(window, QStringLiteral("focusedPane"));
        return slot.width() == window.property("railWidth").toInt() + 8 &&
               stage.mapToScene(QPointF()).x() == slot.width() + 8 &&
               stage.mapToScene(QPointF()).y() == 8;
    };
    require(config.sidebarPosition() == QLatin1String("left") && !bar.isVisible() &&
                rail.isVisible() && until(beside),
            "the sidebar is back beside the stage");
    require(entry(paletteOf(window), QStringLiteral("sidebarPosition"))
                    .value(QStringLiteral("label"))
                    .toString() == QLatin1String("Sidebar at the top"),
            "and Commands offers the top");
    capture(window, QStringLiteral("sidebar-left.png"));

    require(QMetaObject::invokeMethod(&window, "openSettingsDialog"), "Settings opens");
    auto* dialog = window.findChild<QObject*>(QStringLiteral("settingsDialog"));
    require(dialog != nullptr && until([&] { return dialog->property("opened").toBool(); }, 3000),
            "Settings is open");
    pump(100);
    // A popup's items hang from the window's content, not from its object tree.
    auto* top = find(window.contentItem(), QStringLiteral("sidebarPosition-top"));
    auto* left = find(window.contentItem(), QStringLiteral("sidebarPosition-left"));
    require(top != nullptr && left != nullptr && top->isVisible() && left->isVisible(),
            "Settings has the choice");
    require(!top->property("marked").toBool() && left->property("marked").toBool(),
            "Settings shows the sidebar on the left");
    capture(window, QStringLiteral("sidebar-settings.png"));
    click(window, *top);
    require(config.sidebarPosition() == QLatin1String("top") && bar.isVisible() &&
                !rail.isVisible(),
            "Settings puts it at the top");
    require(QMetaObject::invokeMethod(dialog, "close"), "Settings closes");
    until([&] { return !dialog->property("visible").toBool(); }, 3000);
    pump(80);

    require(QMetaObject::invokeMethod(&window, "toggleSidebar"), "Command-B's command runs");
    require(until([&] { return !bar.isVisible(); }), "the bar hides");
    require(item(window, QStringLiteral("stageTitle")).isVisible() &&
                item(window, QStringLiteral("focusedPane")).mapToScene(QPointF()).y() ==
                    window.property("stageTitleHeight").toInt(),
            "and the title line and the stage take its room");
    require(QMetaObject::invokeMethod(&window, "toggleSidebar"), "Command-B's command runs again");
    require(until([&] { return bar.isVisible() && bar.y() == 8; }), "the bar comes back");
    require(!item(window, QStringLiteral("stageTitle")).isVisible(), "and the title line goes");
}

// The needs-you filter narrows the bar to the agents waiting on you.
void theFilterNarrowsTheBar(QQuickWindow& window) {
    click(window, item(window, QStringLiteral("topBarNeedsYou")));
    require(window.property("waitingOnly").toBool() &&
                find(window.contentItem(), QStringLiteral("topAgent_one")) == nullptr &&
                find(window.contentItem(), QStringLiteral("topAgent_two")) == nullptr &&
                find(window.contentItem(), QStringLiteral("topAgent_three")) != nullptr,
            "only the agent waiting on you is left");
    capture(window, QStringLiteral("sidebar-top-needs-you.png"));
    click(window, item(window, QStringLiteral("topBarNeedsYou")));
    require(!window.property("waitingOnly").toBool() &&
                find(window.contentItem(), QStringLiteral("topAgent_one")) != nullptr,
            "and every agent is back");
}

// An agent drags onto another category's name; a category drags before
// another one.
void agentsAndCategoriesDrag(QQuickWindow& window, Workspace& workspace, const QString& side) {
    auto& name = item(window, QStringLiteral("topCategory_") + side);
    auto& chip = item(window, QStringLiteral("topAgent_one"));
    drag(window, chip, centre(name));
    require(categoryOf(workspace, QLatin1String("one")) == side,
            "the agent moved to that category");
    auto& general = item(window, QStringLiteral("topCategory_general"));
    const auto before = general.mapToScene(QPointF(general.width() / 4, general.height() / 2));
    drag(window, name, before);
    // The groups keep their places; what each one shows changes.
    const auto order = workspace.categories();
    require(order.size() == 2 &&
                order.constFirst().toMap().value(QStringLiteral("id")).toString() == side,
            "the category moved before the other one");
    require(item(window, QStringLiteral("topCategoryName_") + side).property("text").toString() ==
                    QLatin1String("Side") &&
                item(window, QStringLiteral("topCategory_") + side).mapToScene(QPointF()).x() <
                    item(window, QStringLiteral("topCategory_general")).mapToScene(QPointF()).x(),
            "and its name is first in the bar");
}

// A window too narrow for the sidebar hides the bar too, as it hides the sidebar.
void aNarrowWindowHidesTheBar(QQuickWindow& window) {
    const auto& bar = item(window, QStringLiteral("topBar"));
    window.resize(700, 900);
    require(until([&] { return !bar.isVisible(); }), "the bar hides in a narrow window");
    require(item(window, QStringLiteral("stageTitle")).isVisible(), "the title line shows instead");
    window.resize(kWide, 900);
    require(until([&] { return bar.isVisible() && bar.y() == 8; }), "and it is back in a wide one");
}

// A row longer than the window scrolls with the wheel, and the agent on the
// stage is scrolled into view.
void aLongRowScrolls(QQuickWindow& window, Workspace& workspace, const QString& side) {
    for (int index = 0; index < 24; ++index)
        require(workspace.addFixtureAgent(
                    QStringLiteral("extra%1").arg(index),
                    QStringLiteral("agent-%1-with-a-long-name").arg(index, 2, 10, QChar('0')), side,
                    QStringLiteral("claude"), ""),
                "an agent with a long name");
    auto& row = item(window, QStringLiteral("topBarRow"));
    require(until([&] { return row.property("contentWidth").toInt() > row.width(); }),
            "the row is longer than the window");
    const auto over = row.mapToScene(QPointF(row.width() / 2, row.height() / 2));
    wheel(window, over, -120);
    const auto scrolled = row.property("contentX").toReal();
    require(scrolled > 0, "a wheel turned down scrolls the row along");
    capture(window, QStringLiteral("sidebar-top-long-row.png"));
    require(workspace.selectAgent(QStringLiteral("extra23")), "the last agent goes on the stage");
    const auto shown = [&] {
        if (find(window.contentItem(), QStringLiteral("topAgent_extra23")) == nullptr)
            return false;
        const auto& chip = item(window, QStringLiteral("topAgent_extra23"));
        const auto left = chip.mapToScene(QPointF()).x();
        const auto edge = row.mapToScene(QPointF()).x() + row.width();
        return left >= row.mapToScene(QPointF()).x() && left + chip.width() <= edge;
    };
    require(until(shown), "the agent on the stage is scrolled into view");
    require(row.property("contentX").toReal() > scrolled, "the row moved on to show it");
    capture(window, QStringLiteral("sidebar-top-scrolled.png"));
}

// The production QML over a workspace with the bar across the top.
void theNavigationSitsAtTheTop() {
    QTemporaryDir directory;
    require(directory.isValid(), "the bar's temporary folder");
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    Workspace workspace(WorkspaceMode::fixture);
    require(workspace.addCategory(QStringLiteral("Side")), "a second category");
    QString side;
    for (const auto& value : workspace.categories())
        if (value.toMap().value(QStringLiteral("name")).toString() == QLatin1String("Side"))
            side = value.toMap().value(QStringLiteral("id")).toString();
    require(!side.isEmpty(), "the second category's id");
    require(workspace.addFixtureAgent(QStringLiteral("one"), QStringLiteral("one"),
                                      QStringLiteral("general"), QStringLiteral("shell"), "") &&
                workspace.addFixtureAgent(QStringLiteral("two"), QStringLiteral("two"),
                                          QStringLiteral("general"), QStringLiteral("claude"),
                                          "") &&
                workspace.addFixtureAgent(QStringLiteral("three"), QStringLiteral("three"), side,
                                          QStringLiteral("claude"), ""),
            "three fixture agents in two categories");
    require(workspace.selectAgent(QStringLiteral("two")), "the second agent is on the stage");
    require(workspace.requestAttention({QStringLiteral("three"), QStringLiteral("gate-1"),
                                        QStringLiteral("Approve: run migrate")}),
            "the third agent waits on you");
    withWindow(workspace, root, R"({"version":1,"sidebarPosition":"top"})", kWide,
               [&](QQuickWindow& window, Config& config) {
                   theBarSitsOverTheStage(window);
                   theBarListsEveryGroupInOrder(window, side);
                   capture(window, QStringLiteral("sidebar-top.png"));
                   theBarIsClicked(window, workspace, side);
                   theFilterNarrowsTheBar(window);
                   commandsAndSettingsMoveIt(window, config);
                   agentsAndCategoriesDrag(window, workspace, side);
                   aNarrowWindowHidesTheBar(window);
                   aLongRowScrolls(window, workspace, side);
               });
    std::cout << "sidebar_position_test: the navigation sits at the top of the window\n";
}

// --------------------------------------------------------------------- live

// Whether a session service still listens in `root`.
bool servicesListening(const QDir& root) {
    for (const auto& name : root.entryList({QStringLiteral("*.sock")}, QDir::System)) {
        QLocalSocket probe;
        probe.connectToServer(root.filePath(name));
        if (probe.waitForConnected(250))
            return true;
    }
    return false;
}

// Ends the session services a fixture of this test left in `root` (only its
// directory names those processes) and waits for them to exit.
void stopServicesIn(const QDir& root) {
    if (!servicesListening(root))
        return;
    qWarning() << "sidebar_position: stopping session services left in" << root.path();
    QProcess::execute(QStringLiteral("/usr/bin/pkill"),
                      {QStringLiteral("-f"), root.path() + QLatin1Char('/')});
    static_cast<void>(waitFor([&] { return !servicesListening(root); }, 5000));
}

// Ends every live agent the fixture started and waits for its service to
// exit. Session services outlive the window by design, so a failed
// requirement must not leave them behind.
void closeAgents(Workspace& workspace, const QDir& root) {
    for (const auto& value : workspace.agents())
        if (auto* agent = value.value<Agent*>()) {
            const auto settled = [agent] {
                return agent->reachable() || agent->connectionState() == QStringLiteral("ended");
            };
            static_cast<void>(waitFor(settled, 10000));
            static_cast<void>(workspace.closeAgent(agent->agentId()));
        }
    static_cast<void>(waitFor([&] { return closedFully(workspace); }, 10000));
    static_cast<void>(waitFor([&] { return !servicesListening(root); }, 10000));
}

// Points HOME at a folder of the test's own while it lives: the Shells'
// startup reads it, so the person's own files are not read.
class PrivateHome {
  public:
    explicit PrivateHome(const QString& home) {
        values_[0] = qgetenv("HOME");
        values_[1] = qgetenv("SHELL");
        set_[0] = qEnvironmentVariableIsSet("HOME");
        set_[1] = qEnvironmentVariableIsSet("SHELL");
        qputenv("HOME", QFile::encodeName(home));
        qputenv("SHELL", "/bin/bash");
    }
    ~PrivateHome() {
        static constexpr const char* names[2] = {"HOME", "SHELL"};
        for (int index = 0; index < 2; ++index) {
            if (set_[index])
                qputenv(names[index], values_[index]);
            else
                qunsetenv(names[index]);
        }
    }
    PrivateHome(const PrivateHome&) = delete;
    PrivateHome& operator=(const PrivateHome&) = delete;

  private:
    QByteArray values_[2]{};
    bool set_[2]{};
};

// Two real Shells in a live workspace with the bar across the top: both are
// in the bar, in the workspace's order, and a click shows the other one.
void twoShellsSitInTheBar() {
    QTemporaryDir directory(QStringLiteral("/tmp/lpbar-XXXXXX"));
    require(directory.isValid(), "the live bar's temporary folder");
    const QDir root(QFileInfo(directory.path()).canonicalFilePath());
    const QDir home(root.filePath(QStringLiteral("home")));
    require(QDir().mkpath(home.path()), "the home folder");
    const PrivateHome private_home(home.path());
    const auto stopServices = qScopeGuard([&] { stopServicesIn(root); });
    WorkspaceOptions options;
    options.storagePath = root.filePath(QStringLiteral("workspace.json"));
    options.restoreAgents = true;
    Workspace workspace(WorkspaceMode::live, options);
    const auto closeOwned = qScopeGuard([&] { closeAgents(workspace, root); });
    const auto one = home.filePath(QStringLiteral("one"));
    const auto two = home.filePath(QStringLiteral("two"));
    require(QDir().mkpath(one) && QDir().mkpath(two), "two folders to work in");
    withWindow(workspace, root, R"({"version":1,"sidebarPosition":"top"})", 1280,
               [&](QQuickWindow& window, Config&) {
                   require(workspace.createAgent(one, QStringLiteral("one"),
                                                 QStringLiteral("shell"), {}, {}, {}, true) &&
                               workspace.createAgent(two, QStringLiteral("two"),
                                                     QStringLiteral("shell"), {}, {}, {}, true),
                           "two Shells start");
                   const auto agents = workspace.agents();
                   require(agents.size() == 2, "the workspace holds both");
                   auto* first = agents.constFirst().value<Agent*>();
                   auto* second = agents.constLast().value<Agent*>();
                   require(first != nullptr && second != nullptr, "both are agents");
                   const auto first_chip = QStringLiteral("topAgent_") + first->agentId();
                   const auto second_chip = QStringLiteral("topAgent_") + second->agentId();
                   require(until([&] {
                               return find(window.contentItem(), first_chip) != nullptr &&
                                      find(window.contentItem(), second_chip) != nullptr;
                           }),
                           "both Shells are in the bar");
                   auto& first_item = item(window, first_chip);
                   auto& second_item = item(window, second_chip);
                   const auto ordered = [&] {
                       return first_item.mapToScene(QPointF()).x() <
                              second_item.mapToScene(QPointF()).x();
                   };
                   require(until(ordered) && second_item.property("marked").toBool() &&
                               !first_item.property("marked").toBool(),
                           "in the workspace's order, the second on the stage");
                   QVariant row_title;
                   require(QMetaObject::invokeMethod(&window, "agentTabTitle",
                                                     Q_RETURN_ARG(QVariant, row_title),
                                                     Q_ARG(QVariant, QVariant::fromValue(first)),
                                                     Q_ARG(QVariant, QVariant())) &&
                               item(window, QStringLiteral("topAgentTitle_") + first->agentId())
                                       .property("text") == row_title &&
                               !row_title.toString().isEmpty(),
                           "titled as its sidebar row is");
                   click(window, first_item);
                   require(workspace.focusedAgent() != nullptr &&
                               workspace.focusedAgent()->agentId() == first->agentId() &&
                               first_item.property("marked").toBool(),
                           "a click shows the first");
               });
    std::cout << "sidebar_position_test: two live Shells sit in the bar\n";
}
} // namespace

int main(int argc, char** argv) {
    // --background: offscreen with the software scene graph, so the test never
    // shows a window or takes focus on the machine someone is using.
    bool background = false;
    QString view;
    for (int index = 1; index < argc; ++index) {
        const std::string_view word(argv[index]);
        if (word == "--background")
            background = true;
        else if (word == "--case" && index + 1 < argc)
            view = QString::fromLocal8Bit(argv[++index]);
        else if (word == "--capture" && index + 1 < argc)
            captures = QString::fromLocal8Bit(argv[++index]);
        else {
            std::cerr
                << "Usage: lapis_sidebar_position_tests [--background] [--case config|window|live]"
                   " [--capture DIR]\n";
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
    QCoreApplication::setApplicationName(QStringLiteral("lapis-sidebar-position-tests"));
    QCoreApplication::setOrganizationName(QStringLiteral("lapis"));
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    qmlRegisterUncreatableType<lapis::desktop::Agent>("Lapis", 1, 0, "Agent", "Owned by workspace");
    qmlRegisterType<lapis::desktop::TerminalSurface>("Lapis", 1, 0, "TerminalSurface");
    const auto drain = qScopeGuard([] {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    });
    try {
        if (view == QStringLiteral("config"))
            thePositionIsReadSavedAndRefused();
        else if (view == QStringLiteral("live"))
            twoShellsSitInTheBar();
        else
            theNavigationSitsAtTheTop();
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "sidebar_position_test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
