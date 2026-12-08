#include "terminal_surface_paint.hpp"

#include "cell_shapes.hpp"
#include "terminal_links.hpp"
#include "terminal_surface.hpp"

#include <QFontDatabase>
#include <QSGFlatColorMaterial>
#include <QSGGeometryNode>
#include <QSGTextNode>
#include <QTextCharFormat>
#include <QTextLayout>

#include <algorithm>
#include <cmath>
#include <utility>

namespace lapis::desktop {

QColor color(std::uint32_t rgb) { return QColor::fromRgb(rgb | 0xff000000U); }

// An empty family keeps the platform's fixed-width system font. Callers pass
// only families already resolved as installed and fixed-pitch on the GUI thread.
QFont terminal_font(const QString& family, int pixel_size) {
    QFont font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    if (!family.isEmpty())
        font.setFamily(family);
    font.setPixelSize(pixel_size);
    font.setStyleHint(QFont::Monospace);
    return font;
}

QFont styled_font(const QFont& font, const session::TerminalStyle& style) {
    QFont result = font;
    result.setBold(style.bold);
    result.setItalic(style.italic);
    return result;
}

namespace {

QString grapheme_text(const session::TerminalSnapshot& snapshot, std::size_t index) {
    const auto grapheme = snapshot.text(index);
    return grapheme.empty()
               ? QStringLiteral(" ")
               : QString::fromUcs4(grapheme.data(), static_cast<qsizetype>(grapheme.size()));
}

std::uint32_t effective_color(const session::TerminalSnapshot& snapshot,
                              const session::TerminalColor& value, bool background) {
    switch (value.kind) {
    case session::ColorKind::default_color:
        return background ? snapshot.background_rgb : snapshot.foreground_rgb;
    case session::ColorKind::indexed:
        if (value.value >= snapshot.palette.size())
            return background ? snapshot.background_rgb : snapshot.foreground_rgb;
        return snapshot.palette[value.value];
    case session::ColorKind::rgb:
        return value.value;
    }
    return background ? snapshot.background_rgb : snapshot.foreground_rgb;
}

QTextCharFormat text_format(const session::TerminalSnapshot& snapshot, std::size_t index) {
    const auto& cell = snapshot.cells[index];
    QTextCharFormat format;
    QColor foreground = color(snapshot.cell_foreground(index));
    if (cell.style.faint)
        foreground.setAlphaF(0.6F);
    if (cell.style.invisible)
        foreground.setAlpha(0);
    format.setForeground(foreground);
    format.setFontWeight(cell.style.bold ? QFont::Bold : QFont::Normal);
    format.setFontItalic(cell.style.italic);
    return format;
}

void add_rectangle(QSGNode& node, const QRectF& bounds, const QColor& value) {
    auto rectangle = std::make_unique<QSGSimpleRectNode>(bounds, value);
    node.appendChildNode(rectangle.release());
}

// A line of `width` through the points, as a triangle strip.
void add_stroke(QSGNode& node, const std::vector<QPointF>& stroke, qreal width,
                const QColor& value) {
    std::vector<QPointF> points;
    for (const auto& point : stroke)
        if (points.empty() ||
            std::hypot(point.x() - points.back().x(), point.y() - points.back().y()) > 0.01)
            points.push_back(point);
    if (points.size() < 2)
        return;
    auto geometry = std::make_unique<QSGGeometry>(QSGGeometry::defaultAttributes_Point2D(),
                                                  static_cast<int>(points.size() * 2));
    geometry->setDrawingMode(QSGGeometry::DrawTriangleStrip);
    auto* vertices = geometry->vertexDataAsPoint2D();
    for (std::size_t i = 0; i < points.size(); ++i) {
        const QPointF direction =
            points[std::min(i + 1, points.size() - 1)] - points[i > 0 ? i - 1 : 0];
        const qreal length = std::hypot(direction.x(), direction.y());
        const QPointF normal =
            length > 0 ? QPointF(-direction.y(), direction.x()) * (width / 2 / length) : QPointF();
        vertices[2 * i].set(static_cast<float>(points[i].x() + normal.x()),
                            static_cast<float>(points[i].y() + normal.y()));
        vertices[(2 * i) + 1].set(static_cast<float>(points[i].x() - normal.x()),
                                  static_cast<float>(points[i].y() - normal.y()));
    }
    auto stroke_node = std::make_unique<QSGGeometryNode>();
    stroke_node->setGeometry(geometry.release());
    stroke_node->setFlag(QSGNode::OwnsGeometry);
    auto material = std::make_unique<QSGFlatColorMaterial>();
    material->setColor(value);
    stroke_node->setMaterial(material.release());
    stroke_node->setFlag(QSGNode::OwnsMaterial);
    node.appendChildNode(stroke_node.release());
}

void add_shapes(QSGNode& node, const CellShapes& shapes, const QColor& value) {
    for (const auto& fill : shapes.fills) {
        QColor shade = value;
        shade.setAlphaF(static_cast<float>(value.alphaF() * fill.alpha));
        add_rectangle(node, fill.rect, shade);
    }
    add_stroke(node, shapes.stroke, shapes.width, value);
}

// The shapes for a cell's character when it is a block element or box
// drawing; empty for anything drawn from the font.
CellShapes shapes_for(const session::TerminalSnapshot& snapshot, std::size_t index,
                      const QRectF& bounds, qreal ratio) {
    const auto grapheme = snapshot.text(index);
    if (grapheme.size() != 1 || snapshot.cells[index].kind != session::CellKind::narrow)
        return {};
    return cell_shapes(grapheme.front(), bounds, ratio);
}

enum class Decoration : std::uint8_t { underline, strike, overline };

struct DecorationStyle {
    session::Underline line{session::Underline::none};
    QColor color;
    bool operator==(const DecorationStyle&) const = default;
};

DecorationStyle decoration_style(const session::TerminalSnapshot& snapshot, std::size_t index,
                                 Decoration decoration) {
    const auto& style = snapshot.cells[index].style;
    session::Underline line = session::Underline::none;
    switch (decoration) {
    case Decoration::underline:
        line = style.underline;
        break;
    case Decoration::strike:
        if (style.strikethrough)
            line = session::Underline::single;
        break;
    case Decoration::overline:
        if (style.overline)
            line = session::Underline::single;
        break;
    }
    QColor value = color(snapshot.cell_foreground(index));
    if (decoration == Decoration::underline &&
        style.underline_color.kind != session::ColorKind::default_color)
        value = color(effective_color(snapshot, style.underline_color, false));
    if (style.faint)
        value.setAlphaF(0.6F);
    if (style.invisible)
        line = session::Underline::none;
    return {line, value};
}

void draw_decoration(QSGNode& node, const QRectF& bounds, const DecorationStyle& style) {
    if (style.line == session::Underline::none)
        return;
    // Preserve the existing single-line fallback for curly underlines until a
    // proper wave primitive is qualified. Other patterns use cell-grid geometry.
    if (style.line == session::Underline::dotted || style.line == session::Underline::dashed) {
        const qreal dash = style.line == session::Underline::dotted ? 1 : 3;
        const auto count = static_cast<std::size_t>(std::ceil(bounds.width() / (dash + 2)));
        for (std::size_t i = 0; i < count; ++i) {
            const qreal x = bounds.left() + static_cast<qreal>(i) * (dash + 2);
            add_rectangle(
                node, QRectF(x, bounds.top(), std::min(dash, bounds.right() - x), bounds.height()),
                style.color);
        }
        return;
    }
    add_rectangle(node, bounds, style.color);
    if (style.line == session::Underline::double_line)
        add_rectangle(node, bounds.translated(0, bounds.height() + 1), style.color);
}

void add_decoration_spans(QSGNode& node, const session::TerminalSnapshot& snapshot, std::size_t row,
                          const RowGeometry& geometry, Decoration decoration, qreal y) {
    std::size_t start = 0;
    while (start < snapshot.size.columns) {
        const auto style =
            decoration_style(snapshot, row * snapshot.size.columns + start, decoration);
        std::size_t end = start + 1;
        while (end < snapshot.size.columns &&
               decoration_style(snapshot, row * snapshot.size.columns + end, decoration) == style)
            ++end;
        draw_decoration(node,
                        QRectF(static_cast<qreal>(start) * geometry.cell_width, y,
                               static_cast<qreal>(end - start) * geometry.cell_width, 1),
                        style);
        start = end;
    }
}

} // namespace

void add_decorations(QSGNode& node, const session::TerminalSnapshot& snapshot, std::size_t row,
                     const QFont& font, const RowGeometry& geometry) {
    const QFontMetricsF metrics(font);
    const qreal top = static_cast<qreal>(row) * geometry.row_height;
    const qreal baseline = top + metrics.ascent();
    add_decoration_spans(node, snapshot, row, geometry, Decoration::underline, baseline + 1);
    add_decoration_spans(node, snapshot, row, geometry, Decoration::strike,
                         baseline - metrics.strikeOutPos());
    add_decoration_spans(node, snapshot, row, geometry, Decoration::overline, top + 1);
}

namespace {

bool safe_ascii_cell(const session::TerminalCell& cell, const QString& value, AsciiAdvances& ascii,
                     qreal cell_width) {
    if (cell.kind != session::CellKind::narrow || value.size() != 1 ||
        !AsciiAdvances::printable(value.front().unicode()))
        return false;
    return ascii.advance(value.front().unicode(), cell.style.bold, cell.style.italic) == cell_width;
}

QColor blend(const QColor& from, const QColor& to, qreal share) {
    return QColor::fromRgbF(static_cast<float>(from.redF() * share + to.redF() * (1 - share)),
                            static_cast<float>(from.greenF() * share + to.greenF() * (1 - share)),
                            static_cast<float>(from.blueF() * share + to.blueF() * (1 - share)));
}

} // namespace

// Block and box characters are drawn as shapes filling their cells, over the
// row's backgrounds, so they join across rows; everything else is text.
void add_row(QSGNode& backgrounds, QSGTextNode& glyphs, const session::TerminalSnapshot& snapshot,
             std::size_t row, const QFont& font, AsciiAdvances& ascii, const RowGeometry& geometry,
             qreal ratio) {
    const qreal cell_width = geometry.cell_width;
    const qreal row_height = geometry.row_height;
    std::vector<std::pair<CellShapes, QColor>> shapes;
    QString text;
    QList<QTextLayout::FormatRange> formats;
    session::TerminalStyle previous{};
    std::size_t run_start = 0;
    bool run_safe = true;
    const QFontMetricsF metrics(font);
    const qreal top = static_cast<qreal>(row) * row_height;
    QFont safe_font = font;
    safe_font.setKerning(false);
    safe_font.setFeature(QFont::Tag("liga"), 0);
    safe_font.setFeature(QFont::Tag("clig"), 0);
    safe_font.setFeature(QFont::Tag("dlig"), 0);
    safe_font.setFeature(QFont::Tag("calt"), 0);
    const auto flush_run = [&]() {
        if (text.isEmpty())
            return;
        QTextLayout layout(text, run_safe ? safe_font : font);
        QTextOption option;
        option.setTextDirection(Qt::LeftToRight);
        option.setAlignment(Qt::AlignLeft);
        layout.setTextOption(option);
        layout.setFormats(formats);
        layout.beginLayout();
        QTextLine line = layout.createLine();
        if (line.isValid())
            line.setLineWidth(100000);
        layout.endLayout();
        // Fallback fonts may have different ascents. Keep every run on the
        // terminal baseline rather than aligning their layout boxes at the top.
        const qreal baseline_offset = line.isValid() ? metrics.ascent() - line.ascent() : 0;
        glyphs.addTextLayout(
            QPointF(static_cast<qreal>(run_start) * cell_width, top + baseline_offset), &layout);
        text.clear();
        formats.clear();
    };
    QColor background = color(snapshot.background_rgb);
    std::size_t background_start = 0;
    const auto flush_background = [&](std::size_t end) {
        if (background != color(snapshot.background_rgb))
            add_rectangle(backgrounds,
                          QRectF(static_cast<qreal>(background_start) * cell_width, top,
                                 static_cast<qreal>(end - background_start) * cell_width,
                                 row_height),
                          background);
        background_start = end;
    };
    for (std::size_t column = 0; column < snapshot.size.columns; ++column) {
        const std::size_t index = row * snapshot.size.columns + column;
        const auto& cell = snapshot.cells[index];
        const QColor cell_background = color(snapshot.cell_background(index));
        if (cell_background != background) {
            flush_background(column);
            background = cell_background;
        }
        if (cell.kind == session::CellKind::wide_tail) {
            flush_run();
            continue;
        }
        if (auto drawn = shapes_for(
                snapshot, index,
                QRectF(static_cast<qreal>(column) * cell_width, top, cell_width, row_height),
                ratio);
            !drawn.empty()) {
            flush_run();
            shapes.emplace_back(std::move(drawn),
                                text_format(snapshot, index).foreground().color());
            continue;
        }
        const QString value = grapheme_text(snapshot, index);
        const bool safe_cell = safe_ascii_cell(cell, value, ascii, cell_width);
        if (!safe_cell || !run_safe || text.isEmpty() || cell.style != previous) {
            flush_run();
            run_start = column;
        }
        run_safe = safe_cell;
        const int start = static_cast<int>(text.size());
        text += value;
        if (!formats.empty() && previous == cell.style) {
            formats.back().length += static_cast<int>(value.size());
            continue;
        }
        formats.push_back({start, static_cast<int>(value.size()), text_format(snapshot, index)});
        previous = cell.style;
    }
    flush_background(snapshot.size.columns);
    flush_run();
    for (const auto& [drawn, ink] : shapes)
        add_shapes(backgrounds, drawn, ink);
}

bool text_after_cursor(const session::TerminalSnapshot& snapshot) {
    if (!snapshot.cursor.in_viewport || snapshot.cursor.row >= snapshot.size.rows ||
        snapshot.cursor.column >= snapshot.size.columns)
        return false;
    const std::size_t columns = snapshot.size.columns;
    const std::size_t row = static_cast<std::size_t>(snapshot.cursor.row) * columns;
    const std::size_t cursor_index = row + snapshot.cursor.column;
    const auto cursor_text = snapshot.text(cursor_index);
    const bool software_cursor =
        !snapshot.cursor.visible && cursor_text.size() == 1 && cursor_text[0] == U'\u258f';
    const std::size_t first_column = snapshot.cursor.column + (software_cursor ? 1 : 0);
    for (std::size_t column = first_column; column + 2 < columns; ++column) {
        const auto index = row + column;
        if (index >= snapshot.cells.size())
            break;
        const auto& style = snapshot.cells[index].style;
        if (style.faint || style.invisible)
            continue;
        for (const char32_t c : snapshot.text(index))
            if (c != U' ' && c != U' ')
                return true;
    }
    return false;
}

// An offered next prompt, dim just after the cursor, then the key that types
// it in (Tab). The row is covered
// only under what is drawn.
void add_suggestion(QSGNode& overlays, QQuickWindow& window,
                    const session::TerminalSnapshot& snapshot, const QFont& font,
                    const QString& suggestion, const QString& author, bool confident,
                    qreal cell_width, qreal row_height) {
    const QFontMetricsF metrics(font);
    const auto layout = lay_out_suggestion(snapshot, metrics, suggestion, author);
    if (layout.shown.isEmpty())
        return;
    const QPointF origin(layout.column * cell_width, snapshot.cursor.row * row_height);
    const QColor background = color(snapshot.background_rgb);
    const QColor foreground = color(snapshot.foreground_rgb);
    add_rectangle(overlays, QRectF(origin, QSizeF(layout.width, row_height)), background);
    const auto write = [&](const QString& words, QPointF at, qreal share) {
        auto node = std::unique_ptr<QSGTextNode>(window.createTextNode());
        node->setColor(blend(foreground, background, share));
        QTextLayout text(words, font);
        text.beginLayout();
        auto line = text.createLine();
        if (line.isValid())
            line.setLineWidth(10000);
        text.endLayout();
        node->addTextLayout(at, &text);
        overlays.appendChildNode(node.release());
    };
    // A guess the model is confident in reads nearly as text; others stay dim.
    write(layout.shown, origin, confident ? 0.82 : 0.5);
    if (!layout.keys.isEmpty())
        write(layout.keys, origin + QPointF(metrics.horizontalAdvance(layout.shown), 0), 0.3);
}

void add_cursor(QSGNode& overlays, QQuickWindow& window, const session::TerminalSnapshot& snapshot,
                const QFont& font, qreal cell_width, qreal row_height) {
    if (!snapshot.cursor.visible || !snapshot.cursor.in_viewport ||
        snapshot.cursor.column >= snapshot.size.columns ||
        snapshot.cursor.row >= snapshot.size.rows)
        return;
    const auto index = static_cast<std::size_t>(snapshot.cursor.row) * snapshot.size.columns +
                       snapshot.cursor.column;
    const auto& cell = snapshot.cells.at(index);
    const qreal width = cell.kind == session::CellKind::wide ? 2 * cell_width : cell_width;
    const QRectF rectangle(snapshot.cursor.column * cell_width, snapshot.cursor.row * row_height,
                           width, row_height);
    const QColor cursor_color = color(snapshot.cursor_rgb.value_or(snapshot.foreground_rgb));
    const auto add_rectangle = [&](const QRectF& bounds) {
        auto node = std::make_unique<QSGSimpleRectNode>(bounds, cursor_color);
        overlays.appendChildNode(node.release());
    };
    using session::CursorShape;
    switch (snapshot.cursor.shape) {
    case CursorShape::bar:
        add_rectangle(QRectF(rectangle.topLeft(), QSizeF(2, row_height)));
        return;
    case CursorShape::underline:
        add_rectangle(QRectF(rectangle.left(), rectangle.bottom() - 2, width, 2));
        return;
    case CursorShape::hollow_block:
        add_rectangle(QRectF(rectangle.topLeft(), QSizeF(width, 2)));
        add_rectangle(QRectF(rectangle.left(), rectangle.bottom() - 2, width, 2));
        add_rectangle(QRectF(rectangle.topLeft(), QSizeF(2, row_height)));
        add_rectangle(QRectF(rectangle.right() - 2, rectangle.top(), 2, row_height));
        return;
    case CursorShape::block:
        add_rectangle(rectangle);
        break;
    }
    // Repaint the covered grapheme in the cell background color so a block
    // cursor does not obscure the character beneath it.
    const auto grapheme = snapshot.text(index);
    if (grapheme.empty() || cell.style.invisible || cell.kind == session::CellKind::wide_tail)
        return;
    if (const auto drawn =
            shapes_for(snapshot, index, rectangle, window.effectiveDevicePixelRatio());
        !drawn.empty()) {
        add_shapes(overlays, drawn, color(snapshot.cell_background(index)));
        return;
    }
    QFont cursor_font = font;
    cursor_font.setBold(cell.style.bold);
    cursor_font.setItalic(cell.style.italic);
    QTextLayout layout(QString::fromUcs4(grapheme.data(), static_cast<qsizetype>(grapheme.size())),
                       cursor_font);
    layout.beginLayout();
    auto line = layout.createLine();
    if (line.isValid())
        line.setLineWidth(width);
    layout.endLayout();
    auto glyph = std::unique_ptr<QSGTextNode>(window.createTextNode());
    glyph->setColor(color(snapshot.cell_background(index)));
    glyph->setRenderType(QSGTextNode::QtRendering);
    const qreal baseline_offset = line.isValid() ? QFontMetricsF(font).ascent() - line.ascent() : 0;
    glyph->addTextLayout(rectangle.topLeft() + QPointF(0, baseline_offset), &layout);
    overlays.appendChildNode(glyph.release());
}

bool same_row(const session::TerminalSnapshot& left, const session::TerminalSnapshot& right,
              std::size_t row) {
    if (left.size != right.size || left.foreground_rgb != right.foreground_rgb ||
        left.background_rgb != right.background_rgb || left.palette != right.palette)
        return false;
    for (std::size_t column = 0; column < left.size.columns; ++column) {
        const auto index = row * left.size.columns + column;
        const auto& a = left.cells[index];
        const auto& b = right.cells[index];
        if (a.kind != b.kind || a.style != b.style || left.text(index) != right.text(index))
            return false;
    }
    return true;
}

// The link under the pointer while Command is held: a faint wash and an
// underline in the text's color, over every row it wraps across.
void add_link(QSGNode& overlays, const session::TerminalSnapshot& snapshot,
              const std::vector<TerminalMatch>& cells, qreal cell_width, qreal row_height) {
    const QColor text = color(snapshot.foreground_rgb);
    QColor wash = text;
    wash.setAlpha(36);
    const qreal thickness = std::max<qreal>(1, row_height / 14);
    for (const auto& span : cells) {
        if (span.row < 0 || span.row >= snapshot.size.rows)
            continue;
        const QRectF bounds(span.first_column * cell_width, span.row * row_height,
                            (span.last_column - span.first_column + 1) * cell_width, row_height);
        add_rectangle(overlays, bounds, wash);
        add_rectangle(
            overlays,
            QRectF(bounds.left(), bounds.bottom() - thickness - 1, bounds.width(), thickness),
            text);
    }
}

void add_selection(QSGNode& overlays, const session::TerminalSnapshot& snapshot, QPoint start,
                   QPoint end, qreal cell_width, qreal row_height) {
    QColor tint = color(snapshot.foreground_rgb);
    tint.setAlpha(80);
    const int rows = snapshot.size.rows;
    const int columns = snapshot.size.columns;
    for (int row = start.y(); row <= end.y() && row < rows; ++row) {
        const int first = row == start.y() ? start.x() : 0;
        const int last = std::min(row == end.y() ? end.x() : columns - 1, columns - 1);
        if (last >= first)
            add_rectangle(overlays,
                          QRectF(first * cell_width, row * row_height,
                                 (last - first + 1) * cell_width, row_height),
                          tint);
    }
}

} // namespace lapis::desktop
