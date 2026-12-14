#include "shortcut_registry.hpp"

#include "config.hpp"

#include <QCoreApplication>
#include <QGuiApplication>
#include <QKeySequence>
#include <QString>
#include <QStringList>

namespace lapis::desktop {
namespace {

// The terminal pastes when the key event matches the platform's standard
// paste key, so the Keys page shows that chord rather than one spelled out
// here. A process with no window (a unit test) cannot ask the platform for
// it, so the app's own contract answers: Command is Meta on the Mac,
// Control elsewhere.
[[nodiscard]] QString standard_paste_sequence() {
    if (qobject_cast<QGuiApplication*>(QCoreApplication::instance()) != nullptr) {
        const QKeySequence sequence{QKeySequence::Paste};
        if (sequence.count() > 0)
            return sequence.toString();
    }
#ifdef Q_OS_MACOS
    return QStringLiteral("Meta+V");
#else
    return QStringLiteral("Ctrl+V");
#endif
}

// The registry: every action's name, label, scope and default keys. The
// window's own actions come first, then the terminal's and the thread's
// fixed keys. A shortcut is written down here and nowhere else.
[[nodiscard]] std::vector<ShortcutAction> build_shortcut_registry() {
#ifdef Q_OS_MACOS
    const QString modifier = QStringLiteral("Meta+");
    // The terminal's own chords: Command on the Mac, Control elsewhere.
    // Copy on the Mac is Command-C; elsewhere Control belongs to the
    // program, so the copy chord is Control-Shift-C.
    const QString terminal_copy = QStringLiteral("Meta+C");
    const QString terminal_link = QStringLiteral("Meta+");
    // Command-Backspace and Command-Delete delete to the line's ends.
    const QStringList terminal_delete_to_start{QStringLiteral("Meta+Backspace")};
    const QStringList terminal_delete_to_end{QStringLiteral("Meta+Delete")};
#else
    const QString modifier = QStringLiteral("Ctrl+Shift+");
    const QString terminal_copy = QStringLiteral("Ctrl+Shift+C");
    const QString terminal_link = QStringLiteral("Ctrl+");
    // Without a Command key there is no chord that deletes to the line's
    // ends, as in the terminal itself.
    const QStringList terminal_delete_to_start;
    const QStringList terminal_delete_to_end;
#endif
    // The terminal's own paste chord: the platform's standard paste key,
    // which is the one the terminal surface matches.
    const QStringList terminal_paste{standard_paste_sequence()};
    std::vector<ShortcutAction> registry;
    const auto add = [&registry](ShortcutScope scope, ShortcutAction entry) {
        entry.scope = scope;
        registry.push_back(std::move(entry));
    };
    const auto window = [&add](ShortcutAction entry) {
        add(ShortcutScope::Window, std::move(entry));
    };
#ifdef Q_OS_MACOS
    const QStringList reopen_agent{QStringLiteral("Meta+Shift+T")};
    const QStringList close_agent{QStringLiteral("Meta+W")};
    const QStringList close_window{QStringLiteral("Meta+Shift+W")};
    const QStringList minimize_window{QStringLiteral("Meta+M")};
    // The side terminal: Command-` (and Control-`, as in VS Code) shows or
    // hides it, Command-~ picks its machine.
    const QStringList toggle_terminal{QStringLiteral("Meta+`"), QStringLiteral("Ctrl+`")};
    const QStringList choose_terminal{QStringLiteral("Meta+Shift+`"), QStringLiteral("Meta+~")};
    // Command-[ and ] walk the category rail up and down, beside
    // Command-Shift-[ and ] for the agents across; Command-Shift-J/K do the
    // same from the home row, as in vi.
    const QStringList next_category{QStringLiteral("Meta+]"), QStringLiteral("Meta+Alt+Right"),
                                    QStringLiteral("Meta+Shift+Down"),
                                    QStringLiteral("Meta+Shift+J")};
    const QStringList previous_category{QStringLiteral("Meta+["), QStringLiteral("Meta+Alt+Left"),
                                        QStringLiteral("Meta+Shift+Up"),
                                        QStringLiteral("Meta+Shift+K")};
    const QStringList next_window{QStringLiteral("Meta+Shift+]")};
    const QStringList previous_window{QStringLiteral("Meta+Shift+[")};
    const QStringList open_commands{QStringLiteral("Meta+Shift+P")};
    // What the Commands palette alone reached. Command-Shift-V is the thread
    // or the terminal for the agent in front, Command-Shift-A its requests,
    // Command-Shift-R a reload of it; Command-Option widens the reload to the
    // category and to every agent, and names D for dark or light and T for
    // the tools pane.
    const QStringList toggle_visual{QStringLiteral("Meta+Shift+V")};
    const QStringList review_requests{QStringLiteral("Meta+Shift+A")};
    const QStringList reload_agent{QStringLiteral("Meta+Shift+R")};
    const QStringList reload_category{QStringLiteral("Meta+Alt+R")};
    const QStringList reload_every_agent{QStringLiteral("Meta+Alt+Shift+R")};
    const QStringList toggle_appearance{QStringLiteral("Meta+Alt+D")};
    const QStringList open_tools{QStringLiteral("Meta+Alt+T")};
#else
    const QStringList reopen_agent{QStringLiteral("Ctrl+Alt+Shift+T")};
    const QStringList close_agent{modifier + QStringLiteral("W")};
    // Without a dock to bring a closed window back, closing it and
    // minimizing it stay unbound.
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
    // Without a Command key these chords are the terminal's or the program's:
    // the Commands palette reaches them, and a config may name one.
    const QStringList toggle_visual;
    const QStringList review_requests;
    const QStringList reload_agent;
    const QStringList reload_category;
    const QStringList reload_every_agent;
    const QStringList toggle_appearance;
    const QStringList open_tools;
#endif
    // As in a browser, Command-W closes what is in front (the side
    // terminal's panel, else the focused agent) and Command-Shift-W closes
    // the window; Command-M minimizes. Command-T opens an agent and
    // Command-N a category.
    window({QStringLiteral("newAgent"),
            QStringLiteral("New agent"),
            ShortcutScope::Window,
            {modifier + QStringLiteral("T")}});
    window({QStringLiteral("newCategory"),
            QStringLiteral("New category"),
            ShortcutScope::Window,
            {modifier + QStringLiteral("N")}});
    window({QStringLiteral("reopenAgent"), QStringLiteral("Reopen the last closed agent"),
            ShortcutScope::Window, reopen_agent});
    window({QStringLiteral("closeAgent"), QStringLiteral("Close the agent in front"),
            ShortcutScope::Window, close_agent});
    // A past Claude or Codex conversation, as a new agent.
    window({QStringLiteral("resumeConversation"),
            QStringLiteral("Resume a past conversation"),
            ShortcutScope::Window,
            {modifier + QStringLiteral("O")}});
    for (int number = 1; number <= 9; ++number) {
        window({QStringLiteral("category%1").arg(number),
                QStringLiteral("Go to category %1").arg(number),
                ShortcutScope::Window,
                {modifier + QString::number(number)}});
    }
    window({QStringLiteral("nextCategory"), QStringLiteral("Next category"), ShortcutScope::Window,
            next_category});
    window({QStringLiteral("previousCategory"), QStringLiteral("Previous category"),
            ShortcutScope::Window, previous_category});
    window({QStringLiteral("nextWindow"), QStringLiteral("Next agent"), ShortcutScope::Window,
            next_window});
    window({QStringLiteral("previousWindow"), QStringLiteral("Previous agent"),
            ShortcutScope::Window, previous_window});
    // The stage.
    window({QStringLiteral("toggleTerminal"), QStringLiteral("Show or hide the side terminal"),
            ShortcutScope::Window, toggle_terminal});
    window({QStringLiteral("chooseTerminal"), QStringLiteral("Choose the side terminal's machine"),
            ShortcutScope::Window, choose_terminal});
    window({QStringLiteral("toggleSidebar"),
            QStringLiteral("Show or hide the sidebar"),
            ShortcutScope::Window,
            {modifier + QStringLiteral("B")}});
    // The strip of live previews under the stage. It has no key of its own,
    // but a config may name one, and the window binds it when it does.
    window({QStringLiteral("togglePreviews"),
            QStringLiteral("Show or hide the agent previews"),
            ShortcutScope::Window,
            {}});
    // The agent in front, and what it needs.
    window({QStringLiteral("toggleVisual"),
            QStringLiteral("Thread or terminal for the agent in front"), ShortcutScope::Window,
            toggle_visual});
    window({QStringLiteral("requests"), QStringLiteral("Review the agent's requests"),
            ShortcutScope::Window, review_requests});
    // A CLI rereads its settings only when it starts: these end and start
    // again the agent, its category, or every one, each resuming its conversation.
    window({QStringLiteral("reloadTab"), QStringLiteral("Reload the agent in front"),
            ShortcutScope::Window, reload_agent});
    window({QStringLiteral("reloadCategory"), QStringLiteral("Reload this category's agents"),
            ShortcutScope::Window, reload_category});
    window({QStringLiteral("reloadWindow"), QStringLiteral("Reload every agent"),
            ShortcutScope::Window, reload_every_agent});
    window({QStringLiteral("toggleAppearance"), QStringLiteral("Dark or light"),
            ShortcutScope::Window, toggle_appearance});
    window(
        {QStringLiteral("openTools"), QStringLiteral("Tools"), ShortcutScope::Window, open_tools});
    // Text size.
    window({QStringLiteral("textBigger"),
            QStringLiteral("Bigger text"),
            ShortcutScope::Window,
            {modifier + QStringLiteral("="), modifier + QStringLiteral("+")}});
    window({QStringLiteral("textSmaller"),
            QStringLiteral("Smaller text"),
            ShortcutScope::Window,
            {modifier + QStringLiteral("-")}});
    window({QStringLiteral("textReset"),
            QStringLiteral("Default text size"),
            ShortcutScope::Window,
            {modifier + QStringLiteral("0")}});
    // The window itself.
    window({QStringLiteral("openCommands"), QStringLiteral("Commands"), ShortcutScope::Window,
            open_commands});
    window({QStringLiteral("openSettings"), QStringLiteral("Settings"), ShortcutScope::Window,
            default_settings_shortcuts()});
    window({QStringLiteral("reloadConfig"),
            QStringLiteral("Reload the configuration"),
            ShortcutScope::Window,
            {modifier + QStringLiteral("R")}});
    window({QStringLiteral("minimizeWindow"), QStringLiteral("Minimize the window"),
            ShortcutScope::Window, minimize_window});
    window({QStringLiteral("closeWindow"), QStringLiteral("Close the window"),
            ShortcutScope::Window, close_window});
    // An older name for closing the window, kept for configurations that
    // still bind it. It has no key of its own.
    window({QStringLiteral("detachWindow"),
            QStringLiteral("Close the window (older name)"),
            ShortcutScope::Window,
            {}});
    window({QStringLiteral("quit"),
            QStringLiteral("Quit lapis"),
            ShortcutScope::Window,
            {modifier + QStringLiteral("Q")}});
    // The terminal's own keys. They belong to the program, not to the
    // window, and no config names them.
    add(ShortcutScope::Terminal, {QStringLiteral("terminal.copy"),
                                  QStringLiteral("Copy the selection"),
                                  ShortcutScope::Terminal,
                                  {terminal_copy}});
    add(ShortcutScope::Terminal, {QStringLiteral("terminal.paste"),
                                  QStringLiteral("Paste"),
                                  ShortcutScope::Terminal,
                                  {terminal_paste}});
    add(ShortcutScope::Terminal, {QStringLiteral("terminal.lineStart"),
                                  QStringLiteral("Go to the line's start"),
                                  ShortcutScope::Terminal,
                                  {QStringLiteral("Meta+Left")}});
    add(ShortcutScope::Terminal, {QStringLiteral("terminal.lineEnd"),
                                  QStringLiteral("Go to the line's end"),
                                  ShortcutScope::Terminal,
                                  {QStringLiteral("Meta+Right")}});
    add(ShortcutScope::Terminal,
        {QStringLiteral("terminal.deleteToStart"), QStringLiteral("Delete to the line's start"),
         ShortcutScope::Terminal, terminal_delete_to_start});
    add(ShortcutScope::Terminal,
        {QStringLiteral("terminal.deleteToEnd"), QStringLiteral("Delete to the line's end"),
         ShortcutScope::Terminal, terminal_delete_to_end});
    add(ShortcutScope::Terminal, {QStringLiteral("terminal.linkShow"),
                                  QStringLiteral("Show a link, file or folder"),
                                  ShortcutScope::Terminal,
                                  {terminal_link + QStringLiteral("hover")}});
    add(ShortcutScope::Terminal, {QStringLiteral("terminal.linkOpen"),
                                  QStringLiteral("Open a link, file or folder"),
                                  ShortcutScope::Terminal,
                                  {terminal_link + QStringLiteral("click")}});
    // The suggestion fill: Option-Tab puts the guess in the terminal's bar
    // where Tab flow is on and a suggestion is there to take.
    add(ShortcutScope::Terminal,
        {QStringLiteral("terminal.suggestionFill"),
         QStringLiteral("Fill the bar with the suggestion, when Tab flow is on and one is offered"),
         ShortcutScope::Terminal,
         {QStringLiteral("Alt+Tab")}});
    // The thread's own keys: the bar's, and the line editing in it. The
    // shells' emacs keys do the same as the Mac ones and are listed beside
    // them.
    add(ShortcutScope::Thread, {QStringLiteral("thread.send"),
                                QStringLiteral("Send"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Return")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.sendNow"),
                                QStringLiteral("Send now"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Meta+Return")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.newLine"),
                                QStringLiteral("New line"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Shift+Return")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.stop"),
                                QStringLiteral("Stop the turn, or show the terminal"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Escape")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.suggestion"),
                                QStringLiteral("Take the suggestion, send it unchanged, or go "
                                               "to the next agent that needs you"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Tab")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.lineStart"),
                                QStringLiteral("Move to the line's start"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Meta+Left"), QStringLiteral("Ctrl+A")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.lineEnd"),
                                QStringLiteral("Move to the line's end"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Meta+Right"), QStringLiteral("Ctrl+E")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.textStart"),
                                QStringLiteral("Move to the text's start"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Meta+Up")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.textEnd"),
                                QStringLiteral("Move to the text's end"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Meta+Down")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.wordBack"),
                                QStringLiteral("Back one word"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Alt+Left")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.wordForward"),
                                QStringLiteral("Forward one word"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Alt+Right")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.deleteToStart"),
                                QStringLiteral("Delete back to the line's start"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Meta+Backspace"), QStringLiteral("Ctrl+U")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.deleteToEnd"),
                                QStringLiteral("Delete forward to the line's end"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Meta+Delete"), QStringLiteral("Ctrl+K")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.deleteWordBack"),
                                QStringLiteral("Delete back one word"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Alt+Backspace"), QStringLiteral("Ctrl+W")}});
    add(ShortcutScope::Thread, {QStringLiteral("thread.deleteWordForward"),
                                QStringLiteral("Delete forward one word"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Alt+Delete")}});
#ifdef Q_OS_MACOS
    add(ShortcutScope::Thread, {QStringLiteral("thread.copy"),
                                QStringLiteral("Copy the selected text"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Meta+C")}});
#else
    add(ShortcutScope::Thread, {QStringLiteral("thread.copy"),
                                QStringLiteral("Copy the selected text"),
                                ShortcutScope::Thread,
                                {QStringLiteral("Ctrl+C")}});
#endif
    return registry;
}
} // namespace

const std::vector<ShortcutAction>& shortcut_registry() {
    static const std::vector<ShortcutAction> registry = build_shortcut_registry();
    return registry;
}

QString shortcut_scope_name(ShortcutScope scope) {
    switch (scope) {
    case ShortcutScope::Terminal:
        return QStringLiteral("terminal");
    case ShortcutScope::Thread:
        return QStringLiteral("thread");
    case ShortcutScope::Window:
        break;
    }
    return QStringLiteral("window");
}
} // namespace lapis::desktop
