// The shortcut registry: the one place every shortcut is written down, and
// the config's contract with it. The registry holds the window's own
// actions, then the terminal's and the thread's fixed keys; the window binds
// the first, the Commands palette shows them and the Settings page lists
// them. A config may change a window action's keys and nothing else.
#include "config.hpp"
#include "shortcut_registry.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QKeySequence>
#include <QTemporaryDir>
#include <QVariantList>
#include <QVariantMap>
#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
using lapis::desktop::Config;
using lapis::desktop::default_settings_shortcuts;
using lapis::desktop::shortcut_registry;
using lapis::desktop::shortcut_scope_name;
using lapis::desktop::ShortcutScope;

void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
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

// The registry is where every shortcut is written down: the window binds it,
// the Commands palette shows it, and the Settings page lists it. Each action
// must export its own name and its built-in keys, and every action in the
// registry must reach the Keys page.
void shortcut_registry_is_the_one_source() {
    const auto& registry = shortcut_registry();
    require(!registry.empty(), "the registry holds every action with a key");
    Config config;
    const QVariantList exported = config.shortcutActions();
    require(static_cast<int>(exported.size()) == static_cast<int>(registry.size()),
            "the registry exports every action to the window");

#ifdef Q_OS_MACOS
    const QString modifier = QStringLiteral("Meta+");
    const QStringList reopen_agent{QStringLiteral("Meta+Shift+T")};
    const QStringList close_agent{QStringLiteral("Meta+W")};
    const QStringList close_window{QStringLiteral("Meta+Shift+W")};
    const QStringList minimize_window{QStringLiteral("Meta+M")};
    const QStringList toggle_terminal{QStringLiteral("Meta+`"), QStringLiteral("Ctrl+`")};
    const QStringList choose_terminal{QStringLiteral("Meta+Shift+`"), QStringLiteral("Meta+~")};
    const QStringList next_category{QStringLiteral("Meta+]"), QStringLiteral("Meta+Alt+Right"),
                                    QStringLiteral("Meta+Shift+Down"),
                                    QStringLiteral("Meta+Shift+J")};
    const QStringList previous_category{QStringLiteral("Meta+["), QStringLiteral("Meta+Alt+Left"),
                                        QStringLiteral("Meta+Shift+Up"),
                                        QStringLiteral("Meta+Shift+K")};
    const QStringList next_window{QStringLiteral("Meta+Shift+]")};
    const QStringList previous_window{QStringLiteral("Meta+Shift+[")};
    const QStringList open_commands{QStringLiteral("Meta+Shift+P")};
    const QStringList toggle_visual{QStringLiteral("Meta+Shift+V")};
    const QStringList review_requests{QStringLiteral("Meta+Shift+A")};
    const QStringList reload_agent{QStringLiteral("Meta+Shift+R")};
    const QStringList reload_category{QStringLiteral("Meta+Alt+R")};
    const QStringList reload_every_agent{QStringLiteral("Meta+Alt+Shift+R")};
    const QStringList toggle_appearance{QStringLiteral("Meta+Alt+D")};
    const QStringList open_tools{QStringLiteral("Meta+Alt+T")};
#else
    const QString modifier = QStringLiteral("Ctrl+Shift+");
    const QStringList reopen_agent{QStringLiteral("Ctrl+Alt+Shift+T")};
    const QStringList close_agent{modifier + QStringLiteral("W")};
    const QStringList close_window;
    const QStringList minimize_window;
    const QStringList toggle_terminal{QStringLiteral("Ctrl+`")};
    const QStringList choose_terminal{QStringLiteral("Ctrl+Shift+~"), QStringLiteral("Ctrl+~")};
    const QStringList next_category{modifier + QStringLiteral("Alt+Right"),
                                    modifier + QStringLiteral("Down")};
    const QStringList previous_category{modifier + QStringLiteral("Alt+Left"),
                                        modifier + QStringLiteral("Up")};
    const QStringList next_window{modifier + QStringLiteral("]")};
    const QStringList previous_window{modifier + QStringLiteral("[")};
    const QStringList open_commands{modifier + QStringLiteral("P")};
    // Without a Command key these are left to the palette and to a config.
    const QStringList toggle_visual;
    const QStringList review_requests;
    const QStringList reload_agent;
    const QStringList reload_category;
    const QStringList reload_every_agent;
    const QStringList toggle_appearance;
    const QStringList open_tools;
#endif
    struct ExpectedWindowAction {
        QString action;
        QStringList sequences;
    };
    std::vector<ExpectedWindowAction> expected_window{
        {QStringLiteral("newAgent"), {modifier + QStringLiteral("T")}},
        {QStringLiteral("newCategory"), {modifier + QStringLiteral("N")}},
        {QStringLiteral("reopenAgent"), reopen_agent},
        {QStringLiteral("closeAgent"), close_agent},
        {QStringLiteral("resumeConversation"), {modifier + QStringLiteral("O")}},
        {QStringLiteral("nextCategory"), next_category},
        {QStringLiteral("previousCategory"), previous_category},
        {QStringLiteral("nextWindow"), next_window},
        {QStringLiteral("previousWindow"), previous_window},
        {QStringLiteral("toggleTerminal"), toggle_terminal},
        {QStringLiteral("chooseTerminal"), choose_terminal},
        {QStringLiteral("toggleSidebar"), {modifier + QStringLiteral("B")}},
        // The previews strip has no key of its own, but a config may name
        // one, so the window can bind it.
        {QStringLiteral("togglePreviews"), {}},
        {QStringLiteral("toggleVisual"), toggle_visual},
        {QStringLiteral("requests"), review_requests},
        {QStringLiteral("reloadTab"), reload_agent},
        {QStringLiteral("reloadCategory"), reload_category},
        {QStringLiteral("reloadWindow"), reload_every_agent},
        {QStringLiteral("toggleAppearance"), toggle_appearance},
        {QStringLiteral("openTools"), open_tools},
        {QStringLiteral("textBigger"),
         {modifier + QStringLiteral("="), modifier + QStringLiteral("+")}},
        {QStringLiteral("textSmaller"), {modifier + QStringLiteral("-")}},
        {QStringLiteral("textReset"), {modifier + QStringLiteral("0")}},
        {QStringLiteral("openCommands"), open_commands},
        {QStringLiteral("openSettings"), default_settings_shortcuts()},
        {QStringLiteral("reloadConfig"), {modifier + QStringLiteral("R")}},
        {QStringLiteral("minimizeWindow"), minimize_window},
        {QStringLiteral("closeWindow"), close_window},
        {QStringLiteral("detachWindow"), {}},
        {QStringLiteral("quit"), {modifier + QStringLiteral("Q")}},
    };
    for (int number = 1; number <= 9; ++number) {
        expected_window.push_back(
            {QStringLiteral("category%1").arg(number), {modifier + QString::number(number)}});
    }

    QStringList actions;
    QStringList labels;
    QStringList exported_window_actions;
    int terminal_actions = 0;
    int thread_actions = 0;
    for (const auto& action : registry) {
        require(!action.action.isEmpty() && !action.label.isEmpty(),
                "every action has a name and a label");
        require(!actions.contains(action.action), "every action has its own name");
        require(!labels.contains(action.label), "every action has its own label");
        actions.append(action.action);
        labels.append(action.label);
        const auto found =
            std::find_if(exported.cbegin(), exported.cend(), [&](const QVariant& value) {
                return value.toMap().value(QStringLiteral("action")).toString() == action.action;
            });
        require(found != exported.cend(), "every action in the registry is exported");
        const QVariantMap entry = found->toMap();
        require(entry.value(QStringLiteral("action")).toString() == action.action,
                "the exported action id is the registry's");
        require(entry.value(QStringLiteral("label")).toString() == action.label,
                "the exported label is the registry's");
        require(entry.value(QStringLiteral("defaults")).toStringList() == action.sequences,
                "the exported default keys are the registry's");
        switch (action.scope) {
        case ShortcutScope::Window:
            exported_window_actions.append(action.action);
            require(entry.value(QStringLiteral("configurable")).toBool(),
                    "a window action is configurable");
            require(entry.value(QStringLiteral("active")).toStringList() ==
                        config.sequences(action.action),
                    "the keys in force are the ones the config holds");
            break;
        case ShortcutScope::Terminal:
            ++terminal_actions;
            require(!entry.value(QStringLiteral("configurable")).toBool(),
                    "the terminal's own keys are fixed");
            require(entry.value(QStringLiteral("active")).toStringList() == action.sequences,
                    "the terminal's own keys are the registry's");
            break;
        case ShortcutScope::Thread:
            ++thread_actions;
            require(!entry.value(QStringLiteral("configurable")).toBool(),
                    "the thread's own keys are fixed");
            require(entry.value(QStringLiteral("active")).toStringList() == action.sequences,
                    "the thread's own keys are the registry's");
            break;
        }
    }
    require(exported_window_actions.size() == static_cast<qsizetype>(expected_window.size()),
            "every window action is accounted for in the registry");
    for (const auto& expected : expected_window) {
        const auto found =
            std::find_if(exported.cbegin(), exported.cend(), [&](const QVariant& value) {
                return value.toMap().value(QStringLiteral("action")).toString() == expected.action;
            });
        require(found != exported.cend(), "every expected window action is exported");
        const QVariantMap entry = found->toMap();
        require(entry.value(QStringLiteral("scope")).toString() == QStringLiteral("window"),
                "every window action exports the window scope");
        require(entry.value(QStringLiteral("defaults")).toStringList() == expected.sequences,
                "every window action exports its exact default sequences");
    }
    require(terminal_actions == 9 && thread_actions == 16,
            "the registry holds all 9 terminal chords and all 16 thread chords");
    require(shortcut_scope_name(ShortcutScope::Window) == QStringLiteral("window") &&
                shortcut_scope_name(ShortcutScope::Terminal) == QStringLiteral("terminal") &&
                shortcut_scope_name(ShortcutScope::Thread) == QStringLiteral("thread"),
            "the scopes are named as the page groups them");

    // The terminal's own keys: the suggestion fill is one of them, and the
    // paste chord is the platform's standard paste key, the one the terminal
    // surface matches.
    const auto fill = std::find_if(registry.cbegin(), registry.cend(), [](const auto& action) {
        return action.action == QStringLiteral("terminal.suggestionFill");
    });
    require(fill != registry.cend() && fill->scope == ShortcutScope::Terminal &&
                fill->sequences == QStringList{QStringLiteral("Alt+Tab")} &&
                fill->label.contains(QStringLiteral("Tab flow")),
            "the terminal's suggestion fill is a fixed key of its own");
    const auto paste = std::find_if(registry.cbegin(), registry.cend(), [](const auto& action) {
        return action.action == QStringLiteral("terminal.paste");
    });
    require(paste != registry.cend(), "the registry holds the terminal's paste chord");
    const QKeySequence standard{QKeySequence::Paste};
    require(paste->sequences.size() == 1 && paste->sequences.first() == standard.toString(),
            "the paste chord the page shows is the platform's standard paste key");
    const QKeySequence shown{paste->sequences.first()};
    const QKeyEvent press(QEvent::KeyPress, shown[0].key(), shown[0].keyboardModifiers());
    require(press.matches(QKeySequence::Paste),
            "the paste chord the page shows is the one the terminal accepts");

    // The thread's suggestion key is one key for the whole round: it takes
    // the suggestion, sends it unchanged, or moves to the agent that needs
    // the person.
    const auto suggestion =
        std::find_if(registry.cbegin(), registry.cend(), [](const auto& action) {
            return action.action == QStringLiteral("thread.suggestion");
        });
    require(suggestion != registry.cend() && suggestion->scope == ShortcutScope::Thread &&
                suggestion->label.contains(QStringLiteral("send")) &&
                suggestion->label.contains(QStringLiteral("agent")),
            "the suggestion key's label covers the whole round");
}

