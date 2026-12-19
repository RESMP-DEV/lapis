#include "executable.hpp"

#include <QFile>
#include <QFileInfo>
#include <vector>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

namespace lapis::session::posix {
QString executable_path() {
#ifdef __APPLE__
    // The first call only says how long the path is.
    uint32_t size = 0;
    static_cast<void>(_NSGetExecutablePath(nullptr, &size));
    if (size == 0)
        return QString();
    std::vector<char> path(size + 1);
    if (_NSGetExecutablePath(path.data(), &size) != 0)
        return QString();
    // The path may name a link; the file it names is what was run.
    return QFileInfo(QFile::decodeName(path.data())).canonicalFilePath();
#else
    return QFileInfo(QFile::symLinkTarget(QStringLiteral("/proc/self/exe"))).canonicalFilePath();
#endif
}
} // namespace lapis::session::posix
