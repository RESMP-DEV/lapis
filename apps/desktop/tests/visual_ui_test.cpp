// The visual view in the production window, always offscreen with the
// software renderer: a sidebar with no bottom block, the sidebar's slide and
// agent links in a thread (run). It never shows a window, takes focus or
// touches the person's files.
//
//   lapis_visual_ui_tests --background [--new-session | --tab-flow | --view-knob]
//                         [--capture DIR]
//
// With --capture it saves sidebar_comfortable.png, sidebar_compact.png and
// sidebar_minimal.png (1200x800, dark) in DIR. --view-knob checks the
// per-agent Thread switch in the bar and over the terminal (run_view_knob),
// and saves view_knob_composer.png, view_knob_terminal.png (close-ups, 2x)
// and view_knob_terminal_window.png. --new-session checks a
// new session opening on its thread instead (run_new_session), and saves
// new_session_empty.png, new_session_first_send.png and
// new_session_trust_screen.png (1200x800). --tab-flow checks Tab, Tab, Tab
// in the thread's bar across agents (tab_flow::run_tab_flow), and saves
// tab_flow_offer.png and tab_flow_nothing_waiting.png (1200x800).
#include "app_window.hpp"
#include "config.hpp"
#include "tab_flow_guesses.hpp"
#include "terminal_surface.hpp"
#include "transcript.hpp"
#include "workspace.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHash>
#include <QImage>
#include <QInputMethodEvent>
#include <QJSEngine>
#include <QJSValue>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>

#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using namespace lapis::desktop;
namespace wire = lapis::session::wire;
using Activity = lapis::session::attention::Activity;

void require(bool condition, const std::string& message) {
    if (!condition)
        throw std::runtime_error(message);
}
void pump(int milliseconds) {
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}
void until(const std::function<bool()>& condition, const std::string& message,
           int milliseconds = 5000) {
    QElapsedTimer clock;
    clock.start();
    while (!condition() && clock.elapsed() < milliseconds)
        pump(10);
    require(condition(), message);
}
QQuickItem* find(QQuickItem* parent, const QString& name) {
    if (parent->objectName() == name)
        return parent;
    for (auto* child : parent->childItems())
        if (auto* found = find(child, name))
            return found;
    return nullptr;
}
QQuickItem* item(QQuickWindow& window, const QString& name) {
    auto* found = find(window.contentItem(), name);
    require(found != nullptr, "missing item " + name.toStdString());
    return found;
}
// Shown: visible all the way up and with a size.
bool shown(QQuickWindow& window, const QString& name) {
    auto* found = find(window.contentItem(), name);
    return found != nullptr && found->isVisible() && found->width() > 0 && found->height() > 0;
}
// The first text item under `root` whose text holds `needle`.
QQuickItem* text_with(QQuickItem* root, const QString& needle) {
    const auto text = root->property("text");
    if (text.isValid() && text.toString().contains(needle) &&
        root->metaObject()->indexOfSignal("linkActivated(QString)") >= 0)
        return root;
    for (auto* child : root->childItems())
        if (auto* found = text_with(child, needle))
            return found;
    return nullptr;
}
// The first item under `root` whose text is exactly `needle`.
QQuickItem* text_of_any(QQuickItem* root, const QString& needle) {
    if (root->property("text").toString() == needle)
        return root;
    for (auto* child : root->childItems())
        if (auto* found = text_of_any(child, needle))
            return found;
    return nullptr;
}
// A left click in the middle of `target`, as the window receives it.
void click(QQuickWindow& window, QQuickItem& target) {
    const auto position = target.mapToScene(QPointF(target.width() / 2, target.height() / 2));
    require(position.x() >= 0 && position.x() <= window.width() && position.y() >= 0 &&
                position.y() <= window.height(),
            "the click lands inside the window");
    const auto global = window.mapToGlobal(position);
    QMouseEvent press(QEvent::MouseButtonPress, position, global, Qt::LeftButton, Qt::LeftButton,
                      Qt::NoModifier);
    QMouseEvent release(QEvent::MouseButtonRelease, position, global, Qt::LeftButton, Qt::NoButton,
                        Qt::NoModifier);
    QCoreApplication::sendEvent(&window, &press);
    QCoreApplication::sendEvent(&window, &release);
}
// `target`'s rectangle in the window.
QRectF scene_box(QQuickItem& target) {
    return target.mapRectToScene(QRectF(0, 0, target.width(), target.height()));
}
void report(Agent& agent, Activity activity) {
    wire::AttentionSnapshot snapshot;
    snapshot.available = true;
    snapshot.connected = true;
    snapshot.ready = true;
    snapshot.activity = activity;
    agent.applyAttention(snapshot);
}
void write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "write " + path.toStdString());
    require(file.write(bytes) == bytes.size(), "write all of " + path.toStdString());
}
QJsonObject step(int index, const char* type, const char* field, const QString& text) {
    return {{"step_index", index},
            {"source", type == QLatin1String("USER_INPUT") ? "USER_EXPLICIT" : "MODEL"},
            {"type", type},
            {"status", "DONE"},
            {"created_at",
             QDateTime::currentDateTimeUtc().addSecs(-600 + index * 30).toString(Qt::ISODate)},
            {field, text}};
}

// The bound sequences of every Shortcut in the window.
QList<QKeySequence> shortcut_sequences(QQuickWindow& window) {
    QList<QKeySequence> found;
    const auto add = [&found](const QVariant& value) {
        if (value.metaType().id() == QMetaType::QKeySequence)
            found.append(value.value<QKeySequence>());
        else if (!value.toString().isEmpty())
            found.append(QKeySequence::fromString(value.toString(), QKeySequence::PortableText));
    };
    for (auto* object : window.findChildren<QObject*>()) {
        if (object->metaObject()->indexOfProperty("sequences") < 0 ||
            object->metaObject()->indexOfProperty("autoRepeat") < 0)
            continue;
        for (const auto& value : object->property("sequences").toList())
            add(value);
        add(object->property("sequence"));
    }
    return found;
}

