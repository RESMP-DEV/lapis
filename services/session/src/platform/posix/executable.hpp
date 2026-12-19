#ifndef LAPIS_SESSION_PLATFORM_POSIX_EXECUTABLE_HPP
#define LAPIS_SESSION_PLATFORM_POSIX_EXECUTABLE_HPP

#include <QString>

namespace lapis::session::posix {

// The file this process was started from, whatever argv[0] says: a shell may
// pass the word typed for a program it found on PATH, and a word resolved
// against the working folder names some other file. Empty when the file
// cannot be known.
[[nodiscard]] QString executable_path();

} // namespace lapis::session::posix

#endif