// The Keys page lists the rows the window gives it, scope by scope, so no
// action in the registry is missing from it and no second table of keys
// sits beside it.
void keys_page_rows_come_from_the_registry() {
    const auto& registry = shortcut_registry();
    Config config;
    const QVariantList exported = config.shortcutActions();
    require(static_cast<int>(exported.size()) == static_cast<int>(registry.size()),
            "the Keys page lists every action in the registry");
    // Every row is the registry's own: the lapis.json id, the label, the
    // scope and the built-in keys the page shows beside it.
    for (int index = 0; index < exported.size(); ++index) {
        const QVariantMap row = exported.at(index).toMap();
        const auto& action = registry.at(static_cast<std::size_t>(index));
        require(row.value(QStringLiteral("action")).toString() == action.action &&
                    row.value(QStringLiteral("label")).toString() == action.label &&
                    row.value(QStringLiteral("scope")).toString() ==
                        shortcut_scope_name(action.scope) &&
                    row.value(QStringLiteral("defaults")).toStringList() == action.sequences,
                "every row is the registry's own");
    }
    // The scopes the page groups by, each with rows of its own.
    for (const auto scope :
         {ShortcutScope::Window, ShortcutScope::Terminal, ShortcutScope::Thread}) {
        int rows = 0;
        for (const auto& action : registry) {
            if (action.scope != scope)
                continue;
            ++rows;
            const auto found =
                std::find_if(exported.cbegin(), exported.cend(), [&](const QVariant& value) {
                    return value.toMap().value(QStringLiteral("action")).toString() ==
                           action.action;
                });
            require(found != exported.cend(), "the page lists the scope's rows");
            require(found->toMap().value(QStringLiteral("scope")).toString() ==
                        shortcut_scope_name(scope),
                    "the row is in the scope the page groups it under");
        }
        require(rows > 0, "every scope has rows of its own");
    }
    // One table of keys: no action is listed twice, and no row carries keys
    // of its own beside the registry's.
    QStringList ids;
    for (const auto& value : exported) {
        const QString id = value.toMap().value(QStringLiteral("action")).toString();
        require(!id.isEmpty(), "every row names its action");
        require(!ids.contains(id), "no action is listed twice");
        ids.append(id);
    }
    // The previews strip is a row of the registry, not a dead binding: the
    // window's own action, with no key of its own.
    const auto previews =
        std::find_if(exported.cbegin(), exported.cend(), [](const QVariant& value) {
            return value.toMap().value(QStringLiteral("action")).toString() ==
                   QStringLiteral("togglePreviews");
        });
    require(previews != exported.cend(), "the previews toggle is a row of the registry");
    const QVariantMap row = previews->toMap();
    require(row.value(QStringLiteral("scope")).toString() == QStringLiteral("window") &&
                row.value(QStringLiteral("configurable")).toBool() &&
                row.value(QStringLiteral("defaults")).toStringList().isEmpty(),
            "the previews toggle is a window action with no key of its own");
}

