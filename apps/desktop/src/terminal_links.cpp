#include "terminal_links.hpp"

#include <QDir>
#include <QFileInfo>
#include <QKeyEvent>
#include <QPoint>
#include <QRegularExpression>
#include <QStringConverter>
#include <QUrl>

#include <algorithm>
#include <optional>
#include <vector>

namespace lapis::desktop {
namespace {
// The rows a cell's line runs over, joined: a row that runs to the last column
// is treated as wrapping onto the next one, which is how agents print long
// links in a narrow terminal. Each unit of the text keeps its cell.
struct JoinedRows {
    QString text;
    std::vector<QPoint> cells; // (column, row) of each unit
    qsizetype target{-1};      // the unit of the asked-for cell
};
JoinedRows joined_rows(const session::TerminalSnapshot& snapshot, int column, int row) {
    JoinedRows joined;
    const auto fills = [](const RowText& line) { return !line.text.endsWith(QLatin1Char(' ')); };
    int first = row;
    while (first > 0 && fills(row_text(snapshot, first - 1)))
        --first;
    for (int current = first; current < snapshot.size.rows; ++current) {
        const auto line = row_text(snapshot, current);
        for (qsizetype unit = 0; unit < line.columns.size(); ++unit) {
            if (current == row && joined.target < 0 && line.columns[unit] == column)
                joined.target = joined.text.size() + unit;
            joined.cells.emplace_back(line.columns[unit], current);
        }
        joined.text += line.text;
        if (current >= row && !fills(line))
            break;
    }
    return joined;
}
// The cells a stretch of the joined text covers, row by row.
std::vector<TerminalMatch> covered(const JoinedRows& joined, qsizetype start, qsizetype length) {
    std::vector<TerminalMatch> cells;
    for (auto unit = start; unit < start + length; ++unit) {
        const auto cell = joined.cells[static_cast<std::size_t>(unit)];
        if (!cells.empty() && cells.back().row == cell.y())
            cells.back().last_column = std::max(cells.back().last_column, cell.x());
        else
            cells.push_back({cell.y(), cell.x(), cell.x()});
    }
    return cells;
}
// Where a written path ends: spaces, quotes, brackets and list punctuation, as
// in Claude Code's Update(docs/a.md) or a quoted '~/x'.
bool path_delimiter(QChar value) {
    return value.isSpace() || QStringLiteral("\"'`()[]{}<>|,;").contains(value);
}
bool printable_url_character(char32_t value) {
    return QChar::isPrint(value) && QChar::category(value) != QChar::Other_Format;
}
bool printable(const QString& text) {
    const auto codepoints = text.toUcs4();
    return std::all_of(codepoints.cbegin(), codepoints.cend(), printable_url_character);
}
std::vector<TerminalMatch> hyperlink_cells(const session::TerminalSnapshot& snapshot,
                                           const session::TerminalHyperlink& span) {
    std::vector<TerminalMatch> cells;
    for (std::size_t at = span.first_cell; at < span.first_cell + span.cell_count; ++at) {
        if (snapshot.cells[at].style.invisible ||
            snapshot.cells[at].kind == session::CellKind::wrap_spacer)
            continue;
        const int y = static_cast<int>(at / snapshot.size.columns);
        const int x = static_cast<int>(at % snapshot.size.columns);
        if (!cells.empty() && cells.back().row == y && cells.back().last_column + 1 == x)
            cells.back().last_column = x;
        else
            cells.push_back({y, x, x});
    }
    return cells;
}
std::optional<TerminalLink> explicit_link(const session::TerminalSnapshot& snapshot,
                                          const session::TerminalHyperlink& span,
                                          std::size_t index) {
    if (span.first_cell >= snapshot.cells.size() ||
        span.cell_count > snapshot.cells.size() - span.first_cell ||
        snapshot.cells[index].style.invisible ||
        snapshot.cells[index].kind == session::CellKind::wrap_spacer)
        return std::nullopt;
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    const QString uri =
        decoder(QByteArrayView(span.uri.data(), static_cast<qsizetype>(span.uri.size())));
    const QUrl url(uri, QUrl::StrictMode);
    const bool web =
        url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http");
    if (decoder.hasError() || !printable(uri) || !url.isValid() || (!web && !url.isLocalFile()) ||
        (web && url.host().isEmpty()))
        return std::nullopt;
    return TerminalLink{web ? TerminalLink::Kind::url : TerminalLink::Kind::path, uri, 0,
                        hyperlink_cells(snapshot, span)};
}
std::optional<TerminalLink> visible_link(const JoinedRows& joined) {
    const auto target = joined.target;
    if (target < 0)
        return std::nullopt;
    static const QRegularExpression pattern(QStringLiteral(R"((?:https?://|www\.)[^\s<>"'`]+)"),
                                            QRegularExpression::CaseInsensitiveOption);
    for (auto matches = pattern.globalMatch(joined.text); matches.hasNext();) {
        const auto match = matches.next();
        auto url = match.captured();
        // Sentence punctuation and unbalanced closing brackets end the link.
        while (!url.isEmpty() && QStringLiteral(".,;:!?)]}").contains(url.back()) &&
               !(url.back() == QLatin1Char(')') &&
                 url.count(QLatin1Char('(')) > url.count(QLatin1Char(')')) - 1))
            url.chop(1);
        if (!printable(url))
            continue;
        if (target >= match.capturedStart() && target < match.capturedStart() + url.size())
            return TerminalLink{TerminalLink::Kind::url,
                                url.startsWith(QLatin1String("www."), Qt::CaseInsensitive)
                                    ? QStringLiteral("https://") + url
                                    : url,
                                0, covered(joined, match.capturedStart(), url.size())};
    }
    // Otherwise the word under the cell, which may name a file or folder.
    const auto& text = joined.text;
    if (path_delimiter(text[target]))
        return std::nullopt;
    auto start = target;
    auto end = target + 1;
    while (start > 0 && !path_delimiter(text[start - 1]))
        --start;
    while (end < text.size() && !path_delimiter(text[end]))
        ++end;
    // Sentence punctuation after a path is not part of it.
    while (end > start && QStringLiteral(".:!?").contains(text[end - 1]))
        --end;
    if (target >= end || end - start > 1024)
        return std::nullopt;
    auto word = text.mid(start, end - start);
    // file.cpp:12 or file.cpp:12:3 names a line of the file.
    int line = 0;
    static const QRegularExpression location(QStringLiteral(R"(^(.+?):(\d+)(?::\d+)?$)"));
    if (const auto found = location.match(word); found.hasMatch()) {
        word = found.captured(1);
        line = found.captured(2).toInt();
    }
    if (!printable(word))
        return std::nullopt;
    return TerminalLink{TerminalLink::Kind::path, word, line, covered(joined, start, end - start)};
}
} // namespace

RowText row_text(const session::TerminalSnapshot& snapshot, int row, bool typed) {
    RowText result;
    const int columns = snapshot.size.columns;
    for (int column = 0; column < columns; ++column) {
        const auto index = static_cast<std::size_t>(row) * static_cast<std::size_t>(columns) +
                           static_cast<std::size_t>(column);
        const auto kind = snapshot.cells[index].kind;
        if (kind == session::CellKind::wide_tail || kind == session::CellKind::wrap_spacer)
            continue;
        const auto text = snapshot.text(index);
        const auto& style = snapshot.cells[index].style;
        const auto value =
            text.empty() || style.invisible || (typed && style.faint)
                ? QStringLiteral(" ")
                : QString::fromUcs4(text.data(), static_cast<qsizetype>(text.size()));
        for (qsizetype unit = 0; unit < value.size(); ++unit)
            result.columns.append(column);
        result.text += value;
    }
    return result;
}

std::optional<TerminalLink> terminal_link_at(const session::TerminalSnapshot& snapshot, int column,
                                             int row) {
    if (row < 0 || row >= snapshot.size.rows || column < 0 || column >= snapshot.size.columns)
        return std::nullopt;
    const auto index =
        static_cast<std::size_t>(row) * snapshot.size.columns + static_cast<std::size_t>(column);
    // An explicit but unsupported OSC 8 destination must not open its label.
    for (const auto& span : snapshot.hyperlinks)
        if (index >= span.first_cell && index - span.first_cell < span.cell_count)
            return explicit_link(snapshot, span, index);
    return visible_link(joined_rows(snapshot, column, row));
}

QString terminal_url_at(const session::TerminalSnapshot& snapshot, int column, int row) {
    const auto link = terminal_link_at(snapshot, column, row);
    return link && link->kind == TerminalLink::Kind::url ? link->text : QString();
}

QString resolve_terminal_path(const QString& written, const QString& folder) {
    if (written.isEmpty())
        return {};
    QString path = written;
    if (path == QLatin1String("~") || path.startsWith(QLatin1String("~/")))
        path = QDir::homePath() + path.mid(1);
    else if (path.startsWith(QLatin1String("file://")))
        path = QUrl(path).toLocalFile();
    if (QDir::isRelativePath(path)) {
        if (folder.isEmpty())
            return {};
        path = QDir(folder).filePath(path);
    }
    const QFileInfo info(QDir::cleanPath(path));
    return info.exists() ? info.absoluteFilePath() : QString();
}

QByteArray terminal_text_key(const QKeyEvent& event) {
    const auto mods = event.modifiers();
    if (mods.testFlag(Qt::MetaModifier))
        return {};
    if (mods.testFlag(Qt::GroupSwitchModifier))
        return event.text().toUtf8();
    QByteArray text;
    if (mods.testFlag(Qt::ControlModifier)) {
        const int key = event.key();
        int control = -1;
        if (key >= Qt::Key_A && key <= Qt::Key_Underscore)
            control = static_cast<int>(static_cast<unsigned int>(key) & 0x1fU);
        else if (key == Qt::Key_Space || key == Qt::Key_At || key == Qt::Key_2)
            control = 0;
        else if (key == Qt::Key_6)
            control = 30;
        else if (key == Qt::Key_Minus || key == Qt::Key_Slash)
            control = 31;
        else if (key == Qt::Key_Question)
            control = 127;
        if (control >= 0)
            text.append(static_cast<char>(control));
    } else if (mods.testFlag(Qt::AltModifier) && event.key() >= Qt::Key_Space &&
               event.key() <= Qt::Key_AsciiTilde) {
        // Option's composed text (for example Option+B -> integral sign) is
        // replaced with the base letter for conventional terminal Meta keys.
        const bool lower = event.key() >= Qt::Key_A && event.key() <= Qt::Key_Z &&
                           !mods.testFlag(Qt::ShiftModifier);
        const int letter = event.key() + (lower ? 32 : 0);
        text.append(static_cast<char>(letter));
    } else
        text = event.text().toUtf8();
    if (mods.testFlag(Qt::AltModifier) && !text.isEmpty())
        text.prepend('\x1b');
    return text;
}

} // namespace lapis::desktop
