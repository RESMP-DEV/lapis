// The config's navigation layout: where the sidebar sits. It lives in its
// own unit: config.cpp is at its line budget.
#include "config.hpp"

namespace lapis::desktop {

// Beside the stage ("left") or across the top of the window ("top"), saved
// so the choice survives a restart. A value that cannot be saved is rolled
// back, so the window matches the file.
bool Config::setSidebarPosition(const QString& position) {
    if (position != QLatin1String("left") && position != QLatin1String("top"))
        return false;
    if (sidebar_position_ == position)
        return true;
    const QString previous = sidebar_position_;
    sidebar_position_ = position;
    if (!save_without_tentative_change()) {
        sidebar_position_ = previous;
        emit changed();
        return false;
    }
    emit changed();
    return true;
}
} // namespace lapis::desktop