// The config may change a window action's keys and nothing else: an id the
// registry does not own is refused, named in the diagnostic, and left
// without keys.
void rejected_ids_are_refused_and_diagnosed() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory for the refused ids");
    QJsonObject bindings;
    bindings.insert(QStringLiteral("terminal.copy"), QJsonArray{QStringLiteral("Ctrl+Alt+C")});
    bindings.insert(QStringLiteral("thread.suggestion"), QJsonArray{QStringLiteral("Ctrl+Alt+T")});
    bindings.insert(QStringLiteral("notAnAction"), QJsonArray{QStringLiteral("F8")});
    bindings.insert(QStringLiteral("togglePreviews"), QJsonArray{QStringLiteral("F8")});
    const QString path = write_config(
        QDir(directory.path()),
        QJsonDocument(QJsonObject{{QStringLiteral("keybindings"), bindings}}).toJson());
    Config config;
    config.setSourcePathForTesting(path);
    require(config.load(), "a config with refused ids still loads");
    const QString diagnostic = config.diagnostic();
    require(diagnostic.contains(QStringLiteral("terminal.copy")) &&
                diagnostic.contains(QStringLiteral("thread.suggestion")) &&
                diagnostic.contains(QStringLiteral("notAnAction")),
            "every refused id is named in the diagnostic");
    require(config.sequences(QStringLiteral("terminal.copy")).isEmpty() &&
                config.sequences(QStringLiteral("thread.suggestion")).isEmpty() &&
                config.sequences(QStringLiteral("notAnAction")).isEmpty(),
            "a refused id holds no keys");
    require(!config.shortcutBindings().contains(QStringLiteral("terminal.copy")) &&
                !config.shortcutBindings().contains(QStringLiteral("thread.suggestion")) &&
                !config.shortcutBindings().contains(QStringLiteral("notAnAction")),
            "a refused id is not a binding");
    // The previews toggle is the window's own action: a configured key is
    // honoured, and it has no key of its own.
    require(config.sequences(QStringLiteral("togglePreviews")) == QStringList{QStringLiteral("F8")},
            "a configured window action holds its configured keys");
    const QVariantList exported = config.shortcutActions();
    const auto previews =
        std::find_if(exported.cbegin(), exported.cend(), [](const QVariant& value) {
            return value.toMap().value(QStringLiteral("action")).toString() ==
                   QStringLiteral("togglePreviews");
        });
    require(previews != exported.cend(), "the previews toggle is in the registry");
    const QVariantMap row = previews->toMap();
    require(row.value(QStringLiteral("scope")).toString() == QStringLiteral("window") &&
                row.value(QStringLiteral("configurable")).toBool() &&
                row.value(QStringLiteral("defaults")).toStringList().isEmpty() &&
                row.value(QStringLiteral("active")).toStringList() ==
                    QStringList{QStringLiteral("F8")},
            "the previews toggle is a window action with no key of its own");
}
} // namespace

int main(int argc, char** argv) {
    // The app's own contract: Command is Meta and physical Control remains
    // Control, so the platform's standard keys resolve as they do there.
    QCoreApplication::setAttribute(Qt::AA_MacDontSwapCtrlAndMeta);
    QGuiApplication application(argc, argv);
    try {
        shortcut_registry_is_the_one_source();
        keys_page_rows_come_from_the_registry();
        rejected_ids_are_refused_and_diagnosed();
    } catch (const std::exception& error) {
        std::cerr << "shortcut_registry_test: " << error.what() << '\n';
        return 1;
    }
    std::cout << "shortcut_registry_test: all cases passed\n";
    return 0;
}
