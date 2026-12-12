#ifndef LAPIS_DESKTOP_TERMINAL_SURFACE_INTERNAL_HPP
#define LAPIS_DESKTOP_TERMINAL_SURFACE_INTERNAL_HPP

// Helpers the terminal surface's translation units share: a link target's
// path, the keys that only modify, selection endpoints in reading order, and
// the chord that opens a link. Internal to the desktop.

#include <lapis/session/terminal.hpp>

#include <QByteArray>
#include <QPoint>
#include <QSizeF>
#include <QString>
#include <QStringConverter>
#include <QStringDecoder>
#include <QUrl>
#include <Qt>
#include <algorithm>
#include <cmath>
#include <utility>

namespace lapis::desktop::surface {

inline bool valid_file_url_path(const QUrl& url) {
    QStringDecoder decoder(QStringDecoder::Utf8, QStringConverter::Flag::Stateless);
    const QString decoded =
        decoder(QByteArray::fromPercentEncoding(url.path(QUrl::FullyEncoded).toUtf8()));
    return !decoder.hasError() && !decoded.contains(u'\0');
}

inline bool modifier_key(int key) {
    return key == Qt::Key_Shift || key == Qt::Key_Control || key == Qt::Key_Meta ||
           key == Qt::Key_Alt || key == Qt::Key_CapsLock;
}

// Selection endpoints in reading order.
inline std::pair<QPoint, QPoint> ordered(QPoint first, QPoint second) {
    const bool swap = first.y() > second.y() || (first.y() == second.y() && first.x() > second.x());
    return swap ? std::pair{second, first} : std::pair{first, second};
}

#ifdef Q_OS_MACOS
inline constexpr auto kLinkModifier = Qt::MetaModifier; // Command
inline constexpr auto kLinkKey = Qt::Key_Meta;
#else
inline constexpr auto kLinkModifier = Qt::ControlModifier;
inline constexpr auto kLinkKey = Qt::Key_Control;
#endif

// The scale a snapshot is drawn at, and the first row shown when that
// scale is held above what the viewport would fit.
struct SurfaceLayout {
    qreal scale{};
    qreal first_row{};
};
inline SurfaceLayout surface_layout(const session::TerminalSnapshot& snapshot, QSizeF viewport,
                                    qreal minimum_scale, QSizeF cell_size) {
    const qreal cell_width = cell_size.width();
    const qreal row_height = cell_size.height();
    qreal scale = std::min(viewport.width() / (snapshot.size.columns * cell_width),
                           viewport.height() / (snapshot.size.rows * row_height));
    qreal first_row = 0;
    if (minimum_scale > 0 && scale < minimum_scale) {
        scale = minimum_scale;
        const auto rows = static_cast<qreal>(snapshot.size.rows);
        const qreal visible_rows = viewport.height() / (row_height * scale);
        const qreal last_row = snapshot.cursor.visible && snapshot.cursor.in_viewport
                                   ? std::min(rows, static_cast<qreal>(snapshot.cursor.row) + 3)
                                   : rows;
        first_row = std::max(0.0, std::floor(last_row - visible_rows));
    }
    return {scale, first_row};
}

} // namespace lapis::desktop::surface

#endif
