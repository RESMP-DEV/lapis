// One registry of keyboard actions: the name lapis.json uses, a label, the
// scope that owns the keys, and the default keys. The window binds it, the
// Commands palette shows it, and the Settings page lists it, so a shortcut is
// written down once.
#ifndef LAPIS_DESKTOP_SHORTCUT_REGISTRY_HPP
#define LAPIS_DESKTOP_SHORTCUT_REGISTRY_HPP

#include <QString>
#include <QStringList>

#include <cstdint>
#include <vector>

namespace lapis::desktop {

// Where a shortcut lives: the window's own chords, the terminal surface's,
// or the thread (visual view)'s. The terminal's and the thread's keys belong
// to the program, not to the window, and cannot be configured: a config that
// names one is refused with a diagnostic, and only the window's own actions
// can be changed.
enum class ShortcutScope : std::uint8_t { Window, Terminal, Thread };

// One action's keyboard metadata.
struct ShortcutAction {
    QString action;
    QString label;
    ShortcutScope scope{ShortcutScope::Window};
    QStringList sequences;
};

// Every action's metadata: the window's own actions first, then the
// terminal's and the thread's fixed keys.
[[nodiscard]] const std::vector<ShortcutAction>& shortcut_registry();
// The scope's name, as the window and Settings speak it.
[[nodiscard]] QString shortcut_scope_name(ShortcutScope scope);

} // namespace lapis::desktop
#endif // LAPIS_DESKTOP_SHORTCUT_REGISTRY_HPP