// The window at rest now that the Factory view is gone: a lapis.json that
// still says "visual": {"factory": true} loads without a complaint and keeps
// the key as written, nothing in the window offers the view (no control, no
// Commands entry, no Command-Shift-F), the sidebar has no bottom block (no
// Visual view title or light and dark toggle, no This agent or All agents,
// no Commands button) and its list takes the full height in every density,
// the sidebar still slides, and an agent link in a thread opens that agent.
// With --capture it saves sidebar_<density>.png (1200x800, dark) in DIR.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
int run(const QString& captures) {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory");
    Workspace workspace(WorkspaceMode::fixture);
    require(workspace.addFixtureAgent("lead", "Lead", "general", "claude", ""), "a thread agent");
    const auto thread = QDir(directory.path()).filePath("lead.jsonl");
    write(thread, QByteArray(R"({"type":"user","uuid":"u","message":{"content":"Who renders?"}})"
                             "\n"
                             R"({"type":"assistant","uuid":"a","message":{"content":[{"type":)"
                             R"("text","text":"Ask [Renderer](lapis://agent/renderer)."}]}})"
                             "\n"));
    require(workspace.setFixtureConversation("lead", thread), "the lead's thread");
    report(*workspace.agent("lead"), Activity::turn_completed);

    // A file written while the view existed: it loads cleanly and the key is
    // ignored, and saving another setting leaves it as the person wrote it.
    const auto config_path = QDir(directory.path()).filePath("lapis.json");
    write(config_path, R"({"version": 1, "visual": {"factory": true}})");
    Config config;
    config.setSourcePathForTesting(config_path);
    require(config.load(), "a config with visual.factory loads");
    require(config.diagnostic().isEmpty(),
            "no complaint about visual.factory: " + config.diagnostic().toStdString());
    require(!config.visual().contains(QStringLiteral("factory")), "visual.factory is ignored");
    require(config.setAppearance(QStringLiteral("dark")), "dark appearance");
    {
        QFile file(config_path);
        require(file.open(QIODevice::ReadOnly), "read lapis.json");
        const auto visual =
            QJsonDocument::fromJson(file.readAll()).object().value("visual").toObject();
        require(visual.value("factory").toBool() && visual.value("appearance") == "dark",
                "a save keeps the old key untouched beside the new setting");
    }
    require(workspace.selectAgent("renderer"), "a sample agent on the stage");

    AppWindow preview(workspace, {.source = QUrl::fromLocalFile(QStringLiteral(LAPIS_QML_SOURCE)),
                                  .compact = false,
                                  .screen = QString(),
                                  .config = &config});
    require(preview.load(), "the production window loads");
    auto* window = preview.window();
    require(window != nullptr, "the window exists");
    window->resize(1200, 800);
    window->show();
    window->requestActivate();
    pump(200);
    const auto save = [&](const QString& name) {
        if (captures.isEmpty())
            return;
        pump(250);
        const auto path = QDir(captures).filePath(name);
        require(window->grabWindow().save(path), "save " + path.toStdString());
        std::cout << "visual_ui_test: saved " << name.toStdString() << '\n';
    };

    // Nothing offers the Factory view.
    for (const char* name : {"visualFactoryMode", "factoryBoard", "factoryHeader",
                             "backToFactoryBar", "homeAttentionInbox", "factoryShortcut"})
        require(find(window->contentItem(), QString::fromLatin1(name)) == nullptr &&
                    window->findChild<QObject*>(QString::fromLatin1(name)) == nullptr,
                std::string("no ") + name);
    require(!window->property("factoryMode").isValid(), "no factoryMode property");
    QVariant bound;
    require(QMetaObject::invokeMethod(window, "bindings", Q_RETURN_ARG(QVariant, bound),
                                      Q_ARG(QVariant, QStringLiteral("toggleFactory"))) &&
                bound.toList().isEmpty(),
            "toggleFactory has no binding");
    const auto sequences = shortcut_sequences(*window);
    require(sequences.size() > 10, "the window's shortcuts are found");
    const QKeySequence command_shift_f(Qt::META | Qt::SHIFT | Qt::Key_F);
    const QKeySequence control_shift_f(Qt::CTRL | Qt::SHIFT | Qt::Key_F);
    for (const auto& sequence : sequences)
        require(sequence != command_shift_f && sequence != control_shift_f,
                "Command-Shift-F is bound: " + sequence.toString().toStdString());
    QVariant entries;
    require(QMetaObject::invokeMethod(window, "commandEntries", Q_RETURN_ARG(QVariant, entries)),
            "read the Commands palette");
    require(entries.toList().size() > 10, "the palette has its commands");
    for (const auto& value : entries.toList()) {
        const auto entry = value.toMap();
        for (const char* field : {"id", "label", "shortcut", "reason", "keywords"})
            require(!entry.value(QString::fromLatin1(field))
                         .toString()
                         .contains(QStringLiteral("factory"), Qt::CaseInsensitive),
                    "a Factory command: " + entry.value("label").toString().toStdString());
    }
    // Command-Shift-F does nothing: the stage, the view and lapis.json stay.
    {
#ifdef Q_OS_MACOS
        const Qt::KeyboardModifiers command = Qt::MetaModifier;
#else
        const Qt::KeyboardModifiers command = Qt::ControlModifier;
#endif
        const QVariantMap visual_before = config.visual();
        QKeyEvent press(QEvent::KeyPress, Qt::Key_F, command | Qt::ShiftModifier);
        QKeyEvent release(QEvent::KeyRelease, Qt::Key_F, command | Qt::ShiftModifier);
        QCoreApplication::sendEvent(window, &press);
        QCoreApplication::sendEvent(window, &release);
        pump(100);
        require(workspace.focusedAgent() == workspace.agent("renderer") &&
                    config.visual() == visual_before,
                "Command-Shift-F changes nothing");
    }

    // No bottom block, in each density: no Visual view title or light and
    // dark toggle, no This agent or All agents, and the sidebar's list runs
    // from under its header (the needs-you badge and the two actions) to the
    // sidebar's bottom margin.
    for (const char* density : {"comfortable", "compact", "minimal"}) {
        require(config.setDensity(QString::fromLatin1(density)), std::string("density ") + density);
        pump(150);
        const std::string where = std::string(" (") + density + ")";
        for (const char* name : {"appearanceToggle", "visualThisAgent", "visualAllAgents"})
            require(find(window->contentItem(), QString::fromLatin1(name)) == nullptr,
                    std::string("no ") + name + where);
        auto* rail = item(*window, "categoryRail");
        require(text_of_any(rail, QStringLiteral("Visual view")) == nullptr,
                "no Visual view title in the sidebar" + where);
        // The window's two visible triggers live in the sidebar's header.
        require(shown(*window, "sidebarNeedsYou"), "the needs-you badge is shown" + where);
        require(shown(*window, "sidebarNewAgentButton"), "the new-agent trigger is shown" + where);
        require(shown(*window, "sidebarCommandsButton"), "the commands trigger is shown" + where);
        auto* header = item(*window, "sidebarHeader");
        auto* list = item(*window, "sidebarList");
        const auto box = list->mapRectToItem(rail, QRectF(0, 0, list->width(), list->height()));
        const auto head =
            header->mapRectToItem(rail, QRectF(0, 0, header->width(), header->height()));
        const auto inset = std::round(window->property("sidebarInset").toReal() * 0.7);
        require(head.top() <= 1 && std::abs(rail->height() - inset - box.bottom()) < 1,
                "the list runs to the sidebar's bottom margin" + where + ": " +
                    std::to_string(box.bottom()) + " of " + std::to_string(rail->height()));
        require(box.top() >= head.bottom() - 1, "the list starts under the header" + where);
        save(QStringLiteral("sidebar_%1.png").arg(QString::fromLatin1(density)));
    }
    require(config.setDensity(QStringLiteral("comfortable")), "back to comfortable");
    pump(150);

    // The sidebar still slides out and back, and the stage takes its room.
    const auto rail_width = window->property("railWidth").toReal();
    const auto stage_width = item(*window, "focusedPane")->width();
    require(std::abs(item(*window, "sidebarSlot")->width() - (rail_width + 8)) < 1,
            "the sidebar's slot holds it and its gap");
    require(QMetaObject::invokeMethod(window, "toggleSidebar"), "hide the sidebar");
    until([&] { return !item(*window, "sidebarSlot")->isVisible(); }, "the sidebar slides out");
    until([&] { return item(*window, "focusedPane")->width() >= stage_width + rail_width + 7; },
          "the stage takes the sidebar's room");
    require(QMetaObject::invokeMethod(window, "toggleSidebar"), "show the sidebar");
    until(
        [&] {
            return std::abs(item(*window, "sidebarSlot")->width() - (rail_width + 8)) < 1 &&
                   std::abs(item(*window, "focusedPane")->width() - stage_width) < 1;
        },
        "the sidebar slides back to where it was");

    // An agent link in a thread opens that agent.
    require(workspace.selectAgent("lead"), "the lead on the stage");
    until([&] { return window->property("visualCovers").toBool() && shown(*window, "visualView"); },
          "the lead shows as its thread");
    QQuickItem* reply = nullptr;
    until(
        [&] {
            return (reply = text_with(item(*window, "visualView"), "lapis://agent/renderer")) !=
                   nullptr;
        },
        "the thread renders the agent link");
    require(QMetaObject::invokeMethod(reply, "linkActivated",
                                      Q_ARG(QString, QStringLiteral("lapis://agent/rend"))),
            "activate the link");
    until([&] { return workspace.focusedAgent() == workspace.agent("renderer"); },
          "the link opens the agent it names");

    require(preview.diagnostics().isEmpty(),
            "QML diagnostics: " + preview.diagnostics().toStdString());
    std::cout << "visual_ui_test: PASS (offscreen/software; not native input or GPU acceptance)\n";
    return EXIT_SUCCESS;
}

// A Claude Code screen as a new session draws it, made up in its shape.
QString claude_screen(const QString& body) {
    return QStringLiteral(" * Welcome to Claude Code\r\n\r\n") + body;
}
QString claude_ready() {
    const QString rule(60, QChar(0x2500));
    return claude_screen(rule + QStringLiteral("\r\n❯ \r\n") + rule +
                         QStringLiteral("\r\n  ? for shortcuts\r\n"));
}
// The same, with a welcome line naming its model as Claude Code's box does.
QString claude_welcome(const QString& line) {
    const QString rule(60, QChar(0x2500));
    return claude_screen(QStringLiteral(" ") + line + QStringLiteral("\r\n\r\n") + rule +
                         QStringLiteral("\r\n❯ \r\n") + rule +
                         QStringLiteral("\r\n  ? for shortcuts\r\n"));
}
QString claude_trust() {
    const QString rule(60, QChar(0x2500));
    return rule + QStringLiteral("\r\n Accessing workspace:\r\n\r\n /work/project\r\n\r\n"
                                 " Is this a project you created or one you trust?\r\n\r\n"
                                 " ❯ 1. Yes, I trust this folder\r\n   2. No, exit\r\n\r\n"
                                 " Enter to confirm · Esc to cancel\r\n");
}
// Claude Code's model list from a stand-in CLI under `folder`: its default
// entry names Fable 5.2, and "opus" is an alias for claude-opus-5-5. Returns
// the stand-in's path.
QString claude_model_stand_in(const QString& folder) {
    const auto stand_in = QDir(folder).filePath("bin/claude");
    QDir().mkpath(QFileInfo(stand_in).absolutePath());
    write(
        stand_in,
        "#!/bin/sh\nread -r line\n"
        R"sh(echo '{"type":"control_response","response":{"subtype":"success","request_id":"models","response":{"models":[)sh"
        R"sh({"value":"default","displayName":"Default (recommended)","description":"Fable 5.2 · Best for everyday tasks","resolvedModel":"claude-fable-5-2","supportedEffortLevels":["low","medium","high"]},)sh"
        R"sh({"value":"opus","displayName":"Opus 5.5","resolvedModel":"claude-opus-5-5","supportedEffortLevels":["low","high","xhigh","max"]}]}}}')sh"
        "\ncat >/dev/null\n");
    QFile::setPermissions(stand_in,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    return stand_in;
}
void show_screen(Agent& agent, const QString& content) {
    lapis::session::Terminal terminal({100, 30});
    terminal.feed(content.toStdString());
    agent.applySnapshot(terminal.snapshot());
}

// A new session opens on its thread, never its terminal: an empty thread
// before its CLI saved anything (no other agent's rows), the bar holding
// what is typed while the CLI starts, a first prompt shown at once and the
// file taking over when it appears, the terminal shown for the CLI's own
// startup screen and covered again when it closes, with visual.all on by
// default. Offscreen and software; fixture screens, never a real CLI.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
int run_new_session(const QString& captures) {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory");
    Workspace workspace(WorkspaceMode::fixture);
    require(
        workspace.addFixtureAgent("older", "Older thread", "general", "claude", claude_trust()) &&
            workspace.addFixtureAgent("fresh", "New Claude Code", "general", "claude",
                                      claude_ready()) &&
            workspace.addFixtureAgent("booting", "New Codex", "general", "codex", "") &&
            workspace.addFixtureAgent("trust", "Untrusted folder", "general", "claude",
                                      claude_trust()) &&
            workspace.addFixtureAgent("plain", "Kept terminal", "general", "claude",
                                      claude_ready()) &&
            workspace.addFixtureAgent("defaulted", "No model given", "general", "claude",
                                      claude_ready()) &&
            workspace.addFixtureAgent("welcome", "Welcome names it", "general", "claude",
                                      claude_welcome(QStringLiteral("Sonnet 5.5 · Claude Max"))) &&
            workspace.addFixtureAgent("remote", "On another machine", "general", "claude",
                                      claude_ready()),
        "sample agents");
    for (const char* id :
         {"older", "fresh", "booting", "trust", "plain", "defaulted", "welcome", "remote"})
        report(*workspace.agent(id), Activity::idle);
    // What each was started with, as a saved agent keeps it (never run): a
    // model and level, Codex's -m and -c, none, and a remote command there.
    require(workspace.setFixtureLaunch("fresh", QStringLiteral("claude"),
                                       {QStringLiteral("--model"), QStringLiteral("opus"),
                                        QStringLiteral("--effort"), QStringLiteral("xhigh")}) &&
                workspace.setFixtureLaunch("booting", QStringLiteral("codex"),
                                           {QStringLiteral("-m"), QStringLiteral("gpt-6-sol"),
                                            QStringLiteral("-c"),
                                            QStringLiteral("model_reasoning_effort=high")}) &&
                workspace.setFixtureLaunch(
                    "remote", QStringLiteral("/usr/bin/ssh"),
                    {QStringLiteral("-o"), QStringLiteral("ControlPath=none"), QStringLiteral("-t"),
                     QStringLiteral("box"),
                     QStringLiteral(R"(cd '/work/x' && s=0199a000-0000-7000-8000-00000000c0de && )"
                                    R"(o=--session-id && { exec "${SHELL:-/bin/sh}" -lic )"
                                    R"('claude --model opus --effort high '"$o $s"; })")}),
            "launch commands");
    const auto stand_in = claude_model_stand_in(directory.path());
    HarnessModels models(
        [&](const QString& id) { return id == QLatin1String("claude") ? stand_in : QString(); },
        QDir(directory.path()).filePath("home"));
    models.refresh();
    until([&] { return !models.models(QStringLiteral("claude")).empty(); },
          "the stand-in's model list");
    workspace.setHarnessModels(&models);
    const auto older = QDir(directory.path()).filePath("older.jsonl");
    write(
        older,
        R"({"type":"user","uuid":"o-1","message":{"content":"An older question"}})"
        "\n"
        R"({"type":"assistant","uuid":"o-2","message":{"content":[{"type":"text","text":"An older answer."}]}})"
        "\n");
    require(workspace.setFixtureConversation("older", older), "the older thread");

    const auto config_path = QDir(directory.path()).filePath("lapis.json");
    write(config_path, R"({"version": 1})");
    Config config;
    config.setSourcePathForTesting(config_path);
    require(config.load() && config.visualAll(), "visual.all is on for a config without it");
    require(workspace.selectAgent("older"), "an agent with a saved thread first");

    AppWindow preview(workspace, {.source = QUrl::fromLocalFile(QStringLiteral(LAPIS_QML_SOURCE)),
                                  .compact = false,
                                  .screen = QString(),
                                  .config = &config});
    require(preview.load(), "the production window loads");
    auto* window = preview.window();
    require(window != nullptr, "the window exists");
    window->resize(1200, 800);
    window->show();
    window->requestActivate();
    pump(200);
    auto* model = qobject_cast<TranscriptModel*>(workspace.transcript());
    require(model != nullptr, "the thread's model");
    const auto flag = [&](const char* name) { return window->property(name).toBool(); };
    const auto text_of = [&](const char* name) {
        return item(*window, QString::fromLatin1(name))->property("text").toString();
    };

    // An agent with a file shows its thread, as before. Its screen shows a
    // dialog, which never uncovers it: only the person's own command does.
    until([&] { return shown(*window, "visualView") && model->rowCount() > 0; },
          "the older agent shows its thread");
    pump(1500);
    require(flag("visualCovers") && !flag("visualStartScreen"),
            "a dialog on an agent with a file does not uncover its terminal");

    // A new session: covered at once by an empty thread, no older rows.
    require(workspace.selectAgent("fresh"), "the new Claude Code session");
    until([&] { return flag("visualCovers") && shown(*window, "visualBlankState"); },
          "the new session opens on its empty thread");
    require(model->rowCount() == 0 && model->path().isEmpty() &&
                model->formatName() == QStringLiteral("claude"),
            "the empty thread shows nothing of the older agent's");
    require(text_of("visualBlankTitle") == QStringLiteral("Claude Code"), "it names the CLI");
    until(
        [&] {
            return text_of("visualBlankStatus") == QStringLiteral("Ready for your first message");
        },
        "its input box shows, so it is ready");
    require(!flag("visualStarting"), "the bar sends");
    // The bar names the model and level it was started with, from the
    // start: the menu's names, its tick and that model's levels, not pending.
    const auto label_of = [&](const char* name) {
        return item(*window, QString::fromLatin1(name))->property("label").toString();
    };
    const auto bar = [&] { return label_of("visualModel") + " / " + label_of("visualEffort"); };
    auto* thread_view = item(*window, "visualView");
    const auto ticked = [&] {
        return thread_view->property("currentEntry").toMap().value("id").toString();
    };
    until([&] { return bar() == "Opus 5.5 / Extra High"; },
          "a new session shows its launch model and level: " + bar().toStdString());
    // A model the list names by its raw id, or does not have, reads as
    // its short name; another CLI's model stays as reported.
    const auto short_name = [&](const char* id) {
        QVariant label;
        require(QMetaObject::invokeMethod(thread_view, "modelLabel", Q_RETURN_ARG(QVariant, label),
                                          Q_ARG(QVariant, QString::fromLatin1(id))),
                "ask for a model's label");
        return label.toString();
    };
    require(short_name("claude-fable-5-2[1m]") == "Fable 5.2 (1M)" &&
                short_name("claude-fable-5-2") == "Fable 5.2" &&
                short_name("claude-opus-4-20250514") == "Opus 4" &&
                short_name("glm-5.4") == "GLM 5.4" && short_name("gpt-6-astra") == "gpt-6-astra",
            "raw model ids read as short names: " +
                short_name("claude-fable-5-2[1m]").toStdString());
    require(ticked() == "opus" &&
                thread_view->property("currentEfforts").toStringList() ==
                    QStringList({"low", "high", "xhigh", "max"}) &&
                !model->choicePending(),
            "the menu ticks it and offers its levels before any reply");
    QVariant entries;
    require(QMetaObject::invokeMethod(window, "commandEntries", Q_RETURN_ARG(QVariant, entries)),
            "read the palette");
    bool offered = false;
    for (const auto& value : entries.toList()) {
        const auto entry = value.toMap();
        offered = offered || (entry.value("id").toString() == "toggleVisual" &&
                              entry.value("label").toString() == "Show terminal for this agent" &&
                              entry.value("enabled").toBool());
    }
    require(offered, "Commands offers its terminal");
    const auto save = [&](const char* name) {
        if (captures.isEmpty())
            return;
        pump(250);
        const auto path = QDir(captures).filePath(QString::fromLatin1(name));
        require(window->grabWindow().save(path), "save " + path.toStdString());
        std::cout << "visual_ui_test: saved " << name << '\n';
    };
    save("new_session_empty.png");

    // The first prompt goes through the bar's own send (the fixture has no
    // live terminal, so a stand-in takes what would be typed into it),
    // shows at once, the file is looked for twice a second, and the thread
    // takes over when the CLI saves it.
    auto* view = item(*window, "visualView");
    auto* input = qvariant_cast<QQuickItem*>(view->property("composer"));
    require(input != nullptr, "the bar's text field");
    auto* engine = qmlEngine(view);
    require(engine != nullptr, "the window's engine");
    auto typed = engine->evaluate(QStringLiteral(
        "(function() { var sent = []; var f = function(text) { sent.push(text); return true };"
        " f.sent = sent; return f })()"));
    require(typed.isCallable(), "a stand-in terminal");
    view->setProperty("submit", QVariant::fromValue(typed));
    input->setProperty("text", QStringLiteral("Summarize the README"));
    require(QMetaObject::invokeMethod(view, "send"), "press Send");
    require(typed.property("sent").property(0).toString() == QStringLiteral("Summarize the README"),
            "the prompt goes to the terminal: " +
                view->property("notice").toString().toStdString());
    require(input->property("text").toString().isEmpty(), "the bar clears");
    until([&] { return flag("visualFirstSend") && shown(*window, "pendingPrompt"); },
          "the first prompt shows as pending");
    require(!shown(*window, "visualBlankState"), "the empty state gives way to it");
    require(bar() == "Opus 5.5 / Extra High", "through the first send: " + bar().toStdString());
    save("new_session_first_send.png");
    const auto fresh = QDir(directory.path()).filePath("fresh.jsonl");
    write(fresh, R"({"type":"user","uuid":"f-1","message":{"content":"Summarize the README"}})"
                 "\n");
    require(workspace.setFixtureConversation("fresh", fresh), "the CLI saves its first record");
    QElapsedTimer takeover;
    takeover.start();
    until([&] { return model->path() == fresh && model->rowCount() > 0; },
          "the thread takes over from its file");
    require(takeover.elapsed() < 1500,
            "the file is found within a second: " + std::to_string(takeover.elapsed()) + " ms");
    require(model->pendingPrompts().isEmpty() && !flag("visualFirstSend") &&
                !shown(*window, "visualBlankState") && flag("visualCovers"),
            "the recorded prompt leaves pending and the thread stays covering");
    require(model->model().isEmpty() && bar() == "Opus 5.5 / Extra High",
            "the file holds no reply yet: still what it was started with");
    // The reply reports the alias's API id: no change in the bar.
    {
        QFile file(fresh);
        require(file.open(QIODevice::Append), "append the reply");
        file.write(
            R"({"type":"assistant","uuid":"f-2","effort":"xhigh","message":{"model":"claude-opus-5-5","content":[{"type":"text","text":"It is a README."}]}})"
            "\n");
    }
    until([&] { return model->model() == "claude-opus-5-5"; }, "the reply is read");
    require(bar() == "Opus 5.5 / Extra High" && ticked() == "opus",
            "the reported API id keeps the same name and tick: " + bar().toStdString());

    // A CLI still starting: nothing drawn, the bar holds what is typed.
    require(workspace.selectAgent("booting"), "the new Codex session");
    until([&] { return flag("visualCovers") && flag("visualStarting"); },
          "a starting CLI still opens on its thread");
    require(model->rowCount() == 0 && model->formatName() == QStringLiteral("codex"),
            "an empty Codex thread");
    require(text_of("visualBlankTitle") == QStringLiteral("Codex") &&
                text_of("visualBlankStatus") == QStringLiteral("Starting…"),
            "it says the CLI is starting");
    input->setProperty("text", QStringLiteral("Run the sweep"));
    require(QMetaObject::invokeMethod(view, "send"), "press Send");
    require(input->property("text").toString() == QStringLiteral("Run the sweep") &&
                model->pendingPrompts().isEmpty() &&
                view->property("notice").toString().contains(QStringLiteral("still starting")),
            "nothing goes to a CLI that is not ready; the message stays in the bar");
    input->setProperty("text", QString());
    require(bar() == "gpt-6-sol / High" && shown(*window, "visualModel"),
            "Codex: its -m and level, never the agent shown before: " + bar().toStdString());

    // Started with no model: Claude Code's default entry names it, and the
    // menu ticks that entry.
    require(workspace.selectAgent("defaulted"), "a Claude Code started with no model");
    until([&] { return bar() == "Fable 5.2 / Effort"; },
          "its CLI's listed default: " + bar().toStdString());
    require(ticked() == "default" && !model->choicePending() &&
                thread_view->property("currentEfforts").toStringList() ==
                    QStringList({"low", "medium", "high"}),
            "the default entry is ticked with its levels");
    // A pick before its file exists shows pending and stays with the agent.
    model->choose(QStringLiteral("opus"), QStringLiteral("low"), {}, {});
    until([&] { return bar() == "Opus 5.5… / Low…"; },
          "a pick before any file shows at once: " + bar().toStdString());
    // Its start screen names a model: that, over the listed default.
    require(workspace.selectAgent("welcome"), "a Claude Code whose welcome names its model");
    until([&] { return bar() == "Sonnet 5.5 / Effort"; },
          "what its screen says: " + bar().toStdString());
    require(workspace.selectAgent("defaulted"), "back");
    until([&] { return bar() == "Opus 5.5… / Low…"; },
          "the pick is still that agent's: " + bar().toStdString());
    const auto defaulted = QDir(directory.path()).filePath("defaulted.jsonl");
    write(defaulted, R"({"type":"user","uuid":"d-1","message":{"content":"Go"}})"
                     "\n");
    require(workspace.setFixtureConversation("defaulted", defaulted), "its CLI saves a file");
    until([&] { return model->path() == defaulted; }, "the file shows");
    require(bar() == "Opus 5.5… / Low…", "the pick carries into the file: " + bar().toStdString());

    // A remote agent: the words of its command there.
    const auto remote = QDir(directory.path()).filePath("remote.jsonl");
    write(remote, R"({"type":"user","uuid":"r-1","message":{"content":"Go"}})"
                  "\n");
    require(workspace.setFixtureConversation("remote", remote), "the remote agent's mirror");
    require(workspace.selectAgent("remote"), "the remote agent");
    until([&] { return model->path() == remote && bar() == "Opus 5.5 / High"; },
          "a remote agent's launch model and level: " + bar().toStdString());

    // A trust prompt in place of the input box: the terminal shows, with a
    // note, and the thread covers again once the input box is back.
    require(workspace.selectAgent("trust"), "a new session on a trust prompt");
    until([&] { return flag("visualStartScreen") && !flag("visualCovers"); },
          "the CLI's own startup screen uncovers the terminal");
    require(shown(*window, "liveTerminal") && !shown(*window, "visualView") &&
                shown(*window, "visualDialogNote"),
            "the terminal shows with a note why");
    require(model->pendingPrompts().isEmpty(), "lapis typed nothing into it");
    save("new_session_trust_screen.png");
    show_screen(*workspace.agent("trust"), claude_ready());
    until([&] { return flag("visualCovers") && !flag("visualStartScreen"); },
          "answered, the thread covers the terminal again");
    require(shown(*window, "visualBlankState") && !shown(*window, "visualDialogNote"),
            "the empty thread is back");

    // A person's own "Show terminal" still wins, and a sample shell (no
    // CLI the view reads) shows its terminal.
    require(workspace.selectAgent("plain"), "another new session");
    until([&] { return flag("visualCovers"); }, "on its thread");
    require(QMetaObject::invokeMethod(window, "toggleVisual"), "Show terminal");
    until([&] { return !flag("visualActive") && !shown(*window, "visualView"); },
          "the person's choice shows the terminal");
    require(workspace.selectAgent("shell"), "a sample agent no reader knows");
    pump(300);
    require(!flag("visualActive") && !shown(*window, "visualView"),
            "an agent with no CLI the view reads shows its terminal");
    require(workspace.selectAgent("plain"), "back to the kept terminal");
    pump(300);
    require(!flag("visualActive") && workspace.agentView("plain") == QStringLiteral("terminal"),
            "the choice holds, kept with the agent");

    require(preview.diagnostics().isEmpty(),
            "QML diagnostics: " + preview.diagnostics().toStdString());
    std::cout << "visual_ui_test: new sessions PASS (offscreen/software fixture screens; not a "
                 "real CLI's startup, native input or GPU acceptance)\n";
    return EXIT_SUCCESS;
}

// The per-agent Thread switch: every thread-capable agent opens on its
// thread by default; the switch sits just right of the model and effort
// pickers, as tall as they are; turning it off shows that agent's terminal
// alone, kept with the agent through a window reload; the same switch, off,
// sits in the terminal's bottom-right corner and brings the thread back;
// neither switch ever holds the keyboard, which follows the shown view as
// the Commands entry does; Commands names both ways plainly; a plain shell
// has neither; visual.all false leaves agents without a choice on their
// terminals; Command-Shift-P still opens Commands. Offscreen and software;
// fixture agents and a stand-in model list.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
int run_view_knob(const QString& captures) {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory");
    Workspace workspace(WorkspaceMode::fixture);
    require(workspace.addFixtureAgent("alpha", "Alpha", "general", "claude", claude_ready()) &&
                workspace.addFixtureAgent("beta", "Beta", "general", "claude", claude_ready()),
            "two Claude Code agents");
    for (const char* id : {"alpha", "beta"}) {
        report(*workspace.agent(id), Activity::idle);
        const auto path = QDir(directory.path()).filePath(QString::fromLatin1(id) + ".jsonl");
        write(
            path,
            R"({"type":"user","uuid":"u","message":{"content":"Why is the warm switch slow?"}})"
            "\n"
            R"({"type":"assistant","uuid":"a","message":{"content":[{"type":"text","text":"Each switch measured the whole screen again."}]}})"
            "\n");
        require(workspace.setFixtureConversation(QString::fromLatin1(id), path),
                std::string("a thread for ") + id);
        require(workspace.setFixtureLaunch(QString::fromLatin1(id), QStringLiteral("claude"),
                                           {QStringLiteral("--model"), QStringLiteral("opus"),
                                            QStringLiteral("--effort"), QStringLiteral("xhigh")}),
                std::string("a launch for ") + id);
    }
    const auto stand_in = claude_model_stand_in(directory.path());
    HarnessModels models(
        [&](const QString& id) { return id == QLatin1String("claude") ? stand_in : QString(); },
        QDir(directory.path()).filePath("home"));
    models.refresh();
    until([&] { return !models.models(QStringLiteral("claude")).empty(); },
          "the stand-in's model list");
    workspace.setHarnessModels(&models);

    const auto config_path = QDir(directory.path()).filePath("lapis.json");
    write(config_path, R"({"version": 1})");
    Config config;
    config.setSourcePathForTesting(config_path);
    require(config.load() && config.visualAll(), "visual.all is on for a config without it");
    require(config.setAppearance(QStringLiteral("dark")), "dark appearance");
    require(workspace.selectAgent("alpha"), "alpha first");

    std::unique_ptr<AppWindow> preview;
    QQuickWindow* window = nullptr;
    const auto open = [&] {
        preview.reset();
        pump(50);
        preview = std::make_unique<AppWindow>(
            workspace,
            AppWindowOptions{.source = QUrl::fromLocalFile(QStringLiteral(LAPIS_QML_SOURCE)),
                             .compact = false,
                             .screen = QString(),
                             .config = &config});
        require(preview->load(), "the production window loads");
        window = preview->window();
        require(window != nullptr, "the window exists");
        window->resize(1200, 800);
        window->show();
        window->requestActivate();
        pump(200);
    };
    open();
    const auto flag = [&](const char* name) { return window->property(name).toBool(); };
    const auto covers = [&] { return flag("visualCovers") && shown(*window, "visualView"); };
    const auto command_label = [&] {
        QVariant entries;
        require(
            QMetaObject::invokeMethod(window, "commandEntries", Q_RETURN_ARG(QVariant, entries)),
            "read the palette");
        for (const auto& value : entries.toList())
            if (value.toMap().value("id").toString() == "toggleVisual")
                return value.toMap().value("label").toString();
        return QString();
    };
    // A close-up of `area` (window coordinates), twice the size.
    const auto save_area = [&](const char* name, const QRectF& area) {
        if (captures.isEmpty())
            return;
        pump(250);
        const auto image = window->grabWindow();
        const auto scale = image.width() / static_cast<double>(window->width());
        const QRect pixels(static_cast<int>(area.x() * scale), static_cast<int>(area.y() * scale),
                           static_cast<int>(area.width() * scale),
                           static_cast<int>(area.height() * scale));
        const auto path = QDir(captures).filePath(QString::fromLatin1(name));
        require(image.copy(pixels.intersected(image.rect()))
                    .scaled(pixels.size() * 2, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                    .save(path),
                "save " + path.toStdString());
        std::cout << "visual_ui_test: saved " << name << '\n';
    };
    const auto save = [&](const char* name) {
        if (captures.isEmpty())
            return;
        pump(250);
        const auto path = QDir(captures).filePath(QString::fromLatin1(name));
        require(window->grabWindow().save(path), "save " + path.toStdString());
        std::cout << "visual_ui_test: saved " << name << '\n';
    };

    // On by default for every agent that can show a thread.
    until(covers, "alpha opens on its thread");
    require(workspace.selectAgent("beta"), "beta");
    until(covers, "beta opens on its thread too");
    require(workspace.agentView("alpha").isEmpty() && workspace.agentView("beta").isEmpty(),
            "no agent has a choice of its own yet");
    require(command_label() == QStringLiteral("Show terminal for this agent"),
            "Commands names the way to the terminal: " + command_label().toStdString());
    require(workspace.selectAgent("alpha"), "back to alpha");
    until(covers, "alpha on its thread");

    // The bar's switch: right of the model and effort pickers, as tall.
    until(
        [&] {
            return shown(*window, "visualModel") && shown(*window, "visualEffort") &&
                   shown(*window, "visualViewKnob");
        },
        "the bar shows model, effort and the Thread switch");
    auto* bar_knob = item(*window, "visualViewKnob");
    const auto model_box = scene_box(*item(*window, "visualModel"));
    const auto effort_box = scene_box(*item(*window, "visualEffort"));
    const auto knob_box = scene_box(*bar_knob);
    require(effort_box.left() >= model_box.right() - 0.5 &&
                knob_box.left() >= effort_box.right() - 0.5 &&
                knob_box.left() - effort_box.right() < 8,
            "the switch sits immediately right of Model and Effort");
    require(std::abs(knob_box.center().y() - effort_box.center().y()) < 1 &&
                std::abs(knob_box.height() - effort_box.height()) < 0.5,
            "and is as tall as the pickers, on their line");
    require(bar_knob->property("on").toBool(), "it reads on while the thread shows");
    save_area("view_knob_composer.png",
              QRectF(model_box.left() - 24, model_box.top() - 18,
                     knob_box.right() - model_box.left() + 120, model_box.height() + 36));

    // Off: alpha's terminal, and only alpha's. The bar had the keyboard; the
    // switch never takes it, and the keyboard follows the terminal shown.
    auto* view = item(*window, "visualView");
    auto* input = qvariant_cast<QQuickItem*>(view->property("composer"));
    require(input != nullptr, "the bar's text field");
    require(QMetaObject::invokeMethod(window, "visualFocus"), "the bar takes the keyboard");
    until([&] { return input->hasActiveFocus(); }, "the bar has the keyboard");
    click(*window, *bar_knob);
    until([&] { return !flag("visualCovers") && shown(*window, "terminalViewKnob"); },
          "turned off, alpha shows its terminal with the switch over it");
    require(!bar_knob->hasActiveFocus() && !bar_knob->activeFocusOnTab(),
            "the bar's switch never holds the keyboard");
    auto* terminal = item(*window, "liveTerminal");
    until([&] { return terminal->hasActiveFocus(); }, "the keyboard follows the terminal shown");
    require(workspace.agentView("alpha") == QStringLiteral("terminal"), "kept with alpha");
    require(command_label() == QStringLiteral("Show thread for this agent"),
            "Commands names the way back: " + command_label().toStdString());

    // The return switch: off, bottom-right over the terminal, the same size.
    auto* terminal_knob = item(*window, "terminalViewKnob");
    const auto corner = scene_box(*terminal_knob);
    const auto screen = scene_box(*terminal);
    require(screen.contains(corner) && screen.right() - corner.right() < 8 &&
                screen.bottom() - corner.bottom() < 8,
            "the return switch sits in the terminal's bottom-right corner");
    require(std::abs(corner.height() - knob_box.height()) < 0.5 &&
                !terminal_knob->property("on").toBool() && !terminal_knob->hasActiveFocus() &&
                !terminal_knob->activeFocusOnTab(),
            "as tall as the bar's, reading off, never a keyboard target");
    require(corner.height() < screen.height() / 10, "it covers little of the terminal");
    save("view_knob_terminal_window.png");
    save_area("view_knob_terminal.png",
              QRectF(screen.right() - 360, screen.bottom() - 110, 360, 110));

    // Beta is untouched.
    require(workspace.selectAgent("beta"), "beta");
    until(covers, "beta still shows its thread");
    require(workspace.agentView("beta").isEmpty() && !shown(*window, "terminalViewKnob"),
            "beta has no choice and no return switch");

    // A reloaded window: alpha still shows its terminal, beta its thread.
    require(workspace.selectAgent("alpha"), "alpha");
    open();
    pump(300);
    require(!flag("visualCovers") && shown(*window, "terminalViewKnob"),
            "after a reload alpha keeps its terminal");
    require(workspace.selectAgent("beta"), "beta");
    until(covers, "and beta its thread");

    // The return switch brings the thread back, with the bar's keyboard;
    // it never took the terminal's.
    require(workspace.selectAgent("alpha"), "alpha");
    until([&] { return !flag("visualCovers") && shown(*window, "terminalViewKnob"); },
          "alpha's terminal");
    terminal = item(*window, "liveTerminal");
    require(QMetaObject::invokeMethod(window, "visualFocus"), "the terminal takes the keyboard");
    until([&] { return terminal->hasActiveFocus(); }, "the terminal has the keyboard");
    terminal_knob = item(*window, "terminalViewKnob");
    click(*window, *terminal_knob);
    until(covers, "the return switch shows alpha's thread");
    require(!terminal_knob->hasActiveFocus() && !shown(*window, "terminalViewKnob"),
            "the return switch is gone and never held the keyboard");
    view = item(*window, "visualView");
    input = qvariant_cast<QQuickItem*>(view->property("composer"));
    until([&] { return input != nullptr && input->hasActiveFocus(); },
          "the keyboard follows the thread's bar");
    require(workspace.agentView("alpha") == QStringLiteral("thread"), "kept as a thread");

    // A plain shell has no thread: neither switch.
    require(workspace.selectAgent("shell"), "a sample shell");
    pump(300);
    require(!flag("visualActive") && !shown(*window, "visualViewKnob") &&
                !shown(*window, "terminalViewKnob"),
            "a shell shows its terminal with no switch");

    // visual.all false: an agent with no choice shows its terminal and offers
    // its thread; alpha's own choice still wins.
    require(config.setVisual(QStringLiteral("all"), false), "visual.all off");
    require(workspace.selectAgent("beta"), "beta");
    until([&] { return !flag("visualCovers") && shown(*window, "terminalViewKnob"); },
          "beta follows visual.all to its terminal, with the switch to its thread");
    require(workspace.selectAgent("alpha"), "alpha");
    until(covers, "alpha's own choice wins over visual.all");
    require(config.setVisual(QStringLiteral("all"), true), "visual.all back on");

    // Command-Shift-P still opens Commands.
    const auto open_commands = config.sequences(QStringLiteral("openCommands"));
    require(!open_commands.isEmpty(), "Commands has a shortcut");
    {
        const auto combination = QKeySequence(open_commands.front())[0];
        QKeyEvent press(QEvent::KeyPress, combination.key(), combination.keyboardModifiers());
        QKeyEvent release(QEvent::KeyRelease, combination.key(), combination.keyboardModifiers());
        QCoreApplication::sendEvent(window, &press);
        QCoreApplication::sendEvent(window, &release);
    }
    auto* commands = window->findChild<QObject*>(QStringLiteral("commandsDialog"));
    require(commands != nullptr, "the Commands palette exists");
    until([&] { return commands->property("opened").toBool(); },
          open_commands.front().toStdString() + " opens Commands");
    require(QMetaObject::invokeMethod(commands, "close"), "close Commands");
    until([&] { return !commands->property("visible").toBool(); }, "Commands closes");

    require(preview->diagnostics().isEmpty(),
            "QML diagnostics: " + preview->diagnostics().toStdString());
    std::cout << "visual_ui_test: view knob PASS (offscreen/software fixture agents; not native "
                 "input or GPU acceptance)\n";
    return EXIT_SUCCESS;
}

} // namespace

namespace tab_flow {
using namespace lapis::desktop;

QByteArray claude_thread(const char* question, const char* answer) {
    return QByteArray(R"({"type":"user","uuid":"u","message":{"content":")") + question + R"("}})" +
           "\n" +
           R"({"type":"assistant","uuid":"a","message":{"content":[{"type":"text","text":")" +
           answer + R"("}]}})" + "\n";
}

