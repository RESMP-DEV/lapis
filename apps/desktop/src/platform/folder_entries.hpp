#ifndef LAPIS_DESKTOP_FOLDER_ENTRIES_HPP
#define LAPIS_DESKTOP_FOLDER_ENTRIES_HPP
#include <QStringList>
#include <functional>

namespace lapis::desktop::platform {
// What one directory holds.
struct FolderEntries {
    QStringList names;   // the folders directly below it, links excepted
    bool complete{true}; // false when `stop` ended the reading early
};
// The names of the folders directly below `path`, in the disk's order. The
// directory is read one entry at a time and `stop` is asked as it goes, so a
// spent budget or a shutdown is noticed at once rather than after the whole
// folder. A folder that cannot be read holds nothing.
[[nodiscard]] FolderEntries folder_entries(const QString& path, const std::function<bool()>& stop);
} // namespace lapis::desktop::platform
#endif // LAPIS_DESKTOP_FOLDER_ENTRIES_HPP
