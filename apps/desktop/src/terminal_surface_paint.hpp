#ifndef LAPIS_DESKTOP_TERMINAL_SURFACE_PAINT_HPP
#define LAPIS_DESKTOP_TERMINAL_SURFACE_PAINT_HPP

#include <lapis/session/terminal.hpp>

#include <QColor>
#include <QFont>
#include <QFontMetricsF>
#include <QMatrix4x4>
#include <QPoint>
#include <QQuickWindow>
#include <QSGNode>
#include <QSGSimpleRectNode>
#include <QSGTextNode>
#include <QSGTransformNode>
#include <QString>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace lapis::desktop {

// Defined in terminal_surface.hpp.
struct TerminalMatch;

// Whether the cursor's row holds text from the cursor up to its last two cells,
// as when the cursor moved back into typed text. Blanks and faint text (a CLI's
// placeholder, such as Codex's) do not count; a hidden cursor's lone OMP
// software-cursor glyph also does not.
[[nodiscard]] bool text_after_cursor(const session::TerminalSnapshot& snapshot);

[[nodiscard]] QColor color(std::uint32_t rgb);

QFont terminal_font(const QString& family, int pixel_size);

QFont styled_font(const QFont& font, const session::TerminalStyle& style);

void add_suggestion(QSGNode& overlays, QQuickWindow& window,
                    const session::TerminalSnapshot& snapshot, const QFont& font,
                    const QString& suggestion, const QString& author, bool confident,
                    qreal cell_width, qreal row_height);

void add_cursor(QSGNode& overlays, QQuickWindow& window, const session::TerminalSnapshot& snapshot,
                const QFont& font, qreal cell_width, qreal row_height);

void add_link(QSGNode& overlays, const session::TerminalSnapshot& snapshot,
              const std::vector<TerminalMatch>& cells, qreal cell_width, qreal row_height);

void add_selection(QSGNode& overlays, const session::TerminalSnapshot& snapshot, QPoint start,
                   QPoint end, qreal cell_width, qreal row_height);

class AsciiAdvances;

struct RowGeometry {
    qreal cell_width;
    qreal row_height;
};

void add_row(QSGNode& backgrounds, QSGTextNode& glyphs, const session::TerminalSnapshot& snapshot,
             std::size_t row, const QFont& font, AsciiAdvances& ascii, const RowGeometry& geometry,
             qreal ratio);

void add_decorations(QSGNode& node, const session::TerminalSnapshot& snapshot, std::size_t row,
                     const QFont& font, const RowGeometry& geometry);

bool same_row(const session::TerminalSnapshot& left, const session::TerminalSnapshot& right,
              std::size_t row);

// The advances of printable ASCII in one font's four styles, measured once per
// character and style: whether a character fills exactly one cell is asked of
// every cell a row draws, and measuring a string shapes it each time.
class AsciiAdvances {
  public:
    explicit AsciiAdvances(const QFont& font) : font_(font) {
        for (auto& style : advances_)
            style.fill(-1);
    }
    // Precondition: printable(character). The renderer gates every cell before
    // this lookup; a range branch here would run for every drawn cell.
    qreal advance(char16_t character, bool bold, bool italic) {
        const std::size_t style = (bold ? 1U : 0U) + (italic ? 2U : 0U);
        auto& known = advances_.at(style).at(static_cast<std::size_t>(character - kFirst));
        if (known < 0) {
            auto& metrics = metrics_.at(style);
            if (!metrics) {
                session::TerminalStyle styled;
                styled.bold = bold;
                styled.italic = italic;
                metrics.emplace(styled_font(font_, styled));
            }
            known = metrics->horizontalAdvance(QString(QChar(character)));
        }
        return known;
    }
    static bool printable(char16_t character) { return character >= kFirst && character <= kLast; }

  private:
    static constexpr char16_t kFirst = 0x20;
    static constexpr char16_t kLast = 0x7e;
    QFont font_;
    std::array<std::optional<QFontMetricsF>, 4> metrics_;
    std::array<std::array<qreal, kLast - kFirst + 1>, 4> advances_;
};