// Tab in the visual view's bar, as the owner uses it: Tab takes the guess,
// Tab again sends it unchanged, and Tab on an empty bar moves to the agent
// that most needs the person, with the bar's keyboard and that agent's guess
// ready, so the chain goes on. Edited text never goes on a Tab, a held Tab
// repeats nothing, a request is never answered, an IME composition keeps
// Tab, and with nobody else waiting a quiet note says so. Offscreen and
// software; fixture agents, a stand-in predictor and a stand-in terminal.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
int run_tab_flow(const QString& captures) {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory");
    Workspace workspace(WorkspaceMode::fixture);
    require(workspace.addFixtureAgent("alpha", "Alpha", "general", "claude", "") &&
                workspace.addFixtureAgent("beta", "Beta", "general", "claude", "") &&
                workspace.addFixtureAgent("gamma", "Gamma", "general", "agy", "") &&
                workspace.addFixtureAgent("busy", "Busy", "general", "codex", ""),
            "sample agents");
    for (const char* id : {"alpha", "beta", "busy"}) {
        const auto path = QDir(directory.path()).filePath(QString::fromLatin1(id) + ".jsonl");
        write(path, claude_thread("Fix the parser", "Done: the parser handles tabs."));
        require(workspace.setFixtureConversation(QString::fromLatin1(id), path),
                std::string("a thread for ") + id);
    }
    QDir(directory.path()).mkpath("gamma");
    const auto gamma = QDir(directory.path()).filePath("gamma/transcript_full.jsonl");
    const auto prompt =
        step(0, "USER_INPUT", "content", "<USER_REQUEST>\nMigrate\n</USER_REQUEST>");
    write(gamma, QJsonDocument(prompt).toJson(QJsonDocument::Compact) + '\n');
    require(workspace.setFixtureConversation("gamma", gamma), "a thread for gamma");
    report(*workspace.agent("alpha"), Activity::turn_completed);
    report(*workspace.agent("beta"), Activity::turn_completed);
    report(*workspace.agent("busy"), Activity::working);
    // A fixture request stands for the agent's state only without a status
    // report (Agent::attentionCount).
    require(workspace.requestAttention({"gamma", "gate-g", "Approve: run migrate"}) &&
                workspace.agent("gamma")->statusKind() == "waiting",
            "gamma's request");
    Guesses guesses;
    // Alpha's guess says who wrote it; beta's author is unknown.
    guesses.offer("alpha", "Run the tests", "alpha:1", QStringLiteral("Fable 5.2 · high"));
    guesses.offer("beta", "Ship it", "beta:1");

    const auto config_path = QDir(directory.path()).filePath("lapis.json");
    write(config_path, R"({"version": 1})");
    Config config;
    config.setSourcePathForTesting(config_path);
    require(config.load() && config.visualAll(), "visual.all is on");
    require(workspace.selectAgent("alpha"), "start on alpha");

    AppWindow preview(workspace, {.source = QUrl::fromLocalFile(QStringLiteral(LAPIS_QML_SOURCE)),
                                  .compact = false,
                                  .screen = QString(),
                                  .config = &config,
                                  .nextPrompt = &guesses});
    require(preview.load(), "the production window loads");
    auto* window = preview.window();
    require(window != nullptr, "the window exists");
    window->resize(1200, 800);
    window->show();
    window->requestActivate();
    pump(200);
    const auto flag = [&](const char* name) { return window->property(name).toBool(); };
    const auto save = [&](const char* name) {
        if (captures.isEmpty())
            return;
        pump(250);
        const auto path = QDir(captures).filePath(QString::fromLatin1(name));
        require(window->grabWindow().save(path), "save " + path.toStdString());
        std::cout << "visual_ui_test: saved " << name << '\n';
    };
    auto* view = item(*window, "visualView");
    auto* input = qvariant_cast<QQuickItem*>(view->property("composer"));
    require(input != nullptr, "the bar's text field");
    until([&] { return flag("visualCovers") && shown(*window, "visualView"); },
          "alpha shows as its thread");
    require(QMetaObject::invokeMethod(window, "visualFocus"), "the bar takes the keyboard");
    until([&] { return input->hasActiveFocus(); }, "the bar has the keyboard");

    // The terminal underneath, standing in: what the bar sends, by agent.
    auto* engine = qmlEngine(view);
    require(engine != nullptr, "the window's engine");
    auto submit = engine->evaluate(QStringLiteral(
        "(function() { var sent = []; var f = function(text) { sent.push(text); return true };"
        " f.sent = sent; return f })()"));
    require(submit.isCallable(), "a stand-in terminal");
    view->setProperty("submit", QVariant::fromValue(submit));
    const auto sent = [&] {
        QStringList out;
        const auto list = submit.property("sent");
        for (int i = 0, n = list.property("length").toInt(); i < n; ++i)
            out.append(list.property(static_cast<quint32>(i)).toString());
        return out;
    };
    const auto focused = [&] {
        const auto* agent = workspace.focusedAgent();
        return agent != nullptr ? agent->agentId() : QString();
    };
    const auto text = [&] { return input->property("text").toString(); };
    const auto key = [&](int code, bool repeat = false, const QString& typed = {}) {
        QKeyEvent press(QEvent::KeyPress, code, Qt::NoModifier, typed, repeat);
        QKeyEvent release(QEvent::KeyRelease, code, Qt::NoModifier, typed, repeat);
        QCoreApplication::sendEvent(window, &press);
        QCoreApplication::sendEvent(window, &release);
        pump(30);
    };
    const auto tab = [&](bool repeat = false) { key(Qt::Key_Tab, repeat); };
    const auto state = [&] {
        return " (agent " + focused().toStdString() + ", text \"" + text().toStdString() +
               "\", suggestion \"" + view->property("suggestion").toString().toStdString() +
               "\", notice \"" + view->property("notice").toString().toStdString() + "\", sent [" +
               sent().join("|").toStdString() + "], events [" +
               guesses.events().join("|").toStdString() + "], bar focus " +
               std::to_string(input->hasActiveFocus()) + ")";
    };

    // Alpha offers its guess in the empty bar, and the hint says what Tab does.
    until([&] { return view->property("suggestion").toString() == "Run the tests"; },
          "alpha's guess shows" + state());
    until([&] { return guesses.events().contains("seen alpha:1"); },
          "the bar's guess counts as seen" + state());
    require(item(*window, "visualHint")->property("text").toString() ==
                "Tab to use · again to send · then the next agent",
            "the hint names the round" + state());
    const auto* author = item(*window, "visualSuggestionAuthor");
    require(author->isVisible() &&
                author->property("text").toString() == QStringLiteral("from Fable 5.2 · high"),
            "the guess says who wrote it" + state());
    save("tab_flow_offer.png");

    // Tab 1: the guess, editable, in the bar.
    tab();
    require(text() == "Run the tests" && sent().isEmpty(), "Tab 1 fills the guess" + state());
    require(guesses.events().contains("filled alpha:1"), "Tab 1 is logged as used" + state());
    // A held Tab repeats nothing: no send.
    tab(true);
    tab(true);
    require(sent().isEmpty() && text() == "Run the tests", "auto-repeat does not send" + state());

    // Tab 2: unchanged, it goes to alpha.
    tab();
    require(sent() == QStringList{"Run the tests"}, "Tab 2 sends the guess" + state());
    require(text().isEmpty() && focused() == "alpha", "the bar clears, still on alpha" + state());
    require(guesses.events().contains("sent alpha:1"), "Tab 2 is logged as sent" + state());
    tab(true);
    pump(100);
    require(focused() == "alpha", "auto-repeat does not move on" + state());

    // Tab 3: the agent that most needs the person (gamma's request), with the
    // bar's keyboard. Its CLI gets no guesses; Tab still moves.
    tab();
    until([&] { return focused() == "gamma"; }, "Tab 3 moves to the request" + state());
    until([&] { return flag("visualCovers") && input->hasActiveFocus(); },
          "gamma's bar has the keyboard" + state());
    require(view->property("waiting").toBool(), "gamma waits on its request" + state());

    // On a request Tab neither fills nor answers: an empty bar moves on.
    tab();
    until([&] { return focused() == "beta"; }, "Tab on a request moves on" + state());
    require(sent().size() == 1, "nothing was sent to the request" + state());
    until([&] { return input->hasActiveFocus(); }, "beta's bar has the keyboard" + state());
    until([&] { return view->property("suggestion").toString() == "Ship it"; },
          "beta's guess is offered at once" + state());
    require(item(*window, "visualHint")->property("text").toString() ==
                    "Tab to use · again to send · then the next agent" &&
                !item(*window, "visualSuggestionAuthor")->isVisible(),
            "a guess whose author is unknown names none" + state());
    save("tab_flow_offer_unsigned.png");

    // Edited after Tab, even back to the guess's words, the text waits for
    // Return.
    tab();
    require(text() == "Ship it" && guesses.events().contains("filled beta:1"),
            "Tab fills beta's guess" + state());
    require(item(*window, "visualHint")->property("text").toString() == "Tab or Return to send",
            "the hint says Tab sends it" + state());
    key(Qt::Key_Exclam, false, QStringLiteral("!"));
    require(text() == "Ship it!", "typed into the guess" + state());
    tab();
    require(sent().size() == 1 && text() == "Ship it!" && focused() == "beta",
            "Tab never sends edited text" + state());
    key(Qt::Key_Backspace);
    require(text() == "Ship it", "the edit undone" + state());
    tab();
    require(sent().size() == 1 && text() == "Ship it" && focused() == "beta",
            "Tab never sends text the person touched" + state());
    require(!guesses.events().contains("sent beta:1"), "nor logs it as sent" + state());
    key(Qt::Key_Exclam, false, QStringLiteral("!"));
    key(Qt::Key_Return);
    require(sent().size() == 2 && sent().at(1) == "Ship it!" && text().isEmpty(),
            "Return sends the edited text" + state());
    require(!guesses.events().contains("sent beta:1"), "a Return send is not a Tab send" + state());

    // An IME composition keeps Tab: no move.
    QInputMethodEvent compose(QStringLiteral("ni"), {});
    QCoreApplication::sendEvent(input, &compose);
    pump(30);
    require(input->property("preeditText").toString() == "ni", "a composition in the bar");
    tab();
    require(focused() == "beta", "Tab during a composition does not move" + state());
    QInputMethodEvent cancel(QString(), {});
    QCoreApplication::sendEvent(input, &cancel);
    pump(30);

    // Nobody else waiting: Tab stays and says so.
    require(workspace.resolveAttention({"gamma", "gate-g", {}}), "gamma's request answered");
    pump(50);
    tab();
    pump(100);
    require(focused() == "beta" && sent().size() == 2, "nothing waiting: Tab stays" + state());
    require(view->property("notice").toString() == "Nothing else is waiting",
            "and says nothing else waits" + state());
    save("tab_flow_nothing_waiting.png");

    require(preview.diagnostics().isEmpty(),
            "QML diagnostics: " + preview.diagnostics().toStdString());
    std::cout << "visual_ui_test: tab flow PASS (offscreen/software; stand-in predictor and "
                 "terminal; not native input, IME or GPU acceptance)\n";
    return EXIT_SUCCESS;
}
} // namespace tab_flow

