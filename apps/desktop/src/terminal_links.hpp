#ifndef LAPIS_DESKTOP_TERMINAL_LINKS_HPP
#define LAPIS_DESKTOP_TERMINAL_LINKS_HPP
// The terminal's link helpers and the snapshot text they read: what a cell
// opens, and one screen row as text. Kept apart from the surface so a
// translation unit that only needs a link or a row does not pull in the Qt
// Quick item, the scene graph and the workspace.
#include <lapis/session/terminal.hpp>

#include <QByteArray>
#include <QList>
#include <QString>
#include <cstdint>
#include <optional>
#include <vector>

class QKeyEvent;

namespace lapis::desktop {

// Legacy printable-key encoding; native text/IME remains Unicode.
[[nodiscard]] QByteArray terminal_text_key(const QKeyEvent& event);
// The http(s) URL covering a screen cell, following rows it wraps onto; empty
// when the cell is not part of one.
[[nodiscard]] QString terminal_url_at(const session::TerminalSnapshot& snapshot, int column,
                                      int row);
// A run of cells within one screen row.
struct TerminalMatch {
    int row{};
    int first_column{};
    int last_column{};
    bool operator==(const TerminalMatch&) const = default;
};
// What a cell is part of that Command-click opens: an OSC 8 destination, a
// visible http(s)/www link, or text
// that may name a file or folder (checked with resolve_terminal_path), with
// the cells it covers on each row it wraps over.
struct TerminalLink {
    enum class Kind : std::uint8_t { url, path };
    Kind kind{Kind::url};
    QString text; // the URL, or the path as written without its :line
    int line{};   // a path's line (file.cpp:12 or file.cpp:12:3), else 0
    std::vector<TerminalMatch> cells;
};
[[nodiscard]] std::optional<TerminalLink>
terminal_link_at(const session::TerminalSnapshot& snapshot, int column, int row);
// A path as written, as an existing file or folder on this Mac: absolute,
// under ~, or relative to `folder` (none when `folder` is empty); else empty.
[[nodiscard]] QString resolve_terminal_path(const QString& written, const QString& folder);

// One screen row as text, with the column where each character starts.
struct RowText {
    QString text;
    QList<int> columns;
};
[[nodiscard]] RowText row_text(const session::TerminalSnapshot& snapshot, int row,
                               bool typed = false);

} // namespace lapis::desktop
#endif // LAPIS_DESKTOP_TERMINAL_LINKS_HPP
