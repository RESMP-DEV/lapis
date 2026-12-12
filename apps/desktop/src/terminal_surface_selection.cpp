// The terminal surface's pointer work: hover and link highlighting, mouse
// selection with its copy, and wheel scrolling through kept history. Split
// from terminal_surface.cpp, which keeps the frame, input and composer paths.
#include "terminal_surface.hpp"

#include "interaction_recorder.hpp"
#include "terminal_links.hpp"
#include "terminal_surface_internal.hpp"
#include "workspace.hpp"

#include <QClipboard>
#include <QDebug>
#include <QDesktopServices>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHoverEvent>
#include <QKeySequence>
#include <QMouseEvent>
#include <QStringList>
#include <QSysInfo>
#include <QUrl>
#include <QWheelEvent>

namespace lapis::desktop {
namespace {
using surface::kLinkKey;
using surface::kLinkModifier;
using surface::modifier_key;
using surface::ordered;
using surface::surface_layout;
using surface::valid_file_url_path;
} // namespace

void TerminalSurface::hoverMoveEvent(QHoverEvent* event) {
    // Qt Quick repeats hover events while the scene changes under a resting
    // pointer; only a pointer that moved means someone is at this Mac.
    if (event->globalPosition() != last_hover_) {
        last_hover_ = event->globalPosition();
        claimSize();
    }
    updateLink(event->position(), event->modifiers());
    event->ignore();
}
void TerminalSurface::hoverLeaveEvent(QHoverEvent* event) {
    clearLink();
    event->ignore();
}
void TerminalSurface::keyReleaseEvent(QKeyEvent* event) {
    if (event->key() == kLinkKey)
        clearLink();
    QQuickItem::keyReleaseEvent(event);
}
// While Command is held, the link or existing path under the pointer is
// underlined and the pointer becomes a hand; Command-click opens it.
void TerminalSurface::updateLink(QPointF position, Qt::KeyboardModifiers modifiers) {
    hover_position_ = position;
    if (!interactive_ || !document_ || !modifiers.testFlag(kLinkModifier) || !contains(position)) {
        clearLink();
        return;
    }
    const auto cell = cellAt(position);
    auto link = terminal_link_at(document_->snapshot(), cell.x(), cell.y());
    const auto target = link ? linkTarget(*link) : QString();
    if (!link || target.isEmpty()) {
        clearLink();
        return;
    }
    if (hovered_link_ && hovered_link_->cells == link->cells && hovered_target_ == target)
        return;
    hovered_link_ = std::move(link);
    hovered_target_ = target;
    setCursor(Qt::PointingHandCursor);
    publishFrame(false);
    emit hoveredLinkChanged();
}
void TerminalSurface::clearLink() {
    if (!hovered_link_)
        return;
    hovered_link_.reset();
    hovered_target_.clear();
    unsetCursor();
    publishFrame(false);
    emit hoveredLinkChanged();
}
// A web link, or a written path as an existing file or folder here; an
// agent over ssh prints paths on another machine, so only its links open.
QString TerminalSurface::linkTarget(const TerminalLink& link) const {
    if (link.kind == TerminalLink::Kind::url) {
        const QUrl url(link.text, QUrl::StrictMode);
        return url.isValid() && !url.host().isEmpty() &&
                       (url.scheme() == QLatin1String("https") ||
                        url.scheme() == QLatin1String("http"))
                   ? link.text
                   : QString();
    }
    const auto folder = document_ ? document_->linkFolder() : QString();
    if (folder.isEmpty())
        return {}; // Paths printed by a remote agent do not identify local files.
    if (link.text.startsWith(QLatin1String("file:"), Qt::CaseInsensitive)) {
        const QUrl uri(link.text, QUrl::StrictMode);
        const auto host = uri.host();
        if (!uri.isValid() || !uri.isLocalFile() || !valid_file_url_path(uri) ||
            (!host.isEmpty() &&
             host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) != 0 &&
             host.compare(QSysInfo::machineHostName(), Qt::CaseInsensitive) != 0))
            return {};
        return resolve_terminal_path(uri.path(QUrl::FullyDecoded), folder);
    }
    return resolve_terminal_path(link.text, folder);
}
void TerminalSurface::mousePressEvent(QMouseEvent* event) {
    if (!interactive_) {
        event->ignore();
        return;
    }
    forceActiveFocus(Qt::MouseFocusReason);
    if (event->button() == Qt::LeftButton && event->modifiers() == kLinkModifier && document_) {
        // Command-click (Control-click elsewhere) opens what it is on as a
        // double-click in the Finder would: a web link in the browser, an
        // image in Preview, a folder in the Finder. An app or a program is
        // shown in its folder rather than run.
        const auto cell = cellAt(event->position());
        const auto link = terminal_link_at(document_->snapshot(), cell.x(), cell.y());
        const auto target = link ? linkTarget(*link) : QString();
        if (link && !target.isEmpty()) {
            QUrl url(target);
            if (link->kind == TerminalLink::Kind::path) {
                const QFileInfo info(target);
                const bool runs = info.isBundle() || (info.isFile() && info.isExecutable());
                url = QUrl::fromLocalFile(runs ? info.absolutePath() : target);
            }
            if (QDesktopServices::openUrl(url))
                emit linkOpened(target);
            else
                qWarning() << "Could not open terminal link:" << url;
        }
        event->accept();
        return;
    }
    if (event->button() == Qt::LeftButton) {
        clearSelection();
        press_cell_ = cellAt(event->position());
        selecting_ = true;
    }
    event->accept();
}
void TerminalSurface::mouseMoveEvent(QMouseEvent* event) {
    if (!interactive_ || !selecting_) {
        event->ignore();
        return;
    }
    const auto cell = cellAt(event->position());
    if (selection_anchor_ || cell != press_cell_)
        setSelection(press_cell_, cell);
    event->accept();
}
// As in a terminal's copy-on-select: the text a drag selected is on the
// clipboard when the button comes up, and a double-clicked word too.
void TerminalSurface::mouseReleaseEvent(QMouseEvent* event) {
    if (event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    if (selecting_ && !selection_text_.isEmpty()) {
        QGuiApplication::clipboard()->setText(selection_text_);
        interaction::copy(this, selection_text_, "select");
    }
    selecting_ = false;
    event->accept();
}
// Double-click selects the run of non-blank cells under the pointer.
void TerminalSurface::mouseDoubleClickEvent(QMouseEvent* event) {
    const auto grid = cellGrid();
    if (!interactive_ || !grid || event->button() != Qt::LeftButton) {
        event->ignore();
        return;
    }
    selecting_ = false;
    const auto cell = cellAt(event->position());
    const auto& snapshot = document_->snapshot();
    const auto blank = [&](int column) {
        const auto index =
            static_cast<std::size_t>(cell.y()) * static_cast<std::size_t>(grid->columns) +
            static_cast<std::size_t>(column);
        if (snapshot.cells[index].kind == session::CellKind::wide_tail)
            return false;
        const auto text = snapshot.text(index);
        return text.empty() || text == U" ";
    };
    if (!blank(cell.x())) {
        int first = cell.x();
        int last = cell.x();
        while (first > 0 && !blank(first - 1))
            --first;
        while (last + 1 < grid->columns && !blank(last + 1))
            ++last;
        setSelection({first, cell.y()}, {last, cell.y()});
        if (!selection_text_.isEmpty()) {
            QGuiApplication::clipboard()->setText(selection_text_);
            interaction::copy(this, selection_text_, "double-click");
        }
    }
    event->accept();
}
void TerminalSurface::wheelEvent(QWheelEvent* event) {
    if (!interactive_ || !document_) {
        event->ignore();
        return;
    }
    event->accept();
    const bool program = document_->snapshot().alternate_screen && !document_->historyActive();
    if (program != wheel_program_) {
        wheel_remainder_ = 0;
        pixel_remainder_ = 0;
        wheel_program_ = program;
    }
    const auto grid = cellGrid();
    // macOS also synthesizes pixel deltas for a coarse mouse wheel, so the
    // device type—not pixelDelta alone—distinguishes a per-pixel trackpad.
    const bool sliding = event->deviceType() == QInputDevice::DeviceType::TouchPad &&
                         !event->pixelDelta().isNull() && grid && grid->height > 0;
    if (program) {
        // A program reading the mouse gets a wheel event per row a trackpad
        // moved, as in other terminals: agents such as Claude Code move one
        // row per event, so a step per 120 of angle lagged far behind the
        // fingers. A wheel's notch, or arrow-key scrolling, stays one step.
        int steps = 0;
        if (sliding && document_->snapshot().accepts_wheel) {
            pixel_remainder_ += event->pixelDelta().y();
            steps = static_cast<int>(pixel_remainder_ / grid->height);
            pixel_remainder_ -= steps * grid->height;
        } else {
            wheel_remainder_ += event->angleDelta().y();
            steps = wheel_remainder_ / 120;
            wheel_remainder_ -= steps * 120;
        }
        interaction::wheel_outcome(QStringLiteral("program"), steps);
        if (steps != 0)
            scrollProgram(steps, cellAt(event->position()));
        return;
    }
    // Kept history scrolls a wheel's notch three rows. A trackpad moves it by
    // pixels: whole rows move the page and the rest of a row slides it, so
    // the text follows the fingers. Positive is back.
    int rows = 0;
    if (sliding) {
        pixel_remainder_ += event->pixelDelta().y();
        rows = static_cast<int>(std::floor(pixel_remainder_ / grid->height));
        pixel_remainder_ -= rows * grid->height;
    } else {
        wheel_remainder_ += event->angleDelta().y();
        rows = wheel_remainder_ / 40;
        wheel_remainder_ -= rows * 40;
    }
    interaction::wheel_outcome(QStringLiteral("history"), rows);
    if (rows != 0)
        document_->scrollHistory(rows);
    // A forward sub-row at the live screen borrows a row the viewport never
    // takes. Drop that borrowed fraction instead of charging the next gesture.
    if (rows < 0 && !document_->historyActive())
        pixel_remainder_ = 0;
    if (sliding && document_->historyActive())
        publishFrame(false);
}
// Typing returns a scrolled-back program to its bottom before the key, first
// on the same ordered connection. The setting only governs typing; the wheel
// itself always reaches the program.
void TerminalSurface::returnProgramToBottom() {
    if (scroll_to_bottom_on_typing_ && document_)
        document_->returnProgramToBottom();
}
// Full-screen programs scroll themselves: the service sends the wheel as the
// program asked (mouse wheel events when it reports the mouse, as Claude
// Code's full-screen mode does, else arrow keys). A service from before wheel
// input gets arrow keys from here. Positive steps scroll back.
void TerminalSurface::scrollProgram(int steps, QPoint cell) {
    if (!acceptsTerminalInput())
        return;
    if (document_->snapshot().accepts_wheel) {
        static_cast<void>(document_->sendWheel(steps, cell.x(), cell.y()));
        return;
    }
    static_cast<void>(document_->sendKeyScroll(steps));
}
std::optional<TerminalSurface::CellGrid> TerminalSurface::cellGrid() const {
    if (!document_)
        return std::nullopt;
    const auto& snapshot = document_->snapshot();
    const auto size = snapshot.size;
    if (size.columns == 0 || size.rows == 0 || width() <= 0 || height() <= 0)
        return std::nullopt;
    const QFontMetricsF metrics(cellFont());
    const qreal cell_width = metrics.horizontalAdvance(QLatin1Char('M'));
    const qreal row_height = metrics.height() + 3;
    const auto layout =
        surface_layout(snapshot, layoutViewport(), minimum_scale_, QSizeF(cell_width, row_height));
    // A screen slid down part of a row starts that much above its first row.
    const qreal first_row = layout.first_row - historySlide() / (row_height * layout.scale);
    return CellGrid{cell_width * layout.scale,
                    row_height * layout.scale,
                    snapshot.size.columns,
                    snapshot.size.rows,
                    first_row,
                    layout.scale};
}
qreal TerminalSurface::historySlide() const {
    if (!document_ || wheel_program_ || pixel_remainder_ <= 0 || !document_->historyActive())
        return 0;
    if (!document_->historyRowAbove())
        return 0;
    return document_->snapshot().history.viewport_offset > 0 ? pixel_remainder_ : 0;
}
QPoint TerminalSurface::cellAt(QPointF position) const {
    const auto grid = cellGrid();
    if (!grid)
        return {};
    return {std::clamp(static_cast<int>(position.x() / grid->width), 0, grid->columns - 1),
            std::clamp(static_cast<int>(position.y() / grid->height + grid->first_row), 0,
                       grid->rows - 1)};
}
QRectF TerminalSurface::cellRect(int column, int row) const {
    const auto grid = cellGrid();
    if (!grid)
        return {};
    return {column * grid->width, (row - grid->first_row) * grid->height, grid->width,
            grid->height};
}
QString TerminalSurface::textBetween(QPoint start, QPoint end) const {
    const auto grid = cellGrid();
    if (!grid)
        return {};
    const auto& snapshot = document_->snapshot();
    const auto [from, to] = ordered(start, end);
    QStringList lines;
    for (int row = from.y(); row <= to.y() && row < grid->rows; ++row) {
        const int first = row == from.y() ? from.x() : 0;
        const int last = std::min(row == to.y() ? to.x() : grid->columns - 1, grid->columns - 1);
        QString line;
        for (int column = first; column <= last; ++column) {
            const auto index =
                static_cast<std::size_t>(row) * static_cast<std::size_t>(grid->columns) +
                static_cast<std::size_t>(column);
            const auto kind = snapshot.cells[index].kind;
            if (kind == session::CellKind::wide_tail || kind == session::CellKind::wrap_spacer)
                continue;
            const auto text = snapshot.text(index);
            line += text.empty()
                        ? QStringLiteral(" ")
                        : QString::fromUcs4(text.data(), static_cast<qsizetype>(text.size()));
        }
        // Trailing blanks are the rest of the row, not copied text.
        while (line.endsWith(QLatin1Char(' ')))
            line.chop(1);
        lines.append(line);
    }
    return lines.join(QLatin1Char('\n'));
}
void TerminalSurface::setSelection(QPoint anchor, QPoint head) {
    selection_anchor_ = anchor;
    selection_head_ = head;
    selection_text_ = textBetween(anchor, head);
    emit selectionChanged();
    publishFrame(false);
}
void TerminalSurface::clearSelection() {
    if (!selection_anchor_ && selection_text_.isEmpty())
        return;
    selection_anchor_.reset();
    selection_head_.reset();
    selection_text_.clear();
    emit selectionChanged();
    publishFrame(false);
}
// Typing while reading history returns to the live screen and is delivered
// there, as in other terminals. Modifiers and Command shortcuts other than
// paste do not.
void TerminalSurface::resumeLiveForTyping(const QKeyEvent& event) {
    if (!interactive_ || !document_ || !document_->historyActive() || modifier_key(event.key()))
        return;
    if ((event.modifiers() & Qt::MetaModifier) == 0 || event.matches(QKeySequence::Paste)) {
        interaction::key_outcome({}, {{QStringLiteral("returnedLive"), true}});
        pixel_remainder_ = 0;
        document_->returnToLive();
    }
}
// Command-C on macOS; Control-Shift-C elsewhere, where Control-C belongs to
// the terminal. Either copies the selection, and never reaches the agent.
bool TerminalSurface::copySelection(const QKeyEvent& event) {
    const auto modifiers = event.modifiers() & ~Qt::KeypadModifier;
#ifdef Q_OS_MACOS
    const bool copy = event.key() == Qt::Key_C && modifiers == Qt::MetaModifier;
#else
    const bool copy =
        event.key() == Qt::Key_C && modifiers == (Qt::ControlModifier | Qt::ShiftModifier);
#endif
    if (!copy)
        return false;
    if (!selection_text_.isEmpty()) {
        QGuiApplication::clipboard()->setText(selection_text_);
        interaction::copy(this, selection_text_, "key");
    }
    return true;
}

} // namespace lapis::desktop