class TerminalNode final : public QSGTransformNode {
  public:
    std::shared_ptr<const session::TerminalSnapshot> snapshot;
    // The history row above the screen, drawn one row up while a trackpad
    // has scrolled part of a row.
    std::shared_ptr<const session::TerminalSnapshot> above_snapshot;
    // Scene graph ownership stays with each parent; these are observers only.
    QSGSimpleRectNode* background{};
    QSGTransformNode* above{};
    QSGNode* rows{};
    QSGNode* overlays{};
    // Rows are laid out for one font; a different font rebuilds every row.
    QString font_family;
    int font_pixel_size{};
    std::optional<AsciiAdvances> ascii;

    TerminalNode() {
        auto background_node = std::make_unique<QSGSimpleRectNode>();
        background = background_node.get();
        appendChildNode(background_node.release());
        auto above_node = std::make_unique<QSGTransformNode>();
        above = above_node.get();
        appendChildNode(above_node.release());
        auto row_nodes = std::make_unique<QSGNode>();
        rows = row_nodes.get();
        appendChildNode(row_nodes.release());
        auto overlay_nodes = std::make_unique<QSGNode>();
        overlays = overlay_nodes.get();
        appendChildNode(overlay_nodes.release());
    }
    std::unique_ptr<QSGNode> rowNode(QQuickWindow& window, const session::TerminalSnapshot& next,
                                     std::size_t row, const QFont& font, qreal cell_width,
                                     qreal row_height) {
        auto row_node = std::make_unique<QSGNode>();
        auto backgrounds = std::make_unique<QSGNode>();
        auto decorations = std::make_unique<QSGNode>();
        auto text = std::unique_ptr<QSGTextNode>(window.createTextNode());
        text->setColor(color(next.foreground_rgb));
        text->setRenderType(QSGTextNode::QtRendering);
        if (!ascii)
            ascii.emplace(font);
        add_row(*backgrounds, *text, next, row, font, *ascii, RowGeometry{cell_width, row_height},
                window.effectiveDevicePixelRatio());
        add_decorations(*decorations, next, row, font, RowGeometry{cell_width, row_height});
        row_node->appendChildNode(backgrounds.release());
        row_node->appendChildNode(text.release());
        row_node->appendChildNode(decorations.release());
        return row_node;
    }
    void updateAbove(QQuickWindow& window, std::shared_ptr<const session::TerminalSnapshot> next,
                     const QFont& font, qreal cell_width, qreal row_height) {
        if (next && above_snapshot && above->firstChild() && same_row(*above_snapshot, *next, 0)) {
            above_snapshot = std::move(next);
            return;
        }
        while (auto* child = above->firstChild()) {
            above->removeChildNode(child);
            delete child;
        }
        above_snapshot = std::move(next);
        if (!above_snapshot)
            return;
        above->appendChildNode(
            rowNode(window, *above_snapshot, 0, font, cell_width, row_height).release());
        QMatrix4x4 up;
        up.translate(0, static_cast<float>(-row_height));
        above->setMatrix(up);
    }
    void updateRows(QQuickWindow& window, const session::TerminalSnapshot& next, const QFont& font,
                    qreal cell_width, qreal row_height) {
        if (!snapshot || snapshot->size != next.size) {
            while (auto* child = rows->firstChild()) {
                rows->removeChildNode(child);
                delete child;
            }
        }
        auto* previous = rows->firstChild();
        for (std::size_t row = 0; row < next.size.rows; ++row) {
            auto* following = previous ? previous->nextSibling() : nullptr;
            if (!previous || !same_row(*snapshot, next, row)) {
                auto row_node = rowNode(window, next, row, font, cell_width, row_height);
                if (previous) {
                    rows->insertChildNodeBefore(row_node.release(), previous);
                    rows->removeChildNode(previous);
                    delete previous;
                } else
                    rows->appendChildNode(row_node.release());
            }
            previous = following;
        }
        while (previous) {
            auto* following = previous->nextSibling();
            rows->removeChildNode(previous);
            delete previous;
            previous = following;
        }
    }
};

} // namespace lapis::desktop
#endif // LAPIS_DESKTOP_TERMINAL_SURFACE_PAINT_HPP