int main(int argc, char** argv) {
    QString captures;
    bool new_session = false;
    bool tab_chain = false;
    bool view_knob = false;
    for (int index = 1; index < argc; ++index) {
        const std::string_view argument(argv[index]);
        if (argument == "--background")
            continue; // always: this test never shows a window
        if (argument == "--capture" && index + 1 < argc) {
            captures = QString::fromLocal8Bit(argv[++index]);
            continue;
        }
        if (argument == "--new-session") {
            new_session = true;
            continue;
        }
        if (argument == "--tab-flow") {
            tab_chain = true;
            continue;
        }
        if (argument == "--view-knob") {
            view_knob = true;
            continue;
        }
        std::cerr << "Usage: lapis_visual_ui_tests [--background] [--new-session | --tab-flow | "
                     "--view-knob] [--capture DIR]\n";
        return EXIT_FAILURE;
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QQuickWindow::setSceneGraphBackend("software");
    QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    QCoreApplication::setAttribute(Qt::AA_MacDontSwapCtrlAndMeta);
    QGuiApplication application(argc, argv);
    application.setQuitOnLastWindowClosed(false);
    QCoreApplication::setApplicationName(QStringLiteral("lapis-visual-ui-tests"));
    QCoreApplication::setOrganizationName(QStringLiteral("lapis"));
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    qmlRegisterUncreatableType<Agent>("Lapis", 1, 0, "Agent", "Owned by workspace");
    qmlRegisterType<TerminalSurface>("Lapis", 1, 0, "TerminalSurface");
    const auto drain = qScopeGuard([] {
        QCoreApplication::sendPostedEvents();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    });
    try {
        require(QGuiApplication::platformName() == QStringLiteral("offscreen"),
                "offscreen platform only");
        return tab_chain     ? tab_flow::run_tab_flow(captures)
               : new_session ? run_new_session(captures)
               : view_knob   ? run_view_knob(captures)
                             : run(captures);
    } catch (const std::exception& error) {
        std::cerr << "visual_ui_test: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
