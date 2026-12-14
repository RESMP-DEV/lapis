#ifndef LAPIS_DESKTOP_ENTRY_HPP
#define LAPIS_DESKTOP_ENTRY_HPP
#include <QCommandLineParser>
#include <QString>
#include <QStringList>

#include <optional>

namespace lapis::desktop {
class AppWindow;
class Workspace;
class WorkspaceControl;
struct WorkspaceOptions;

// The outside-in entry: `lapis` typed in another terminal. A plain `lapis`
// brings the running window forward; `lapis FOLDER` also shows the agent open
// in that folder, or starts one there as the new-agent form starts one with
// nothing chosen. The lapis that already runs does it; when none does, the one
// typed opens the window and does it itself.
struct Entry {
    // False for every other kind of launch: an explicit agent, a socket, a
    // preview, a capture, or a run without a window.
    bool plain{};
    QString directory; // absolute; empty when no folder was named
};

// `typed` is the command line as it was given, the program's name first.
// The positional arguments that are a program and its words: those after `--`
// always, and those before it with an agent mode or a qualification. Without
// either, a word before `--` is the folder to open, never a program.
[[nodiscard]] QStringList launch_words(const QCommandLineParser& parser, const QStringList& typed);
// What this command line asks for. Returns the exit code when the process is
// to end here, with the reason printed: a folder named that cannot be opened,
// or named with an option that changes what lapis starts.
[[nodiscard]] std::optional<int> read_entry(const QCommandLineParser& parser,
                                            const QStringList& typed, Entry& entry);
// Asks the lapis holding the workspace of `options`' registry. Returns the exit
// code when this process is done: the window took the request, refused it and
// its reason is printed here, or stayed connected without an answer for
// `patience_ms` (ten seconds, as a terminal's lapis waits). None when this
// process is to open the window itself: nothing runs, only the windowless host
// does, or the connection ended without an answer.
[[nodiscard]] std::optional<int> hand_to_owner(const WorkspaceOptions& options, const Entry& entry,
                                               int patience_ms = 10000);
// What the window does with such a request: shows the agent already open in
// `directory`, or starts one there. Its id, or empty with the reason in `error`.
[[nodiscard]] QString open_folder(Workspace& workspace, const QString& directory, QString* error);
// In the window just opened: the folder asked for is opened, and each later
// request from a terminal brings the window forward.
void finish_entry(WorkspaceControl* control, Workspace& workspace, AppWindow& view,
                  const Entry& entry);
} // namespace lapis::desktop
#endif // LAPIS_DESKTOP_ENTRY_HPP
