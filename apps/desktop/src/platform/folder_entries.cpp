#include "folder_entries.hpp"

#include <QFile>
#include <QScopeGuard>

#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>

namespace lapis::desktop::platform {
namespace {
// Between two of these, a spent budget or a shutdown goes unnoticed; reading
// one entry costs a few microseconds.
constexpr int kEntriesBetweenChecks = 64;

// Whether `name` below `parent` is a folder, for a disk that does not say in
// the entry itself. A link is not followed.
bool is_folder(const QByteArray& parent, const char* name) {
    struct stat status{};
    const auto path = parent + '/' + name;
    return ::lstat(path.constData(), &status) == 0 && S_ISDIR(status.st_mode);
}
} // namespace

FolderEntries folder_entries(const QString& path, const std::function<bool()>& stop) {
    FolderEntries found;
    const auto parent = QFile::encodeName(path);
    DIR* const directory = ::opendir(parent.constData());
    if (directory == nullptr)
        return found;
    const auto close = qScopeGuard([directory] { ::closedir(directory); });
    int seen = 0;
    // Each stream is read by one thread only, which is what readdir asks.
    // NOLINTNEXTLINE(concurrency-mt-unsafe)
    while (const dirent* entry = ::readdir(directory)) {
        if (++seen % kEntriesBetweenChecks == 0 && stop()) {
            found.complete = false;
            break;
        }
        const char* name = entry->d_name;
        if (name[0] == '.' && (name[1] == '\0' || (name[1] == '.' && name[2] == '\0')))
            continue;
        // The entry's own type says folder or link; some disks leave it
        // unsaid, and then the folder itself is asked.
        if (entry->d_type == DT_DIR || (entry->d_type == DT_UNKNOWN && is_folder(parent, name)))
            found.names.append(QFile::decodeName(name));
    }
    return found;
}
} // namespace lapis::desktop::platform
