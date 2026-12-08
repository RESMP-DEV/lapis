#include "clipboard_backup.hpp"
#include "link_receiver.hpp"
#include "platform/window_activation.hpp"
#include "session_descriptor.hpp"
#include "terminal_links.hpp"
#include "terminal_surface.hpp"
#include "transport/local_protocol.hpp"
#include "wire_fixture.hpp"
#include "workspace.hpp"
#include <QClipboard>
#include <QDataStream>
#include <QDesktopServices>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QInputMethod>
#include <QInputMethodEvent>
#include <QJSEngine>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMouseEvent>
#include <QObject>
#include <QPointingDevice>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSGRendererInterface>
#include <QTemporaryDir>
#include <QThread>
#include <QUrl>
#include <QWheelEvent>
#include <array>
#include <atomic>
#include <functional>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace {
namespace wire = lapis::session::wire;
using lapis::desktop::tests::require;
using lapis::desktop::tests::settle;
using lapis::desktop::tests::until;
using Fixture = lapis::desktop::tests::WireFixture;
using Peer = lapis::desktop::tests::WirePeer;
using lapis::desktop::Agent;
void wait_terminal_focus(lapis::desktop::TerminalSurface& surface) {
    auto* window = surface.window();
    require(window != nullptr, "Terminal focus fixture has no window");
    lapis::desktop::test::activate_test_window(*window);
    surface.forceActiveFocus();
    until([&] { return window->isActive() && window->isExposed() && surface.hasActiveFocus(); });
    settle(); // Deliver the queued input-ownership work after native activation.
}
void wait_clipboard_text(QClipboard& clipboard, const QString& expected) {
    clipboard.setText(expected);
    until([&] { return clipboard.text() == expected; });
}
QByteArray text_frames(Peer& peer, qsizetype minimum = 0,
                       std::source_location where = std::source_location::current()) {
    if (minimum == 0)
        settle();
    QByteArray text;
    until(
        [&] {
            peer.bytes += peer.socket->readAll();
            wire::Frame frame;
            while (wire::take_frame(peer.bytes, frame)) {
                if (frame.kind == wire::Kind::text || frame.kind == wire::Kind::paste)
                    text += wire::decode_control(frame.payload).payload;
                else
                    require(frame.kind == wire::Kind::resize ||
                                frame.kind == wire::Kind::history_request,
                            "Unexpected input frame");
            }
            return text.size() >= minimum;
        },
        where, 8000);
    return text;
}
// Resize frames the desktop sent once events settle.
std::vector<lapis::session::TerminalSize> resize_frames(Peer& peer) {
    settle();
    std::vector<lapis::session::TerminalSize> sizes;
    peer.bytes += peer.socket->readAll();
    wire::Frame frame;
    while (wire::take_frame(peer.bytes, frame)) {
        if (frame.kind != wire::Kind::resize)
            continue;
        QDataStream in(wire::decode_control(frame.payload).payload);
        quint16 columns{};
        quint16 rows{};
        in >> columns >> rows;
        sizes.push_back({columns, rows});
    }
    return sizes;
}
void composition(lapis::desktop::TerminalSurface& surface, QStringView preedit,
                 const QString& commit = {}, int replace = 0) {
    QInputMethodEvent event(preedit.toString(), {});
    event.setCommitString(commit, replace, replace == 0 ? 0 : 1);
    QCoreApplication::sendEvent(&surface, &event);
}
void local_file_url_contract(lapis::desktop::TerminalSurface& surface) {
    struct Case {
        QString url;
        QString expected;
        const char* message{};
    };
    QString raw_nul = QStringLiteral("file:///tmp/before");
    raw_nul.append(QChar(u'\0'));
    raw_nul.append(QStringLiteral("after"));
    const std::array cases{
        Case{QStringLiteral("file://server/share/file"), QStringLiteral("//server/share/file"),
             "UNC file URL lost its network path"},
        Case{QStringLiteral("file:///local/file"), QStringLiteral("/local/file"),
             "Ordinary file URL did not become its local path"},
        Case{QStringLiteral("file:///drop%20o%27clock%2F%E7%95%8C"),
             QStringLiteral("/drop o'clock/界"),
             "Encoded spaces, apostrophes, slashes or Unicode were not decoded"},
        Case{QStringLiteral("file:///%2"), {}, "A malformed percent escape was accepted as a path"},
        Case{QStringLiteral("https://example.invalid/file"),
             {},
             "A non-file URL was accepted as a local path"},
        Case{QStringLiteral("file:///invalid%FF"),
             {},
             "Invalid encoded UTF-8 was accepted as a different filename"},
        Case{QStringLiteral("file:///before%00after"),
             {},
             "A percent-encoded NUL was accepted as a path"},
        Case{raw_nul, {}, "A raw NUL was accepted in a file URL"},
    };
    for (const auto& tested : cases)
        require(surface.localFilePath(tested.url) == tested.expected, tested.message);
}
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void input_contract(bool background) {
    Fixture f;
    QQuickWindow window;
    require(window.rendererInterface()->graphicsApi() ==
                (background ? QSGRendererInterface::Software : QSGRendererInterface::Vulkan),
            "Input test selected the wrong rendering backend");
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    // These fixed-grid input fixtures do not implement service resize replies.
    // Real resize/history ordering is exercised by the connection and UI cases.
    surface.setHoldResize(true);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer);
    f.screen(peer);
    window.show();
    until([&] { return window.isExposed(); });
    lapis::desktop::test::activate_test_window(window);
    until([&] { return window.isActive(); });
    settle(); // Drain native activation events before beginning an IME transaction.
    surface.forceActiveFocus();
    until([&] {
        surface.forceActiveFocus();
        return window.isActive() && surface.hasActiveFocus();
    });
    static_cast<void>(text_frames(peer));
    local_file_url_contract(surface);
    require(surface.inputMethodQuery(Qt::ImEnabled).toBool(), "Ready terminal disabled IME");
    // Composition stays on; predictions, completion and corrections, which
    // the platform would type into the program, are declined.
    require(Qt::InputMethodHints(surface.inputMethodQuery(Qt::ImHints).toInt())
                .testFlag(Qt::ImhNoPredictiveText),
            "Terminal accepted predictive text");
    const auto original = surface.inputMethodQuery(Qt::ImCursorRectangle).toRectF();
    require(!original.isEmpty(), "IME candidate rectangle missing");
    composition(surface, {}, QStringLiteral("✓"));
    require(text_frames(peer, 3) == QStringLiteral("✓").toUtf8(),
            "Idle terminal rejected commit-only input");
    composition(surface, {}, QStringLiteral("★"));
    require(text_frames(peer, 3) == QStringLiteral("★").toUtf8(),
            "Repeated commit-only input was rejected");
    QKeyEvent printable(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
    QCoreApplication::sendEvent(&surface, &printable);
    require(text_frames(peer, 1) == QByteArray("x"), "Printable key fixture did not reach PTY");
    for (const auto& [key, expected] :
         std::array{std::pair{Qt::Key_Slash, '\x1f'}, std::pair{Qt::Key_Question, '\x7f'}}) {
        QKeyEvent control_key(QEvent::KeyPress, key, Qt::ControlModifier);
        QCoreApplication::sendEvent(&surface, &control_key);
        require(control_key.isAccepted() && text_frames(peer, 1) == QByteArray(1, expected),
                "Control-/ and Control-? must send their terminal control bytes");
    }
    // After a key, frames keep coming for a moment, so a display that slows
    // down when nothing changes is still at its full rate for the echo; once
    // typing pauses they stop.
    std::atomic<int> frames{0};
    const auto counting = QObject::connect(
        &window, &QQuickWindow::frameSwapped, &window, [&frames] { ++frames; },
        Qt::DirectConnection);
    const auto frames_within = [&frames](int milliseconds) {
        frames = 0;
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < milliseconds)
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
        return frames.load();
    };
    QKeyEvent warm(QEvent::KeyPress, Qt::Key_Y, Qt::NoModifier, QStringLiteral("y"));
    QCoreApplication::sendEvent(&surface, &warm);
    require(text_frames(peer, 1) == QByteArray("y"), "Second printable key did not reach PTY");
    require(frames_within(300) >= 4, "Typing did not keep frames coming");
    static_cast<void>(frames_within(700));
    require(frames_within(300) <= 1, "Frames kept coming after typing paused");
    QObject::disconnect(counting);
    wait_terminal_focus(surface);
    for (const auto& [key, expected] :
         std::array{std::pair{Qt::Key_Left, '\x01'}, std::pair{Qt::Key_Right, '\x05'},
                    std::pair{Qt::Key_Backspace, '\x15'}, std::pair{Qt::Key_Delete, '\x0b'}}) {
        for (const auto origin : {Qt::NoModifier, Qt::KeypadModifier}) {
            wait_terminal_focus(surface);
            QKeyEvent command_key(QEvent::KeyPress, key, Qt::MetaModifier | origin);
            QCoreApplication::sendEvent(&surface, &command_key);
#ifndef Q_OS_MACOS
            if (key == Qt::Key_Backspace || key == Qt::Key_Delete) {
                require(!command_key.isAccepted() && text_frames(peer).isEmpty(),
                        "Non-macOS Super deletion chord reached the terminal");
                continue;
            }
#endif
            require(command_key.isAccepted(), "Command chord did not claim terminal input");
            require(
                text_frames(peer, 1) == QByteArray(1, expected),
                "Command chord must send Control-A/E (and Command-Backspace/Delete Control-U/K)");
            for (const auto modifier : {Qt::ShiftModifier, Qt::AltModifier, Qt::ControlModifier}) {
                QKeyEvent modified_key(QEvent::KeyPress, key, Qt::MetaModifier | origin | modifier);
                QCoreApplication::sendEvent(&surface, &modified_key);
                require(!modified_key.isAccepted(), "Modified Command chord was consumed");
                const auto unexpected = text_frames(peer);
                if (!unexpected.isEmpty())
                    throw std::runtime_error("Modified Command chord sent terminal input: " +
                                             unexpected.toHex().toStdString() + " key " +
                                             std::to_string(key) + " modifier " +
                                             std::to_string(modifier));
            }
        }
    }
    {
        QQuickItem other_focus(window.contentItem());
        other_focus.forceActiveFocus();
        lapis::desktop::test::activate_test_window(window);
        settle(); // Drain native activation events before beginning an IME transaction.
        surface.forceActiveFocus();
        wait_terminal_focus(surface);
        until([&] { return surface.inputMethodQuery(Qt::ImEnabled).toBool(); });
        composition(surface, {}, QStringLiteral("✓"));
        require(text_frames(peer, 3) == QStringLiteral("✓").toUtf8(),
                "Ordinary typing and focus return incorrectly invalidated commit-only input");
    }
    composition(surface, QStringLiteral("にほん"));
    require(text_frames(peer).isEmpty(), "Preedit leaked into PTY");
    composition(surface, {}, QStringLiteral("日本"));
    require(text_frames(peer, 6) == QStringLiteral("日本").toUtf8(), "IME commit changed bytes");
    composition(surface, QStringLiteral("pending"));
    QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QCoreApplication::sendEvent(&surface, &escape);
    composition(surface, {}, QStringLiteral("late"));
    require(text_frames(peer).isEmpty(), "Canceled composition committed late");
    composition(surface, QStringLiteral("cancel-natively"));
    composition(surface, {});
    composition(surface, {}, QStringLiteral("late-native-cancel"));
    require(text_frames(peer).isEmpty(), "Empty preedit cancellation committed late");
    composition(surface, QStringLiteral("replace"));
    composition(surface, {}, QStringLiteral("must-not-delete"), -1);
    require(text_frames(peer).isEmpty(), "Unsupported replacement mutated PTY input");
    composition(surface, QStringLiteral("before-paste"));
    const lapis::desktop::test::ClipboardBackup clipboard;
    wait_clipboard_text(*QGuiApplication::clipboard(), QStringLiteral("paste界\nsecond"));
    wait_terminal_focus(surface);
    const auto paste_shortcut = QKeySequence(QKeySequence::Paste)[0];
    QKeyEvent paste(QEvent::KeyPress, paste_shortcut.key(), paste_shortcut.keyboardModifiers());
    QCoreApplication::sendEvent(&surface, &paste);
    const auto pasted = text_frames(peer, QStringLiteral("paste界\nsecond").toUtf8().size());
    if (pasted != QStringLiteral("paste界\nsecond").toUtf8()) {
        std::cerr << "paste=" << pasted.toHex().toStdString()
                  << " focus=" << surface.hasActiveFocus() << " active=" << window.isActive()
                  << " ready=" << f.document.inputReady() << '\n';
        throw std::runtime_error("Paste was split or changed");
    }
    composition(surface, {}, QStringLiteral("late-after-paste"));
    require(text_frames(peer).isEmpty(), "Pre-paste composition committed late");
    {
        composition(surface, QStringLiteral("before-drop"));
        bool paste_claimed = false;
        bool paste_released = false;
        const QMetaObject::Connection paste_ownership_connection = QObject::connect(
            &surface, &lapis::desktop::TerminalSurface::inputOwnershipChanged, [&] {
                if (surface.pasting())
                    paste_claimed = true;
                else
                    paste_released = true;
            });
        require(surface.pasteText(QStringLiteral("dropped界 ")),
                "Programmatic file-drop paste was rejected");
        require(text_frames(peer, QStringLiteral("dropped界 ").toUtf8().size()) ==
                    QStringLiteral("dropped界 ").toUtf8(),
                "File-drop paste was split or changed");
        require(paste_claimed && paste_released, "File-drop paste bypassed paste ownership");
        require(!surface.composing() && !surface.pasting(),
                "File-drop paste retained stale input ownership");
        composition(surface, {}, QStringLiteral("late-after-drop"));
        require(text_frames(peer).isEmpty(), "File-drop composition committed late");
        QObject::disconnect(paste_ownership_connection);
    }
    {
        Agent replacement(QStringLiteral("replacement"), QStringLiteral("/tmp"), {},
                          QColor(Qt::white), "");
        const auto rebind = QObject::connect(
            &surface, &lapis::desktop::TerminalSurface::inputOwnershipChanged, [&] {
                if (surface.pasting())
                    surface.setDocument(&replacement);
            });
        require(!surface.pasteText(QStringLiteral("wrong-destination")),
                "Paste accepted a destination replaced during ownership notification");
        require(text_frames(peer).isEmpty(), "Rebound paste reached the old terminal");
        require(!surface.pasting(), "Rejected paste retained ownership");
        QObject::disconnect(rebind);
        surface.setDocument(&f.document);
    }
    composition(surface, QStringLiteral("before-history"));
    f.document.olderHistory();
    composition(surface, {}, QStringLiteral("history-leak"));
    require(!surface.inputMethodQuery(Qt::ImEnabled).toBool() && text_frames(peer).isEmpty(),
            "History browsing retained IME ownership");
    f.document.returnToLive();
    composition(surface, {}, QStringLiteral("late-after-history"));
    require(text_frames(peer).isEmpty(), "History transition retained stale composition");
    composition(surface, QStringLiteral("before-switch"));
    Agent other(QStringLiteral("other"), QStringLiteral("/tmp"), {}, QColor(Qt::white), "");
    surface.setDocument(&other);
    composition(surface, {}, QStringLiteral("wrong-owner"));
    surface.setDocument(&f.document);
    composition(surface, {}, QStringLiteral("stale-owner"));
    require(text_frames(peer).isEmpty(), "Document switch leaked composition");
    composition(surface, QStringLiteral("before-focus"));
    QQuickItem alternate(window.contentItem());
    alternate.forceActiveFocus();
    surface.forceActiveFocus();
    composition(surface, {}, QStringLiteral("late-focus"));
    require(text_frames(peer).isEmpty(), "Focus transition leaked composition");
    // Model the user returning to the terminal before beginning a new
    // composition. Native focus restoration may complete on a later event.
    lapis::desktop::test::activate_test_window(window);
    until([&] { return window.isActive(); });
    settle(); // Drain native activation events before beginning an IME transaction.
    surface.forceActiveFocus();
    if (!surface.inputMethodQuery(Qt::ImEnabled).toBool())
        std::cerr << "IME recovery: active=" << window.isActive()
                  << " focus=" << surface.hasActiveFocus() << " ready=" << f.document.inputReady()
                  << " interactive=" << surface.interactive()
                  << " state=" << f.document.connectionState().toStdString() << '\n';
    until([&] { return surface.inputMethodQuery(Qt::ImEnabled).toBool(); });
    composition(surface, QStringLiteral("new"));
    composition(surface, {}, QStringLiteral("新"));
    const auto recovered = text_frames(peer, 3);
    if (recovered != QStringLiteral("新").toUtf8()) {
        std::cerr << "recovered=" << recovered.toHex().toStdString()
                  << " focus=" << surface.hasActiveFocus() << " active=" << window.isActive()
                  << " ready=" << f.document.inputReady() << '\n';
        throw std::runtime_error("Fresh composition did not recover");
    }
    composition(surface, {}, QStringLiteral("✓"));
    require(text_frames(peer, 3) == QStringLiteral("✓").toUtf8(),
            "Recovered terminal rejected commit-only input");
    composition(surface, QStringLiteral("disconnect"));
    peer.socket->abort();
    until([&] { return !f.document.inputReady(); });
    composition(surface, {}, QStringLiteral("disconnected"));
    require(!surface.inputMethodQuery(Qt::ImEnabled).toBool(),
            "Disconnected terminal retained IME ownership");
}
// A joined phone may resize the agent. Coming back to this window takes the
// stage's size back: moving the pointer over the terminal, activating the
// window, or showing the agent on the stage. A hover repeated at a resting
// pointer (Qt Quick sends them as the scene changes) does not, and one size
// shown is claimed once.
void size_returns_to_this_window() {
    Fixture f;
    QQuickWindow window;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    // The stage shows agents that are already live, so its grid is the size.
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer);
    f.screen(peer);
    const lapis::session::TerminalSize desk{
        static_cast<std::uint16_t>(surface.gridSize().width()),
        static_cast<std::uint16_t>(surface.gridSize().height())};
    const lapis::session::TerminalSize phone{40, 20};
    quint64 sequence = 1;
    const auto shown = [&](lapis::session::TerminalSize size) {
        f.terminal.resize(size);
        peer.send(wire::Kind::snapshot, wire::encode_snapshot_message(
                                            {{f.identity, 1}, ++sequence, f.terminal.snapshot()}));
        until([&] { return f.document.snapshot().size == size; });
    };
    const auto hover = [&](QPointF global) {
        QHoverEvent event(QEvent::HoverMove, QPointF(10, 10), global, QPointF(10, 10));
        QCoreApplication::sendEvent(&surface, &event);
    };
    const std::vector<lapis::session::TerminalSize> claim{desk};
    shown(desk);
    hover(QPointF(200, 200));
    require(resize_frames(peer).empty(), "The desktop's own size needs no claim");
    shown(phone);
    hover(QPointF(200, 200));
    require(resize_frames(peer).empty(), "A resting pointer claimed the size");
    hover(QPointF(210, 200));
    require(resize_frames(peer) == claim, "Moving the pointer did not claim the size");
    hover(QPointF(220, 200));
    require(resize_frames(peer).empty(), "One size shown was claimed twice");
    shown(desk);
    shown(phone);
    lapis::desktop::test::activate_test_window(window);
    until([&] { return window.isActive(); });
    require(resize_frames(peer) == claim, "Activating the window did not claim the size");
    shown(desk);
    shown(phone);
    surface.setDocument(nullptr);
    surface.setDocument(&f.document);
    require(resize_frames(peer) == claim, "Showing the agent on the stage did not claim the size");
}

// A stage that eases to a new width (the sidebar sliding) holds the agent's
// grid and sends the final size once; an unheld stage sends each new grid.
void held_resize_sends_once() {
    Fixture f;
    QQuickWindow window;
    // Tall enough that the screen's width, not its height, sets its scale.
    window.setGeometry(100, 100, 900, 1200);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(900, 1200));
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer);
    f.screen(peer);
    static_cast<void>(resize_frames(peer));
    const auto grid = [&] {
        const auto size = surface.gridSize();
        return lapis::session::TerminalSize{static_cast<std::uint16_t>(size.width()),
                                            static_cast<std::uint16_t>(size.height())};
    };
    // Eighteen frames of a 296 px slide, as the stage's width eases.
    const auto slide = [&](qreal from, qreal to) {
        for (int frame = 1; frame <= 18; ++frame) {
            const qreal t = frame / 18.0;
            const qreal eased = 1 - (1 - t) * (1 - t) * (1 - t);
            surface.setWidth(from + (to - from) * eased);
            QCoreApplication::processEvents();
        }
    };
    slide(900, 604);
    const auto unheld = resize_frames(peer);
    require(unheld.size() > 5, "An unheld stage did not follow its width");
    require(unheld.back() == grid(), "An unheld stage did not end at its grid");

    // The screen's scale shows in the cursor's height.
    const auto cursor_height = [&] {
        return surface.inputMethodQuery(Qt::ImCursorRectangle).toRectF().height();
    };
    const auto narrow_cursor = cursor_height();
    surface.setHoldResize(true);
    surface.setHoldScreen(true);
    slide(604, 900);
    require(resize_frames(peer).empty(), "A held stage resized the agent while it slid");
    require(cursor_height() == narrow_cursor, "A held screen zoomed its glyphs with the stage");
    require(surface.gridSize().width() > static_cast<int>(unheld.back().columns),
            "A held stage did not track the grid it will request");
    surface.setHoldResize(false);
    const std::vector<lapis::session::TerminalSize> once{grid()};
    require(resize_frames(peer) == once, "Releasing the hold did not send the final size once");
    require(cursor_height() == narrow_cursor, "The screen's hold ended with the size's");
    surface.setHoldScreen(false);
    require(cursor_height() != narrow_cursor, "Releasing the screen kept the held layout");
    surface.setHoldResize(true);
    surface.setHoldResize(false);
    require(resize_frames(peer).empty(), "Releasing an unchanged hold resized the agent");
}

// Links are found across the rows they wrap onto, without sentence punctuation.
void links_follow_wrapped_rows() {
    lapis::session::Terminal terminal({20, 3});
    terminal.feed("see https://example.com/a_very_long/path. ok");
    const auto snapshot = terminal.snapshot();
    const QString expected = QStringLiteral("https://example.com/a_very_long/path");
    require(lapis::desktop::terminal_url_at(snapshot, 6, 0) == expected,
            "Link was not found on its first row");
    require(lapis::desktop::terminal_url_at(snapshot, 5, 1) == expected,
            "Link was not followed from its wrapped row");
    require(lapis::desktop::terminal_url_at(snapshot, 1, 0).isEmpty() &&
                lapis::desktop::terminal_url_at(snapshot, 2, 2).isEmpty(),
            "Plain text was treated as a link");

    lapis::session::Terminal spoof({40, 2});
    spoof.feed("https://example.com\x1b[8m.evil.example/path\x1b[0m ok");
    const auto spoof_snapshot = spoof.snapshot();
    const QString visible_url = QStringLiteral("https://example.com");
    require(lapis::desktop::terminal_url_at(spoof_snapshot, 0, 0) == visible_url,
            "Invisible link text changed the URL offered to the user");
    require(lapis::desktop::terminal_url_at(spoof_snapshot, 20, 0).isEmpty(),
            "An invisible cell was treated as part of a visible link");

    lapis::session::Terminal zero_width({40, 2});
    zero_width.feed("https://example.com\xE2\x80\x8B/ ok");
    require(lapis::desktop::terminal_url_at(zero_width.snapshot(), 0, 0).isEmpty(),
            "A zero-width format character was allowed in an opened URL");

    using lapis::desktop::TerminalLink;
    using lapis::desktop::TerminalMatch;
    const auto wrapped = lapis::desktop::terminal_link_at(snapshot, 5, 1);
    require(wrapped && wrapped->kind == TerminalLink::Kind::url &&
                wrapped->cells == std::vector<TerminalMatch>({{0, 4, 19}, {1, 0, 19}}),
            "A wrapped link did not cover its cells on both rows");
    // Words are paths to check: Claude Code's Update(docs/a.md), a line
    // number after a file, and sentence punctuation after a path.
    lapis::session::Terminal words({40, 3});
    words.feed("Update(docs/a.md) at src/x.cpp:12:3\r\nsee ~/notes. ok");
    const auto update = lapis::desktop::terminal_link_at(words.snapshot(), 10, 0);
    require(update && update->kind == TerminalLink::Kind::path && update->text == "docs/a.md" &&
                update->cells == std::vector<TerminalMatch>({{0, 7, 15}}),
            "A path in brackets was not found as a path");
    const auto located = lapis::desktop::terminal_link_at(words.snapshot(), 22, 0);
    require(located && located->text == "src/x.cpp" && located->line == 12,
            "A file's line number was not taken apart from it");
    const auto home = lapis::desktop::terminal_link_at(words.snapshot(), 5, 1);
    require(home && home->text == "~/notes", "Sentence punctuation stayed on a path");
    require(!lapis::desktop::terminal_link_at(words.snapshot(), 3, 1),
            "A space was taken for a link");

    QTemporaryDir folder;
    require(folder.isValid() && QDir(folder.path()).mkpath(QStringLiteral("sub")),
            "Link folder failed");
    QFile image(QDir(folder.path()).filePath(QStringLiteral("shot.png")));
    require(image.open(QIODevice::WriteOnly) && image.write("png") == 3, "Link file failed");
    image.close();
    const auto same = [](const QString& a, const QString& b) {
        return !a.isEmpty() && QFileInfo(a).canonicalFilePath() == QFileInfo(b).canonicalFilePath();
    };
    using lapis::desktop::resolve_terminal_path;
    require(
        same(resolve_terminal_path(QStringLiteral("shot.png"), folder.path()), image.fileName()) &&
            same(resolve_terminal_path(QStringLiteral("./sub"), folder.path()),
                 QDir(folder.path()).filePath(QStringLiteral("sub"))) &&
            same(resolve_terminal_path(image.fileName(), {}), image.fileName()) &&
            same(resolve_terminal_path(QStringLiteral("~"), {}), QDir::homePath()),
        "An existing path did not resolve");
    require(resolve_terminal_path(QStringLiteral("missing.png"), folder.path()).isEmpty() &&
                resolve_terminal_path(QStringLiteral("shot.png"), {}).isEmpty(),
            "A missing path, or a relative one with no folder, resolved");
}

// Holding Command over a link or an existing file underlines it and shows a
// hand; releasing Command or moving off clears it; Command-click opens it.
void command_links_open() {
    Fixture f;
    QFile image(QDir(f.directory.path()).filePath(QStringLiteral("shot.png")));
    require(image.open(QIODevice::WriteOnly) && image.write("png") == 3, "Link file failed");
    image.close();
    QQuickWindow window;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    // These fixed-grid input fixtures do not implement service resize replies.
    // Real resize/history ordering is exercised by the connection and UI cases.
    surface.setHoldResize(true);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    LinkReceiver receiver;
    QStringList opened;
    QObject::connect(&surface, &lapis::desktop::TerminalSurface::linkOpened,
                     [&opened](const QString& target) { opened.append(target); });
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer);
    f.screen(peer);
    lapis::session::Terminal screen({40, 4});
    screen.feed("open shot.png or https://example.com/a now");
    peer.send(wire::Kind::snapshot,
              wire::encode_snapshot_message({{f.identity, 1}, 2, screen.snapshot()}));
    until([&] { return f.document.snapshot().size.columns == 40; });
    window.show();
    until([&] { return window.isExposed(); });
#ifdef Q_OS_MACOS
    const auto held = Qt::MetaModifier;
    const auto key = Qt::Key_Meta;
#else
    const auto held = Qt::ControlModifier;
    const auto key = Qt::Key_Control;
#endif
    const auto at = [&](int column) { return surface.cellRect(column, 0).center(); };
    const auto hover = [&](QPointF position, Qt::KeyboardModifiers modifiers) {
        QHoverEvent event(QEvent::HoverMove, position, surface.mapToGlobal(position), position,
                          modifiers);
        QCoreApplication::sendEvent(&surface, &event);
    };
    const auto same = [](const QString& a, const QString& b) {
        return !a.isEmpty() && QFileInfo(a).canonicalFilePath() == QFileInfo(b).canonicalFilePath();
    };
    hover(at(7), Qt::NoModifier);
    require(surface.hoveredLink().isEmpty(), "A path was underlined without Command");
    hover(at(7), held);
    require(same(surface.hoveredLink(), image.fileName()) &&
                surface.cursor().shape() == Qt::PointingHandCursor,
            "Command over an existing file did not underline it");
    hover(at(1), held);
    require(surface.hoveredLink().isEmpty() && surface.cursor().shape() != Qt::PointingHandCursor,
            "A word naming no file was underlined");
    hover(at(20), held);
    require(surface.hoveredLink() == QStringLiteral("https://example.com/a"),
            "Command over a web link did not underline it");
    QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
    QCoreApplication::sendEvent(&surface, &release);
    require(surface.hoveredLink().isEmpty(), "Releasing Command left the link underlined");
    const auto click = [&](QPointF position) {
        const auto scene = surface.mapToScene(position);
        QMouseEvent press(QEvent::MouseButtonPress, scene, scene, surface.mapToGlobal(position),
                          Qt::LeftButton, Qt::LeftButton, held);
        QCoreApplication::sendEvent(&window, &press);
        QMouseEvent up(QEvent::MouseButtonRelease, scene, scene, surface.mapToGlobal(position),
                       Qt::LeftButton, Qt::NoButton, held);
        QCoreApplication::sendEvent(&window, &up);
    };
    click(at(7));
    click(at(20));
    click(at(1));
    require(opened.size() == 2 && same(opened[0], image.fileName()) &&
                opened[1] == QStringLiteral("https://example.com/a"),
            "Command-click did not open the file and the link, and only those");
    require(receiver.urls.size() == 2 && receiver.urls[0].isLocalFile() &&
                same(receiver.urls[0].toLocalFile(), image.fileName()),
            "Command-click did not reach the OS URL dispatcher");
    QFile replacement_file(QDir(f.directory.path()).filePath(QStringLiteral("invalid\uFFFD")));
    require(replacement_file.open(QIODevice::WriteOnly) && replacement_file.write("x") == 1,
            "Replacement-character link fixture failed");
    replacement_file.close();
    const auto replacement_uri = QUrl::fromLocalFile(replacement_file.fileName()).toEncoded();
    auto invalid_uri = replacement_uri;
    invalid_uri.replace("%EF%BF%BD", "%FF");
    require(invalid_uri != replacement_uri, "Invalid UTF-8 fixture was not encoded");
    // Real OSC 8 output, including a file URI whose visible label names no path.
    lapis::session::Terminal labeled({40, 4});
    const auto file_uri = QUrl::fromLocalFile(image.fileName()).toEncoded();
    labeled.feed("\x1b]8;;https://example.com/destination\x1b\\docs\x1b]8;;\x1b\\ ");
    labeled.feed(std::string("\x1b]8;;") + file_uri.toStdString() + "\x1b\\image\x1b]8;;\x1b\\ ");
    labeled.feed(
        "www.example.com\r\n\x1b]8;;javascript:alert(1)\x1b\\https://example.com\x1b]8;;\x1b\\");
    labeled.feed(std::string("\r\n\x1b]8;;") + invalid_uri.toStdString() +
                 "\x1b\\bad\x1b]8;;\x1b\\ ");
    labeled.feed(std::string("\x1b]8;;") + replacement_uri.toStdString() +
                 "\x1b\\valid\x1b]8;;\x1b\\");
    peer.send(wire::Kind::snapshot,
              wire::encode_snapshot_message({{f.identity, 1}, 3, labeled.snapshot()}));
    until([&] { return f.document.snapshot().hyperlinks.size() == 5; });
    hover(at(1), held);
    require(surface.hoveredLink() == QStringLiteral("https://example.com/destination"),
            "Labeled link hover did not expose its actual destination");
    click(at(1));
    click(at(7));
    click(at(14));
    click(surface.cellRect(3, 1).center());
    require(opened.size() == 5 && receiver.urls.size() == 5 &&
                opened[2] == QStringLiteral("https://example.com/destination") &&
                same(opened[3], image.fileName()) &&
                opened[4] == QStringLiteral("https://www.example.com"),
            "Labeled/web/file links did not dispatch, or an unsupported target dispatched");
    click(surface.cellRect(1, 2).center());
    require(opened.size() == 5 && receiver.urls.size() == 5,
            "Invalid UTF-8 OSC 8 URI dispatched a different local filename");
    hover(surface.cellRect(1, 2).center(), held);
    require(surface.hoveredLink().isEmpty(), "Invalid UTF-8 OSC 8 URI exposed a hover target");
    click(surface.cellRect(5, 2).center());
    require(opened.size() == 6 && receiver.urls.size() == 6 &&
                same(opened.back(), replacement_file.fileName()),
            "A valid encoded replacement-character filename did not open");
    require(text_frames(peer).isEmpty(), "Command-click sent input to the agent");
}
// A next prompt offered at the cursor, with the Tab flow on: drawn there and
// seen once; Tab and Option-Tab only type it, never pressing Return; typing
// keeps it and is counted; Tab with nothing offered and nothing typed since
// arriving or the last Return asks for the next agent, while Tab after typing
// goes to the agent.
std::vector<wire::Frame> suggestion_operations(Peer& peer, std::size_t count) {
    std::vector<wire::Frame> found;
    until([&] {
        peer.bytes += peer.socket->readAll();
        wire::Frame frame;
        while (wire::take_frame(peer.bytes, frame)) {
            if (frame.kind == wire::Kind::paste_request) {
                const auto request = wire::decode_paste_request(frame.payload);
                peer.send(
                    wire::Kind::paste_result,
                    wire::encode_paste_result({request.attachment, request.request_id, true, {}}));
                // Keep the actual request, including submit and its identity.
                // This fixture never fabricates a paste or Return frame.
                found.push_back(frame);
            } else if (frame.kind != wire::Kind::resize) {
                found.push_back(frame);
            }
        }
        return found.size() >= count;
    });
    settle(); // Let the correlated admission receipt reach the view.
    return found;
}

QRect pixelDifferenceBounds(const QImage& first, const QImage& second) {
    require(first.size() == second.size(), "Compared frames have different dimensions");
    QRect changed;
    for (int y = 0; y < first.height(); ++y)
        for (int x = 0; x < first.width(); ++x)
            if (first.pixel(x, y) != second.pixel(x, y))
                changed |= QRect(x, y, 1, 1);
    return changed;
}

// These emitted signals exercise the real connection/lifetime boundary, not
// GPU presentation. suggestions() below separately waits for actual rendering.
void presentation_callback_lifetime() {
    class CountedSurface final : public lapis::desktop::TerminalSurface {
      public:
        using TerminalSurface::TerminalSurface;
        int meta_calls{};

      protected:
        bool event(QEvent* event) override {
            if (event->type() == QEvent::MetaCall)
                ++meta_calls;
            return TerminalSurface::event(event);
        }
    };
    QQuickWindow first, second;
    {
        CountedSurface quiet(first.contentItem());
        QCoreApplication::sendPostedEvents(&quiet, QEvent::MetaCall);
        quiet.meta_calls = 0;
        std::jthread producer([&] {
            for (int i = 0; i < 1000; ++i)
                emit first.frameSwapped();
        });
        producer.join();
        QCoreApplication::sendPostedEvents(&quiet, QEvent::MetaCall);
        require(quiet.meta_calls == 0, "A surface without an offer queued work for every frame");
    }
    std::jthread producer([&](const std::stop_token& stop) {
        while (!stop.stop_requested()) {
            emit first.frameSwapped();
            emit second.frameSwapped();
            std::this_thread::yield();
        }
    });
    for (int i = 0; i < 1000; ++i) {
        auto item = std::make_unique<lapis::desktop::TerminalSurface>(first.contentItem());
        item->setParentItem(second.contentItem());
        item.reset();
    }
    producer.request_stop();
    producer.join();
}

// The suggestion contract is one chronological narrative: presentation, Tab
// ownership, rebounding, and reoffer each depend on the preceding state.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void suggestions() {
    Fixture f;
    QQuickWindow window, rebound;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    surface.setHoldResize(true);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer, 1, true);
    f.screen(peer);
    window.show();
    until([&] { return window.isExposed(); });
    lapis::desktop::test::activate_test_window(window);
    until([&] { return window.isActive(); });
    settle();
    until([&] {
        surface.forceActiveFocus();
        return surface.hasActiveFocus();
    });
    wait_terminal_focus(surface);
    static_cast<void>(text_frames(peer));
    lapis::session::Terminal wide{{40, 4}};
    wide.feed("> ");
    peer.send(wire::Kind::snapshot,
              wire::encode_snapshot_message({{f.identity, 1}, 2, wide.snapshot()}));
    until([&] { return f.document.snapshot().size.columns == 40; });
    settle();
    std::vector<std::pair<bool, int>> used;
    int seen = 0;
    QObject::connect(&surface, &lapis::desktop::TerminalSurface::suggestionUsed,
                     [&used, &f](const QString& id, const QString&, bool sent, int typed) {
                         require(id == f.document.agentId(), "Suggestion result changed sessions");
                         used.emplace_back(sent, typed);
                     });
    QObject::connect(&surface, &lapis::desktop::TerminalSurface::suggestionSeen,
                     [&seen, &f](const QString& id, const QString&) {
                         require(id == f.document.agentId(),
                                 "Suggestion impression changed sessions");
                         ++seen;
                     });
    // Tab-away is QML's function: here it counts calls and answers `moves`.
    QJSEngine engine;
    engine.globalObject().setProperty(QStringLiteral("calls"), 0);
    engine.globalObject().setProperty(QStringLiteral("moves"), true);
    surface.setTabAway(
        engine.evaluate(QStringLiteral("(function() { calls += 1; return moves; })")));
    const auto calls = [&engine] {
        return engine.globalObject().property(QStringLiteral("calls")).toInt();
    };
    const auto frames = [&peer](std::size_t count) { return suggestion_operations(peer, count); };
    const auto nothing_sent = [&frames] {
        settle();
        return frames(0).empty();
    };
    const auto payload = [](const wire::Frame& frame) {
        return frame.kind == wire::Kind::paste_request
                   ? wire::decode_paste_request(frame.payload).text
                   : wire::decode_control(frame.payload).payload;
    };
    const auto paste_is = [](const wire::Frame& frame, const QByteArray& text, bool submit) {
        if (frame.kind != wire::Kind::paste_request)
            return false;
        const auto request = wire::decode_paste_request(frame.payload);
        return request.text == text && request.submit == submit;
    };
    const auto is_key = [&payload](const wire::Frame& frame, lapis::session::TerminalKey key) {
        return frame.kind == wire::Kind::key &&
               static_cast<unsigned char>(payload(frame).at(0)) == static_cast<unsigned char>(key);
    };
    const auto press = [&surface](int key, Qt::KeyboardModifiers modifiers, const QString& text) {
        QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
        QCoreApplication::sendEvent(&surface, &event);
    };

    // Without the Tab flow (a shell, or a CLI lapis does not guess for) Tab
    // is the program's.
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    auto typed = frames(1);
    require(is_key(typed[0], lapis::session::TerminalKey::tab) && calls() == 0,
            "Tab was taken without the Tab flow");
    surface.setTabFlow(true);

    // Drawn dim on the cursor's row only, after the cursor.
    const auto plain = window.grabWindow();
    surface.setSuggestionKey(QStringLiteral("a:1"));
    surface.setSuggestion(QStringLiteral("go now"));
    settle();
    const auto shown = window.grabWindow();
    const auto changed = pixelDifferenceBounds(plain, shown);
    require(!changed.isEmpty() && changed.height() <= shown.height() / 4 &&
                changed.left() > shown.width() / 40,
            "The suggestion was not drawn on the cursor's row after the cursor");
    require(seen == 1, "The suggestion on screen was not reported seen");

    // Rebinding disconnects the old window's frame signal, so the emit below
    // exercises that disconnect; the epoch guard inside the bridge covers only
    // a callback already in flight across the rebind, which a single-threaded
    // probe cannot reach. Probe public Tab before a draw, then use a new
    // offer's seen event to await actual presentation.
    rebound.setGeometry(100, 100, 640, 360);
    rebound.show();
    lapis::desktop::test::activate_test_window(rebound);
    until([&] { return rebound.isActive() && rebound.isExposed(); });
    surface.setParentItem(rebound.contentItem());
    surface.forceActiveFocus();
    until([&] {
        if (!rebound.isActive())
            lapis::desktop::test::activate_test_window(rebound);
        return rebound.isActive() && rebound.isExposed() && surface.hasActiveFocus();
    });
    emit window.frameSwapped(); // The disconnected old window authorizes nothing.
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(paste_is(typed[0], "go now", false),
            "The previous window authorized an unpresented rebound suggestion");
    surface.setSuggestionKey(QStringLiteral("rebind:b"));
    surface.setSuggestion(QStringLiteral("go now"));
    until(
        [&] {
            if (!rebound.isActive())
                lapis::desktop::test::activate_test_window(rebound);
            rebound.update();
            return rebound.isExposed() && seen == 2;
        },
        std::source_location::current(), 20000);
    require(!rebound.grabWindow().isNull(), "Rebound scene graph produced no frame");
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(paste_is(typed[0], "go now", false),
            "The new window's presented suggestion was submitted or not typed");
    surface.setParentItem(window.contentItem());
    rebound.hide();
    lapis::desktop::test::activate_test_window(window);
    wait_terminal_focus(surface);
    surface.setSuggestionKey(QStringLiteral("rebind:a"));
    surface.setSuggestion(QStringLiteral("go now"));
    window.update();
    until([&] {
        return window.isActive() && window.isExposed() && surface.hasActiveFocus() && seen == 3;
    });
    used.clear();

    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(paste_is(typed[0], "go now", false), "Tab did not type the suggestion without Return");
    require(used == std::vector<std::pair<bool, int>>{{false, 0}} && surface.suggestion().isEmpty(),
            "Tab was not reported as typed");
    // A second Tab sends the typed guess: Return after the admitted paste.
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(calls() == 0 && is_key(typed[0], lapis::session::TerminalKey::enter) &&
                used == std::vector<std::pair<bool, int>>{{false, 0}, {true, 0}},
            "A second Tab did not send the typed guess");
    // The prompt is empty again, so Tab moves on.
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    require(calls() == 1 && nothing_sent(), "Tab after sending did not move to the next agent");
    engine.globalObject().setProperty(QStringLiteral("moves"), false);
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(calls() == 2 && is_key(typed[0], lapis::session::TerminalKey::tab),
            "With nowhere to go Tab was not the program's");

    // The same words offered again are a new offer, seen again.
    wait_terminal_focus(surface);
    surface.setSuggestionKey(QStringLiteral("a:2"));
    surface.setSuggestion(QStringLiteral("go now"));
    until([&] {
        if (!window.isActive())
            lapis::desktop::test::activate_test_window(window);
        window.update();
        return window.isExposed() && surface.hasActiveFocus() && seen == 4;
    });
    require(seen == 4, "A new offer with the same words was not seen again");

    // Typing is not a refusal: the suggestion stays, and what was typed first
    // (here "no", then Command-Delete) is counted when Tab takes it.
    surface.setSuggestion(QStringLiteral("status?"));
    settle();
    press(Qt::Key_N, Qt::NoModifier, QStringLiteral("n"));
    press(Qt::Key_O, Qt::NoModifier, QStringLiteral("o"));
    press(Qt::Key_Backspace, Qt::MetaModifier, {});
    typed = frames(3);
    require(surface.suggestion() == QLatin1String("status?"), "Typing withdrew the suggestion");
    press(Qt::Key_C, Qt::MetaModifier, QStringLiteral("c"));
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(paste_is(typed[0], "status?", false) && !used.empty() &&
                used.back() == std::pair{false, 3},
            "Tab after typing did not type it, counting three keys typed first");

    // Editing right after Tab follows the typed guess, never before it.
    surface.setSuggestion(QStringLiteral("rerun"));
    settle();
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    press(Qt::Key_S, Qt::NoModifier, QStringLiteral("s"));
    typed = frames(2);
    require(paste_is(typed[0], "rerun", false) && payload(typed[1]) == QByteArray("s") &&
                nothing_sent(),
            "Later typing was interleaved before the typed guess");
    // Tab, then Tab again before the service admitted the first: Return
    // still follows the paste, never ahead of it.
    press(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
    typed = frames(1);
    surface.setSuggestion(QStringLiteral("ship it"));
    settle();
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    surface.setSuggestion(QStringLiteral("ship it")); // A binding re-push, not a new offer.
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(2);
    require(paste_is(typed[0], "ship it", false) &&
                is_key(typed[1], lapis::session::TerminalKey::enter) && nothing_sent() &&
                used ==
                    std::vector<std::pair<bool, int>>{
                        {false, 0}, {true, 0}, {false, 3}, {false, 0}, {false, 0}, {true, 0}},
            "A quick second Tab did not send after the typed guess");

    // A fresh offer has not been presented yet: Tab may fill it, but must not
    // submit text the person could not have read in a completed frame.
    surface.setSuggestion(QStringLiteral("not yet drawn"));
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(paste_is(typed[0], "not yet drawn", false) && !used.empty() &&
                used.back() == std::pair{false, 0} && nothing_sent(),
            "An unpresented suggestion was submitted");

    // A suggestion that does not show whole is typed the same way.
    const QString longer(60, QLatin1Char('w'));
    surface.setSuggestion(longer);
    settle();
    lapis::session::Terminal expanded{{100, 4}};
    expanded.feed("> ");
    // The live snapshot now fits the whole text, but the last presented
    // frame still showed it elided. Input must follow that presented frame.
    f.document.applySnapshot(expanded.snapshot());
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(paste_is(typed[0], longer.toUtf8(), false) && !used.empty() &&
                used.back() == std::pair{false, 0} && nothing_sent(),
            "A suggestion not shown whole was submitted");

    // Focus owns the later Return even when paste admission races it: an
    // unfocused surface keeps the admitted guess armed instead of sending Enter.
    surface.setSuggestion(QStringLiteral("focus race"));
    settle();
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    std::optional<wire::Frame> paste_request;
    until([&] {
        peer.bytes += peer.socket->readAll();
        wire::Frame frame;
        while (wire::take_frame(peer.bytes, frame)) {
            if (frame.kind == wire::Kind::paste_request)
                paste_request = frame;
        }
        return paste_request.has_value();
    });
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    QQuickItem other_focus(window.contentItem());
    other_focus.forceActiveFocus();
    until([&] { return !surface.hasActiveFocus(); });
    if (!paste_request.has_value()) {
        require(false, "the terminal asked to paste the admitted guess");
        return;
    }
    const auto delayed = wire::decode_paste_request(paste_request->payload);
    peer.send(wire::Kind::paste_result,
              wire::encode_paste_result({delayed.attachment, delayed.request_id, true, {}}));
    require(nothing_sent(), "An unfocused terminal submitted an admitted suggestion");
    surface.forceActiveFocus();
    wait_terminal_focus(surface);
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(is_key(typed[0], lapis::session::TerminalKey::enter),
            "A refocused terminal did not send its still-armed suggestion");
    used.clear();

    // A pending request (a permission dialog) is never answered by Tab. It may
    // ask the attention queue for a destination, but with none it is consumed
    // and the typed guess stays armed.
    engine.globalObject().setProperty(QStringLiteral("moves"), true);
    surface.setDocument(nullptr);
    surface.setDocument(&f.document);
    surface.forceActiveFocus();
    surface.setSuggestion(QStringLiteral("yes do it"));
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(paste_is(typed[0], "yes do it", false),
            "Tab did not type the suggestion before the request arrived");
    require(f.document.addFixtureRequest(QStringLiteral("r1"), QStringLiteral("rm -rf")),
            "Fixture request was not added");
    const int before = calls();
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    require(nothing_sent() && calls() == before + 1 && surface.suggestion().isEmpty(),
            "Tab answered a pending request with the suggestion");
    require(f.document.resolveFixtureRequest(QStringLiteral("r1")), "Fixture request stayed");
    engine.globalObject().setProperty(QStringLiteral("moves"), false);
    require(f.document.addFixtureRequest(QStringLiteral("r2"), QStringLiteral("sudo rm")),
            "Second fixture request was not added");
    const int before_held = calls();
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    require(nothing_sent() && calls() == before_held + 1,
            "Tab reached a permission dialog when no destination waited");
    require(f.document.resolveFixtureRequest(QStringLiteral("r2")),
            "Second fixture request stayed");
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(is_key(typed[0], lapis::session::TerminalKey::enter),
            "A request did not preserve the typed guess for its later Tab");
    engine.globalObject().setProperty(QStringLiteral("moves"), true);
    surface.setSuggestion({});

    // Option-Tab types it too. An edit after it ends the double Tab: Tab is
    // then the program's, and after Return it moves on again.
    surface.setSuggestion(QStringLiteral("rerun it"));
    press(Qt::Key_Tab, Qt::AltModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(typed.size() == 1 && paste_is(typed[0], "rerun it", false) && !used.empty() &&
                used.at(used.size() - 1) == std::pair{false, 0},
            "Option-Tab did not only type the suggestion");
    const int after_fill = calls();
    press(Qt::Key_S, Qt::NoModifier, QStringLiteral("s"));
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(2);
    require(payload(typed[0]) == QByteArray("s") &&
                is_key(typed[1], lapis::session::TerminalKey::tab) && calls() == after_fill,
            "Tab after editing the typed guess did not reach the agent");

    // A dropped file pastes into the prompt and therefore edits the typed
    // guess: a later Tab must not submit the combined line for the person.
    surface.setSuggestion(QStringLiteral("run tests"));
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(paste_is(typed[0], "run tests", false), "Tab did not type the offered guess");
    require(surface.pasteText(QStringLiteral(" '/tmp/result.txt'")), "Fixture paste refused");
    typed = frames(1);
    require(payload(typed[0]) == QByteArray(" '/tmp/result.txt'"),
            "The dropped-file paste did not reach the prompt");
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    typed = frames(1);
    require(is_key(typed[0], lapis::session::TerminalKey::tab),
            "Tab submitted a guess after an intervening paste");
    press(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r"));
    typed = frames(1);
    require(is_key(typed[0], lapis::session::TerminalKey::enter), "Return did not reach the agent");
    press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    require(calls() == after_fill + 1 && nothing_sent(),
            "Tab after Return did not move to the next agent");
}

void long_pastes() {
    Fixture f;
    QQuickWindow window;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    surface.setHoldResize(true);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer, 1, true);
    f.screen(peer);
    window.show();
    until([&] { return window.isExposed(); });
    lapis::desktop::test::activate_test_window(window);
    until([&] { return window.isActive(); });
    settle();
    until([&] {
        surface.forceActiveFocus();
        return surface.hasActiveFocus();
    });
    static_cast<void>(text_frames(peer));
    QStringList refusals;
    QObject::connect(&surface, &lapis::desktop::TerminalSurface::pasteRefused,
                     [&refusals](const QString& reason) { refusals << reason; });
    QString transcript;
    while (transcript.toUtf8().size() <= 3 * wire::max_input_bytes)
        transcript += QStringLiteral("speaker 界: a line with an escape \x1b[31m in it\n");
    const auto utf8 = transcript.toUtf8();
    require(surface.pasteText(transcript), "Expected a supported long paste to be submitted");
    auto packet = peer.read();
    require(packet.kind == wire::Kind::paste_request, "A paste must be one complete request");
    auto request = wire::decode_paste_request(packet.payload);
    require(request.text == utf8 && !request.submit, "The desktop must retain raw paste bytes");
    peer.send(wire::Kind::paste_result,
              wire::encode_paste_result({request.attachment, request.request_id, true, {}}));
    settle();
    f.terminal.feed("\x1b[?2004h");
    peer.send(wire::Kind::snapshot,
              wire::encode_snapshot_message({{f.identity, 1}, 2, f.terminal.snapshot()}));
    until([&] { return f.document.snapshot().bracketed_paste; });
    require(surface.pasteText(transcript),
            "Expected raw long paste even with bracketed mode advertised");
    packet = peer.read();
    auto later = wire::decode_paste_request(packet.payload);
    require(later.request_id > request.request_id && later.text == utf8,
            "Each paste has a new ID and service-owned encoding");
    peer.send(wire::Kind::paste_result,
              wire::encode_paste_result({later.attachment, later.request_id, false,
                                         QStringLiteral("fixture queue full")}));
    until([&] { return !refusals.isEmpty(); });
    require(refusals.back() == QStringLiteral("fixture queue full") && f.document.inputReady(),
            "Service refusal must be visible without losing the connection");
    const auto submit = f.document.sendPasteAndSubmit("go");
    require(submit != 0, "Combined paste and submit needs an admitted request ID");
    const auto combined = wire::decode_paste_request(peer.read().payload);
    require(combined.submit && combined.request_id == submit && combined.text == "go",
            "Submit belongs to the same paste request");
    peer.send(wire::Kind::paste_result,
              wire::encode_paste_result({combined.attachment, submit, true, {}}));
    settle();
    refusals.clear();
    const QString tooLong(static_cast<qsizetype>(wire::max_paste_bytes) + 1, QLatin1Char('x'));
    require(!surface.pasteText(tooLong), "An oversized paste was accepted");
    require(refusals.size() == 1 &&
                refusals.front().startsWith(
                    QStringLiteral("This paste is 961 KiB; lapis pastes up to 960 KiB at a time.")),
            "Size refusal must state its real binary-byte limit");
    require(text_frames(peer).isEmpty(), "A refused paste sent part of itself");
    require(!surface.pasting(), "A refused paste kept input ownership");
    refusals.clear();
    require(surface.pasteText(QStringLiteral("pending")),
            "Expected a pending paste before disconnect");
    require(peer.read().kind == wire::Kind::paste_request, "Pending paste request missing");
    peer.socket->abort();
    until([&] { return !refusals.isEmpty(); });
    require(!refusals.empty() && refusals.back().contains(QStringLiteral("unknown")) &&
                !f.document.inputReady(),
            "Lost paste receipt must report uncertainty without replay");
}

// Refused input must fail visibly: a keystroke dropped because the session
// is not ready and a paste the surface refuses both report a machine-
// readable reason, and neither one writes a byte to the PTY.
void refused_input_is_reported() {
    Fixture f;
    QQuickWindow window;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    surface.setHoldResize(true);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer);
    f.screen(peer);
    window.show();
    until([&] { return window.isExposed(); });
    lapis::desktop::test::activate_test_window(window);
    until([&] { return window.isActive(); });
    settle();
    until([&] {
        surface.forceActiveFocus();
        return surface.hasActiveFocus();
    });
    static_cast<void>(text_frames(peer));

    // The session stops taking input while the surface itself stays ready:
    // a keystroke now has nowhere to go.
    f.document.setConnection(QStringLiteral("disconnected"), false);
    settle();
    require(!f.document.inputReady(), "The fixture session still takes input");

    QStringList reasons;
    QObject::connect(&surface, &lapis::desktop::TerminalSurface::inputRefused,
                     [&reasons](const QString& reason) { reasons << reason; });
    const auto press = [&surface](int key, Qt::KeyboardModifiers modifiers, const QString& text) {
        QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
        QCoreApplication::sendEvent(&surface, &event);
    };
    // Report every refusal, so the two reasons can be told apart.
    surface.setRefusalIntervalForTesting(0);

    const auto before = reasons.size();
    press(Qt::Key_S, Qt::NoModifier, QStringLiteral("s"));
    require(reasons.size() > before && reasons.back() == QStringLiteral("not-ready"),
            "A keystroke dropped while the session was not ready did not report why");
    require(text_frames(peer).isEmpty(), "A refused keystroke still reached the PTY");

    // Text composed through the IME is refused the same way.
    const auto composed = reasons.size();
    composition(surface, {}, QStringLiteral("✓"));
    require(reasons.size() > composed && reasons.back() == QStringLiteral("not-ready"),
            "A dropped IME commit did not report why");
    require(text_frames(peer).isEmpty(), "A refused IME commit still reached the PTY");

    const auto pasted = reasons.size();
    require(!surface.pasteText(QStringLiteral("hello")), "A refused paste was accepted");
    require(reasons.size() > pasted && reasons.back() == QStringLiteral("paste-refused"),
            "A refused paste did not report why");
    require(text_frames(peer).isEmpty(), "A refused paste still reached the PTY");

    // The shipped interval coalesces a burst: the first refusal is reported
    // at once, and the ones inside the interval after it stay quiet. The
    // interval is measured from the last reported refusal, so that one is
    // waited out before the burst starts.
    surface.setRefusalIntervalForTesting(lapis::desktop::TerminalSurface::refusal_interval_ms);
    const auto wait_out_the_interval = [&] {
        QElapsedTimer clock;
        clock.start();
        until(
            [&] { return clock.elapsed() > lapis::desktop::TerminalSurface::refusal_interval_ms; });
    };
    wait_out_the_interval();
    reasons.clear();
    press(Qt::Key_S, Qt::NoModifier, QStringLiteral("s"));
    const auto reported = reasons.size();
    require(reported > 0 && reasons.back() == QStringLiteral("not-ready"),
            "The first refusal of a burst was not reported at once");
    press(Qt::Key_S, Qt::NoModifier, QStringLiteral("s"));
    require(!surface.pasteText(QStringLiteral("hello")), "A refused paste was accepted");
    require(reasons.size() == reported, "Refusals inside the interval reported again");
    require(text_frames(peer).isEmpty(), "A refused burst still reached the PTY");

    // The next refusal after the interval reports again.
    wait_out_the_interval();
    press(Qt::Key_S, Qt::NoModifier, QStringLiteral("s"));
    require(reasons.size() > reported && reasons.back() == QStringLiteral("not-ready"),
            "A refusal after the interval did not report again");
    require(text_frames(peer).isEmpty(), "A refused keystroke still reached the PTY");
}

// The visual view's composer: a paste with no Return (typeText), control
// chords as their exact bytes (sendKeys), never Control-C or Control-D, and
// the screen read without the faint placeholder an input box shows.
void composer_keys() {
    Fixture f;
    QQuickWindow window;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    surface.setHoldResize(true);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer, 1, true);
    f.screen(peer);
    window.show();
    until([&] { return window.isExposed(); });
    lapis::desktop::test::activate_test_window(window);
    until([&] { return window.isActive(); });
    settle();
    static_cast<void>(text_frames(peer));
    require(surface.typeText(QStringLiteral("hold this")), "typeText was refused");
    auto packet = peer.read();
    require(packet.kind == wire::Kind::paste_request, "typeText must be one paste request");
    const auto typed = wire::decode_paste_request(packet.payload);
    require(typed.text == "hold this" && !typed.submit, "typeText must paste with no Return");
    peer.send(wire::Kind::paste_result,
              wire::encode_paste_result({typed.attachment, typed.request_id, true, {}}));
    settle();
    require(surface.submitText(QStringLiteral("go")), "submitText was refused");
    const auto submitted = wire::decode_paste_request(peer.read().payload);
    require(submitted.text == "go" && submitted.submit, "submitText must paste with Return");
    peer.send(wire::Kind::paste_result,
              wire::encode_paste_result({submitted.attachment, submitted.request_id, true, {}}));
    settle();
    // Each chord goes as its bytes, in order.
    const std::array<QByteArray, 3> chords{QByteArray("\x18\x13"), QByteArray("\x1bm"),
                                           QByteArray("\x15")};
    QByteArray expected;
    for (const auto& chord : chords) {
        require(surface.sendKeys(QString::fromLatin1(chord)), "A chord was refused");
        expected += chord;
    }
    require(text_frames(peer, expected.size()) == expected,
            "Chords must reach the agent as their exact bytes");
    for (const auto* refused : {"\x03", "\x04", "a\x03", "0123456789abcdefg"})
        require(!surface.sendKeys(QString::fromLatin1(refused)),
                "Control-C, Control-D and long text must be refused");
    require(!surface.sendKeys(QString()), "An empty chord must be refused");
    require(text_frames(peer).isEmpty(), "A refused chord sent bytes");
    // A faint placeholder is on the screen but not in the typed rows (the
    // fixture's screen is four columns wide).
    f.terminal.feed("\x1b[2J\x1b[H\xe2\x80\xba \x1b[2mAs\x1b[22m");
    peer.send(wire::Kind::snapshot,
              wire::encode_snapshot_message({{f.identity, 1}, 2, f.terminal.snapshot()}));
    until([&] { return surface.screenLines().value(0) == QStringLiteral("› As"); });
    require(surface.screenLines(true).value(0).trimmed() == QStringLiteral("›"),
            "Typed rows must leave faint text out");
}

// Typing returns a scrolled-back full-screen program to its bottom before the
// key, whether it reports the mouse or scrolls with arrow keys, and the
// setting can leave the view where it is.
// A composer message with an @ mention (an attachment) against a stand-in for
// Claude Code 2.1.323 as it behaved under tmux: a Return arriving with or just
// after a paste that names a file is lost, and a mention at the cursor opens
// the file completion, which takes the next Return. The message is submitted
// exactly once: the paste with a space after the mention, then one Return of
// its own once the paste has settled.
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void composer_mentions() {
    Fixture f;
    QQuickWindow window;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    surface.setHoldResize(true);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer, 1, true);
    f.screen(peer);
    window.show();
    until([&] { return window.isExposed(); });
    lapis::desktop::test::activate_test_window(window);
    until([&] { return window.isActive(); });
    settle();
    static_cast<void>(text_frames(peer));

    struct StandIn {
        QByteArray box;
        bool menu{};
        QElapsedTimer since_paste;
        int submits{};
        int returns{};
    } cli;
    static const QRegularExpression mention_at_cursor(QStringLiteral(R"((?:^|\s)@\S+$)"));
    // Reads what reaches the agent, answers pastes as admitted (`admit`),
    // and plays it on the stand-in until `done`.
    const auto play = [&](const std::function<bool()>& done, bool admit, int ms) {
        QElapsedTimer waited;
        waited.start();
        while (!done() && waited.elapsed() < ms) {
            QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
            peer.bytes += peer.socket->readAll();
            wire::Frame frame;
            while (wire::take_frame(peer.bytes, frame)) {
                if (frame.kind == wire::Kind::paste_request) {
                    const auto request = wire::decode_paste_request(frame.payload);
                    cli.box += request.text;
                    cli.menu = mention_at_cursor.match(QString::fromUtf8(cli.box)).hasMatch();
                    cli.since_paste.start();
                    if (request.submit)
                        ++cli.returns; // the Return in the paste's own write: lost
                    peer.send(wire::Kind::paste_result,
                              wire::encode_paste_result(
                                  {request.attachment, request.request_id, admit, {}}));
                } else if (frame.kind == wire::Kind::key) {
                    const auto key = wire::decode_control(frame.payload).payload;
                    require(static_cast<unsigned char>(key.at(0)) ==
                                static_cast<unsigned char>(lapis::session::TerminalKey::enter),
                            "Only a Return may follow a composer paste");
                    ++cli.returns;
                    if (cli.since_paste.isValid() && cli.since_paste.elapsed() < 50)
                        continue; // too soon after the paste: lost
                    if (cli.menu) {
                        cli.menu = false; // the completion takes it
                        continue;
                    }
                    if (!cli.box.trimmed().isEmpty()) {
                        ++cli.submits;
                        cli.box.clear();
                    }
                }
            }
        }
    };

    const auto message = QStringLiteral("look at this\n\n@/tmp/attachments/pasted-1.png");
    require(lapis::desktop::TerminalSurface::composerWireText(message) == message + u' ' &&
                lapis::desktop::TerminalSurface::composerWireText(QStringLiteral("a@b.c")) ==
                    QStringLiteral("a@b.c") &&
                lapis::desktop::TerminalSurface::composerReturnsLater(message) &&
                !lapis::desktop::TerminalSurface::composerReturnsLater(
                    QStringLiteral("mail me at a@b.c")),
            "A space follows only a mention that ends the text; only a mention sends Return later");
    QElapsedTimer clock;
    clock.start();
    require(surface.submitText(message), "submitText with a mention was refused");
    play([&] { return cli.submits > 0; }, true, 3000);
    const auto took = clock.elapsed();
    play([] { return false; }, true, 600); // nothing more follows
    require(cli.submits == 1 && cli.returns == 1 && cli.box.isEmpty(),
            "A message with a mention must submit exactly once, with one Return");
    require(took >= lapis::desktop::TerminalSurface::composer_return_ms - 20,
            "The Return must wait for the paste to settle");

    // A mention not at the end: the paste unchanged, the Return still later.
    cli = {};
    const auto first = QStringLiteral("@/tmp/attachments/a.png\n\nwhat is this");
    require(surface.submitText(first), "submitText with a leading mention was refused");
    play([&] { return cli.submits > 0; }, true, 3000);
    require(cli.submits == 1 && cli.returns == 1, "A leading mention must submit once");

    // A paste the service did not queue gets no Return.
    cli = {};
    require(surface.submitText(message), "submitText was refused");
    play([] { return false; }, false, 900);
    require(cli.returns == 0 && cli.submits == 0, "An unqueued paste must get no Return");

    // typeText (agy's Alt-M path) gets the space but never a Return.
    cli = {};
    require(surface.typeText(message), "typeText with a mention was refused");
    play([] { return false; }, true, 900);
    require(cli.returns == 0 && cli.box == (message + u' ').toUtf8() && !cli.menu,
            "typeText must paste the mention with a space and no Return");
}

void typing_returns_to_bottom() {
    Fixture f;
    QQuickWindow window;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    surface.setHoldResize(true);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer);
    f.screen(peer);
    window.show();
    wait_terminal_focus(surface);
    static_cast<void>(text_frames(peer));
    surface.setFrameInterval(0);
    const QPointF middle = surface.cellRect(0, 0).center();
    const auto scroll = [&](int angle) {
        QWheelEvent event(middle, surface.mapToGlobal(middle), QPoint(), QPoint(0, angle),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&surface, &event);
    };
    const auto key_of = [](const wire::Frame& frame) {
        require(frame.kind == wire::Kind::key, "Expected a key frame");
        const auto control = wire::decode_control(frame.payload);
        require(control.payload.size() == 2, "Key frame lacked its key and modifiers");
        return static_cast<lapis::session::TerminalKey>(control.payload.at(0));
    };
    const auto typed = [&](const QString& text) {
        QKeyEvent press(QEvent::KeyPress, text.at(0).unicode(), Qt::NoModifier, text);
        QCoreApplication::sendEvent(&surface, &press);
    };
    quint64 sequence = 2;
    const auto alternate_screen = [&](quint8 alternate) {
        auto payload =
            wire::encode_snapshot_message({{f.identity, 1}, ++sequence, f.terminal.snapshot()});
        payload[wire::snapshot_header_bytes + 21] = static_cast<char>(alternate);
        peer.send(wire::Kind::snapshot, payload);
        until([&] {
            return f.document.snapshot().alternate_screen &&
                   f.document.snapshot().accepts_wheel == (alternate == 3);
        });
        static_cast<void>(text_frames(peer));
    };

    f.terminal.feed("\x1b[?1049h");
    alternate_screen(3);
    scroll(240);
    const auto back = peer.read();
    require(back.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(back.payload).payload).steps == 2,
            "Two notches did not reach a screen-reading program");
    typed(QStringLiteral("z"));
    const auto returned = peer.read();
    require(returned.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(returned.payload).payload).steps == -2,
            "Typing did not return the wheel-scrolled program to its bottom");
    require(text_frames(peer, 1) == QByteArray("z"), "The key after the return was lost");

    // A trackpad sends a wheel step per row its pixels cover, not per 120 of
    // angle: 3.5 rows of travel with the angle of a single notch is 3 steps.
    const int row = qRound(surface.cellRect(0, 0).height());
    QPointingDevice touchpad(QStringLiteral("test touchpad"), 1, QInputDevice::DeviceType::TouchPad,
                             QPointingDevice::PointerType::Finger,
                             QInputDevice::Capabilities{QInputDevice::Capability::PixelScroll}, 1,
                             0);
    QWheelEvent trackpad(middle, surface.mapToGlobal(middle), QPoint(0, row * 7 / 2),
                         QPoint(0, 120), Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false,
                         Qt::MouseEventNotSynthesized, &touchpad);
    QCoreApplication::sendEvent(&surface, &trackpad);
    const auto rows = peer.read();
    require(rows.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(rows.payload).payload).steps == 3,
            "A trackpad did not scroll the program a step per row");
    typed(QStringLiteral("y"));
    require(wire::decode_wheel(wire::decode_control(peer.read().payload).payload).steps == -3,
            "Typing did not return the trackpad-scrolled program to its bottom");
    require(text_frames(peer, 1) == QByteArray("y"), "The key after the trackpad return was lost");

    // macOS gives a coarse wheel a synthesized pixel delta too. Its notch is
    // still one 120-unit step, independent of the terminal's row height.
    QPointingDevice mouse(QStringLiteral("test mouse"), 2, QInputDevice::DeviceType::Mouse,
                          QPointingDevice::PointerType::Generic,
                          QInputDevice::Capabilities{QInputDevice::Capability::Position}, 1, 3);
    QWheelEvent coarse(middle, surface.mapToGlobal(middle), QPoint(0, 20), QPoint(0, 120),
                       Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false,
                       Qt::MouseEventNotSynthesized, &mouse);
    QCoreApplication::sendEvent(&surface, &coarse);
    const auto notch = peer.read();
    require(notch.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(notch.payload).payload).steps == 1,
            "A coarse wheel's synthesized pixels changed the size of a notch");

    surface.setScrollToBottomOnTyping(false);
    scroll(120);
    const auto left = peer.read();
    require(left.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(left.payload).payload).steps == 1,
            "A notch was lost with the setting off");
    typed(QStringLiteral("q"));
    require(text_frames(peer, 1) == QByteArray("q"),
            "The setting off still returned the program to its bottom");

    surface.setScrollToBottomOnTyping(true);
    // An older service's full screen reports no wheel: lapis scrolls it with
    // arrow keys and must return it the same way.
    alternate_screen(1);
    scroll(120);
    for (int line = 0; line < 3; ++line) {
        require(key_of(peer.read()) == lapis::session::TerminalKey::up,
                "Arrow-key scroll back did not reach the program");
    }
    typed(QStringLiteral("r"));
    for (int line = 0; line < 3; ++line) {
        require(key_of(peer.read()) == lapis::session::TerminalKey::down,
                "Typing did not return the key-scrolled program to its bottom");
    }
    require(text_frames(peer, 1) == QByteArray("r"), "The key after the key return was lost");
    typed(QStringLiteral("s"));
    require(text_frames(peer, 1) == QByteArray("s"),
            "A program already at the bottom was scrolled again");

    // A mode flip drops the debt of the mode left behind: the wheel debt
    // accrued above must not replay as a spurious wheel step after the
    // program stops reporting the mouse, and the key debt below must not
    // replay as arrows after it starts again.
    alternate_screen(3);
    scroll(120);
    require(wire::decode_wheel(wire::decode_control(peer.read().payload).payload).steps == 1,
            "Wheel debt for the flip fixture was lost");
    alternate_screen(1);
    typed(QStringLiteral("t"));
    require(text_frames(peer, 1) == QByteArray("t"),
            "Stale wheel debt replayed after the mode flipped");
    alternate_screen(3);
    typed(QStringLiteral("u"));
    require(text_frames(peer, 1) == QByteArray("u"),
            "Stale key debt replayed after the mode flipped back");
}

// Dragging selects screen text and double-clicking selects a word. The copy
// chord copies without sending input, typing clears the selection, and the
// wheel asks for older history on the normal screen.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void selection_and_scroll() {
    Fixture f;
    QQuickWindow window;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface surface(window.contentItem());
    surface.setSize(QSizeF(640, 360));
    // These fixed-grid input fixtures do not implement service resize replies.
    // Real resize/history ordering is exercised by the connection and UI cases.
    surface.setHoldResize(true);
    surface.setDocument(&f.document);
    surface.setInteractive(true);
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer);
    f.screen(peer);
    window.show();
    until([&] { return window.isExposed(); });
    lapis::desktop::test::activate_test_window(window);
    until([&] { return window.isActive(); });
    settle();
    until([&] {
        surface.forceActiveFocus();
        return surface.hasActiveFocus();
    });
    static_cast<void>(text_frames(peer));
    surface.setFrameInterval(20);
    int cursor_updates = 0;
    const QMetaObject::Connection cursor_update_connection =
        QObject::connect(QGuiApplication::inputMethod(), &QInputMethod::cursorRectangleChanged,
                         [&cursor_updates] { ++cursor_updates; });
    const auto initial_cursor = surface.inputMethodQuery(Qt::ImCursorRectangle).toRectF();
    const int initial_updates = cursor_updates;
    f.terminal.feed("\x1b[1;4H");
    peer.send(wire::Kind::snapshot,
              wire::encode_snapshot_message({{f.identity, 1}, 2, f.terminal.snapshot()}));
    until([&] {
        return cursor_updates > initial_updates &&
               surface.inputMethodQuery(Qt::ImCursorRectangle).toRectF() != initial_cursor;
    });
    QObject::disconnect(cursor_update_connection);
    surface.setFrameInterval(0);
    const auto mouse = [&](QEvent::Type type, QPointF at, Qt::MouseButton button) {
        const Qt::MouseButtons held =
            type == QEvent::MouseButtonRelease ? Qt::NoButton : Qt::MouseButtons(Qt::LeftButton);
        QMouseEvent event(type, at, surface.mapToScene(at), surface.mapToGlobal(at), button, held,
                          Qt::NoModifier);
        QCoreApplication::sendEvent(&surface, &event);
    };
    // Selecting copies, so the system clipboard is restored afterwards.
    const lapis::desktop::test::ClipboardBackup clipboard;
    // A cropped preview must map visible coordinates to the same terminal row
    // as the renderer, even when the minimum scale prevents fitting all rows.
    const auto ordinary_size = surface.size();
    surface.setMinimumScale(1);
    surface.setSize(QSizeF(1, 1));
    const qreal scaled_row_height = surface.cellRect(0, 0).height();
    surface.setSize(QSizeF(640, scaled_row_height));
    const auto visible_row = surface.cellRect(0, 1);
    require(qAbs(visible_row.top()) < 0.01 && surface.cellRect(0, 0).top() < 0,
            "Minimum-scale cell bounds did not follow the cropped terminal rows");
    const auto cropped_cursor = f.document.snapshot().cursor;
    require(surface.inputMethodQuery(Qt::ImCursorRectangle).toRectF().topLeft() ==
                surface.cellRect(cropped_cursor.column, cropped_cursor.row).topLeft(),
            "Minimum-scale IME rectangle did not follow the rendered cursor");
    const QPointF visible_first_cell(surface.cellRect(0, 1).center().x(), scaled_row_height / 2);
    const QPointF visible_second_cell(surface.cellRect(1, 1).center().x(), scaled_row_height / 2);
    mouse(QEvent::MouseButtonPress, visible_first_cell, Qt::LeftButton);
    mouse(QEvent::MouseMove, visible_second_cell, Qt::NoButton);
    mouse(QEvent::MouseButtonRelease, visible_second_cell, Qt::LeftButton);
    require(surface.selectedText() == QStringLiteral("en"),
            "Minimum-scale selection targeted a hidden terminal row");
    surface.setMinimumScale(0);
    surface.setSize(ordinary_size);
    // The fixture screen is four columns: "scre" above "en".
    mouse(QEvent::MouseButtonPress, surface.cellRect(0, 0).center(), Qt::LeftButton);
    mouse(QEvent::MouseMove, surface.cellRect(3, 0).center(), Qt::NoButton);
    require(surface.selectedText() == QStringLiteral("scre"), "Drag did not start its selection");
    surface.setInteractive(false);
    mouse(QEvent::MouseMove, surface.cellRect(1, 0).center(), Qt::NoButton);
    require(surface.selectedText() == QStringLiteral("scre"),
            "A non-interactive surface kept changing its selection");
    surface.setInteractive(true);
    mouse(QEvent::MouseMove, surface.cellRect(1, 0).center(), Qt::NoButton);
    require(surface.selectedText() == QStringLiteral("scre"),
            "Re-enabling input resumed an old drag");
    mouse(QEvent::MouseButtonPress, surface.cellRect(0, 0).center(), Qt::LeftButton);
    mouse(QEvent::MouseMove, surface.cellRect(3, 0).center(), Qt::NoButton);
    f.terminal.feed("\x1b[1;1Hxxxx");
    peer.send(wire::Kind::snapshot,
              wire::encode_snapshot_message({{f.identity, 1}, 3, f.terminal.snapshot()}));
    settle();
    require(surface.selectedText().isEmpty(),
            "Changed screen did not clear its invalidated selection");
    mouse(QEvent::MouseMove, surface.cellRect(2, 0).center(), Qt::NoButton);
    require(surface.selectedText() == QStringLiteral("xxx"),
            "A cleared highlight canceled the active selection gesture");
    mouse(QEvent::MouseButtonRelease, surface.cellRect(2, 0).center(), Qt::LeftButton);
    f.terminal.feed("\x1b[1;1Hscre\x1b[2;1Hen");
    peer.send(wire::Kind::snapshot,
              wire::encode_snapshot_message({{f.identity, 1}, 4, f.terminal.snapshot()}));
    settle();
    QGuiApplication::clipboard()->setText(QStringLiteral("before"));
    mouse(QEvent::MouseButtonPress, surface.cellRect(0, 0).center(), Qt::LeftButton);
    mouse(QEvent::MouseMove, surface.cellRect(2, 0).center(), Qt::NoButton);
    const auto during_drag = surface.cellRect(2, 0).center();
    QMouseEvent other_release(QEvent::MouseButtonRelease, during_drag,
                              surface.mapToScene(during_drag), surface.mapToGlobal(during_drag),
                              Qt::RightButton, Qt::LeftButton, Qt::NoModifier);
    QCoreApplication::sendEvent(&surface, &other_release);
    require(QGuiApplication::clipboard()->text() == QStringLiteral("before"),
            "Another button release copied a left-button drag prematurely");
    mouse(QEvent::MouseMove, surface.cellRect(3, 0).center(), Qt::NoButton);
    require(QGuiApplication::clipboard()->text() == QStringLiteral("before"),
            "A selection was copied before the drag ended");
    mouse(QEvent::MouseButtonRelease, surface.cellRect(3, 0).center(), Qt::LeftButton);
    require(surface.selectedText() == QStringLiteral("scre"), "Drag did not select the row");
    require(QGuiApplication::clipboard()->text() == QStringLiteral("scre"),
            "Releasing a drag did not copy its selection");
    QGuiApplication::clipboard()->setText(QStringLiteral("before"));
#ifdef Q_OS_MACOS
    const Qt::KeyboardModifiers copy_modifiers = Qt::MetaModifier;
#else
    const Qt::KeyboardModifiers copy_modifiers = Qt::ControlModifier | Qt::ShiftModifier;
#endif
    QKeyEvent copy(QEvent::KeyPress, Qt::Key_C, copy_modifiers, QStringLiteral("c"));
    QCoreApplication::sendEvent(&surface, &copy);
    const auto copied = QGuiApplication::clipboard()->text();
    require(copied == QStringLiteral("scre"), "Copy chord did not copy the selection");
    require(text_frames(peer).isEmpty(), "Copy chord reached the terminal");
    const auto word = surface.cellRect(1, 1).center();
    mouse(QEvent::MouseButtonPress, word, Qt::LeftButton);
    mouse(QEvent::MouseButtonRelease, word, Qt::LeftButton);
    mouse(QEvent::MouseButtonDblClick, word, Qt::LeftButton);
    mouse(QEvent::MouseButtonRelease, word, Qt::LeftButton);
    require(surface.selectedText() == QStringLiteral("en"), "Double-click did not select a word");
    QKeyEvent typed(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
    QCoreApplication::sendEvent(&surface, &typed);
    require(surface.selectedText().isEmpty(), "Typing did not clear the selection");
    require(text_frames(peer, 1) == QByteArray("x"), "Typing after a selection was lost");
    const QPointF middle(320, 180);
    QWheelEvent wheel(middle, surface.mapToGlobal(middle), QPoint(), QPoint(0, 120), Qt::NoButton,
                      Qt::NoModifier, Qt::NoScrollPhase, false);
    QCoreApplication::sendEvent(&surface, &wheel);
    const auto older = f.historyRequest(peer);
    require(older.direction == wire::HistoryDirection::older,
            "Wheel did not ask for older history");
    f.historyReply(peer, older.request_id, 1, f.terminal.snapshot());
    until([&] { return f.document.historyActive() && !f.document.historyRequestPending(); });
    // Typing on a history page returns to the live screen and reaches the agent.
    QKeyEvent resume(QEvent::KeyPress, Qt::Key_Y, Qt::NoModifier, QStringLiteral("y"));
    QCoreApplication::sendEvent(&surface, &resume);
    require(!f.document.historyActive(), "Typing did not return to the live screen");
    require(text_frames(peer, 1) == QByteArray("y"), "Typing on a history page was dropped");
    // A trackpad moves history by pixels: a row and a half back moves the
    // page a row and slides it the other half down, cells and all; scrolling
    // that half forward again lines the rows up with the top.
    const qreal row = surface.cellRect(0, 0).height();
    QPointingDevice touchpad(QStringLiteral("test trackpad"), 1, QInputDevice::DeviceType::TouchPad,
                             QPointingDevice::PointerType::Finger,
                             QInputDevice::Capabilities{QInputDevice::Capability::PixelScroll}, 1,
                             0);
    const auto trackpad = [&](int pixels) {
        QWheelEvent event(middle, surface.mapToGlobal(middle), QPoint(0, pixels),
                          QPoint(0, pixels * 2), Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate,
                          false, Qt::MouseEventNotSynthesized, &touchpad);
        QCoreApplication::sendEvent(&surface, &event);
    };
    const int travel = qCeil(row * 1.5);
    trackpad(travel);
    const auto kept = f.historyRequest(peer);
    lapis::session::Terminal archive({f.terminal.snapshot().size.columns, 10});
    archive.feed("old0\r\nold1\r\nold2\r\nold3\r\nold4\r\nold5\r\nold6\r\nold7\r\nold8\r\nold9");
    auto page = archive.snapshot();
    page.history = {10, 0, 10, true};
    f.historyReply(peer, kept.request_id, 1, page);
    until([&] { return f.document.historyActive() && !f.document.historyRequestPending(); });
    require(f.document.snapshot().history.viewport_offset == 9,
            "A trackpad's whole row did not move the history page");
    require(std::abs(surface.cellRect(0, 0).top() - (travel - row)) < 0.01,
            "The rest of the row did not slide the history page");
    trackpad(-qRound(travel - row));
    require(std::abs(surface.cellRect(0, 0).top()) < 1 &&
                f.document.snapshot().history.viewport_offset == 9,
            "Scrolling the slide back did not line the rows up again");
    QKeyEvent live(QEvent::KeyPress, Qt::Key_V, Qt::NoModifier, QStringLiteral("v"));
    QCoreApplication::sendEvent(&surface, &live);
    require(!f.document.historyActive() && std::abs(surface.cellRect(0, 0).top()) < 0.01,
            "The live screen kept a history slide");
    require(text_frames(peer, 1) == QByteArray("v"), "Typing on a slid history page was dropped");
    trackpad(-1);
    trackpad(qRound(row) - 1);
    require(!f.document.historyActive() && !f.document.historyRequestPending(),
            "A forward pixel at the live screen borrowed a history row");
    // Partial trackpad/wheel angles must not cross the primary/alternate
    // boundary: history uses 40 units per row, programs use 120 per notch.
    quint64 sequence = 4;
    const auto switch_screen = [&](bool alternate) {
        f.terminal.feed(alternate ? "\x1b[?1049h" : "\x1b[?1049l");
        peer.send(wire::Kind::snapshot, wire::encode_snapshot_message(
                                            {{f.identity, 1}, ++sequence, f.terminal.snapshot()}));
        until([&] { return f.document.snapshot().alternate_screen == alternate; });
        static_cast<void>(text_frames(peer));
    };
    const auto scroll = [&](int angle) {
        QWheelEvent event(middle, surface.mapToGlobal(middle), QPoint(), QPoint(0, angle),
                          Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QCoreApplication::sendEvent(&surface, &event);
    };
    const auto no_scroll = [&] {
        settle();
        peer.bytes += peer.socket->readAll();
        require(peer.bytes.isEmpty(), "A partial wheel angle crossed screen modes");
    };
    switch_screen(true);
    scroll(100);
    no_scroll();
    switch_screen(false);
    scroll(20);
    no_scroll();
    scroll(20);
    const auto partial_history = f.historyRequest(peer);
    require(partial_history.direction == wire::HistoryDirection::older,
            "A complete normal-screen wheel row was lost");
    f.historyReply(peer, partial_history.request_id, 0, {}, QStringLiteral("No more history"));
    until([&] { return !f.document.historyRequestPending(); });
    scroll(20);
    no_scroll();
    switch_screen(true);
    scroll(100);
    no_scroll();
    scroll(20);
    const auto program_wheel = peer.read();
    require(program_wheel.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(program_wheel.payload).payload).steps == 1,
            "A complete alternate-screen notch did not reach the program");
    // Typing returns a scrolled-back program to the bottom first, whatever
    // keys it binds for that: as many forward steps as it went back.
    scroll(240);
    const auto further = peer.read();
    require(further.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(further.payload).payload).steps == 2,
            "Two more notches did not reach the program");
    QKeyEvent bottom(QEvent::KeyPress, Qt::Key_Z, Qt::NoModifier, QStringLiteral("z"));
    QCoreApplication::sendEvent(&surface, &bottom);
    const auto back = peer.read();
    require(back.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(back.payload).payload).steps == -3,
            "Typing did not first scroll the program back to the bottom");
    require(text_frames(peer, 1) == QByteArray("z"), "The key after the return was lost");
    QKeyEvent again(QEvent::KeyPress, Qt::Key_W, Qt::NoModifier, QStringLiteral("w"));
    QCoreApplication::sendEvent(&surface, &again);
    settle();
    peer.bytes += peer.socket->readAll();
    wire::Frame next;
    require(wire::take_frame(peer.bytes, next) && next.kind != wire::Kind::wheel,
            "A program already at the bottom was scrolled again");

    // A key that sends nothing belongs to neither the program nor its scroll
    // position; the accepted debt waits for real program input.
    require(f.document.sendWheel(1, 1, 1), "The service did not accept the modifier-test wheel");
    static_cast<void>(peer.read());
    QKeyEvent bare_modifier(QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier);
    QCoreApplication::sendEvent(&surface, &bare_modifier);
    settle();
    peer.bytes += peer.socket->readAll();
    require(peer.bytes.isEmpty(), "A bare modifier scrolled the program or sent input");
    QKeyEvent after_modifier(QEvent::KeyPress, Qt::Key_Q, Qt::NoModifier, QStringLiteral("q"));
    QCoreApplication::sendEvent(&surface, &after_modifier);
    const auto modifier_return = peer.read();
    require(modifier_return.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(modifier_return.payload).payload).steps ==
                    -1,
            "A bare modifier erased the accepted scroll-back debt");
    require(text_frames(peer, 1) == QByteArray("q"), "The key after a bare modifier was lost");

    // Leaving the alternate screen ends the program view that owed the debt.
    // A later full-screen program starts at its own bottom.
    scroll(240);
    const auto abandoned = peer.read();
    require(abandoned.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(abandoned.payload).payload).steps == 2,
            "The abandoned full-screen wheel was not accepted");
    switch_screen(false);
    switch_screen(true);
    QKeyEvent fresh(QEvent::KeyPress, Qt::Key_R, Qt::NoModifier, QStringLiteral("r"));
    QCoreApplication::sendEvent(&surface, &fresh);
    require(text_frames(peer, 1) == QByteArray("r"),
            "The next full-screen program inherited the old wheel debt");

    // The debt belongs to the session, in service-sized turns. Rebinding a
    // different surface cannot forget it, and a wheel rejected while history
    // owns the view cannot erase it.
    require(f.document.sendWheel(65, 1, 1), "The service accepted only part of one wheel turn");
    // A turn larger than one service message is split, not clamped: the
    // remainder must not be dropped, or the program ends up short of where
    // the user scrolled it.
    for (const int expected : {64, 1}) {
        const auto oversized = peer.read();
        require(oversized.kind == wire::Kind::wheel &&
                    wire::decode_wheel(wire::decode_control(oversized.payload).payload).steps ==
                        expected,
                "A wheel turn larger than one service message was not split");
    }
    surface.setDocument(nullptr);
    surface.setDocument(&f.document);
    surface.forceActiveFocus();
    QKeyEvent batched(QEvent::KeyPress, Qt::Key_X, Qt::NoModifier, QStringLiteral("x"));
    QCoreApplication::sendEvent(&surface, &batched);
    for (const int expected : {-64, -1}) {
        const auto forward = peer.read();
        require(forward.kind == wire::Kind::wheel &&
                    wire::decode_wheel(wire::decode_control(forward.payload).payload).steps ==
                        expected,
                "Rebinding did not preserve the accepted scroll-back debt");
    }
    require(text_frames(peer, 1) == QByteArray("x"), "The key after batched return was lost");

    f.document.sendWheel(1, 1, 1);
    static_cast<void>(peer.read());
    f.document.beginHistoryRequest();
    require(!f.document.sendWheel(1, 1, 1), "History did not reject a program wheel");
    f.document.returnToLive();
    static_cast<void>(resize_frames(peer));
    QKeyEvent rejected(QEvent::KeyPress, Qt::Key_Y, Qt::NoModifier, QStringLiteral("y"));
    QCoreApplication::sendEvent(&surface, &rejected);
    const auto preserved = peer.read();
    require(preserved.kind == wire::Kind::wheel &&
                wire::decode_wheel(wire::decode_control(preserved.payload).payload).steps == -1,
            "A rejected wheel erased the debt already accepted by the service");
    require(text_frames(peer, 1) == QByteArray("y"), "The key after a rejected wheel was lost");

    // These later cases need a service that offers confirmed paste transactions,
    // which the older-service fixture above deliberately does not.
    const auto wheel_steps = [](const wire::Frame& frame) {
        return frame.kind == wire::Kind::wheel
                   ? wire::decode_wheel(wire::decode_control(frame.payload).payload).steps
                   : 0;
    };
    const auto payload = [](const wire::Frame& frame) {
        return frame.kind == wire::Kind::paste_request
                   ? wire::decode_paste_request(frame.payload).text
                   : wire::decode_control(frame.payload).payload;
    };
    const auto is_enter = [](const wire::Frame& frame) {
        return frame.kind == wire::Kind::key &&
               static_cast<unsigned char>(wire::decode_control(frame.payload).payload.at(0)) ==
                   static_cast<unsigned char>(lapis::session::TerminalKey::enter);
    };
    Fixture transactional;
    QQuickWindow confirming;
    confirming.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface confirming_surface(confirming.contentItem());
    confirming_surface.setSize(QSizeF(640, 360));
    confirming_surface.setHoldResize(true);
    confirming_surface.setDocument(&transactional.document);
    confirming_surface.setInteractive(true);
    transactional.document.startLive(transactional.endpoint, transactional.launch,
                                     wire::AttachMode::discover);
    auto confirming_peer = transactional.accept();
    static_cast<void>(transactional.request(confirming_peer));
    transactional.hello(confirming_peer, 1, true);
    transactional.screen(confirming_peer);
    confirming.show();
    until([&] { return confirming.isExposed(); });
    lapis::desktop::test::activate_test_window(confirming);
    until([&] { return confirming.isActive(); });
    settle();
    until([&] {
        confirming_surface.forceActiveFocus();
        return confirming_surface.hasActiveFocus();
    });
    static_cast<void>(text_frames(confirming_peer));
    transactional.terminal.feed("\x1b[?1049h");
    confirming_peer.send(wire::Kind::snapshot,
                         wire::encode_snapshot_message(
                             {{transactional.identity, 1}, 2, transactional.terminal.snapshot()}));
    until([&] { return transactional.document.snapshot().alternate_screen; });
    QJSEngine confirming_navigation;
    confirming_navigation.globalObject().setProperty(QStringLiteral("moved"), true);
    confirming_navigation.globalObject().setProperty(QStringLiteral("away_calls"), 0);
    confirming_surface.setTabFlow(true);
    confirming_surface.setTabAway(confirming_navigation.evaluate(
        QStringLiteral("(function() { away_calls += 1; return true; })")));
    const auto confirming_press = [&confirming_surface](int key, Qt::KeyboardModifiers modifiers,
                                                        const QString& text) {
        QKeyEvent event(QEvent::KeyPress, key, modifiers, text);
        QCoreApplication::sendEvent(&confirming_surface, &event);
    };
    const auto confirming_operations = [&confirming_peer](std::size_t count) {
        return suggestion_operations(confirming_peer, count);
    };

    require(transactional.document.sendWheel(1, 1, 1),
            "A wheel before Tab navigation was not queued");
    static_cast<void>(confirming_peer.read());
    confirming_press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    require(confirming_navigation.globalObject().property(QStringLiteral("away_calls")).toInt() ==
                    1 &&
                confirming_operations(0).empty(),
            "Lapis Tab navigation scrolled the program or sent input");
    confirming_press(Qt::Key_Z, Qt::NoModifier, QStringLiteral("z"));
    auto confirming_ordered = confirming_operations(2);
    require(confirming_ordered.size() == 2 && wheel_steps(confirming_ordered[0]) == -1 &&
                payload(confirming_ordered[1]) == QByteArray("z"),
            "Program input did not follow the return to the bottom");

    confirming_surface.setSuggestion(QStringLiteral("run"));
    require(transactional.document.sendWheel(1, 1, 1),
            "A wheel before an offered suggestion was not queued");
    static_cast<void>(confirming_peer.read());
    confirming_press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    confirming_ordered = confirming_operations(2);
    require(confirming_ordered.size() == 2 && wheel_steps(confirming_ordered[0]) == -1 &&
                confirming_ordered[1].kind == wire::Kind::paste_request &&
                wire::decode_paste_request(confirming_ordered[1].payload).text == QByteArray("run"),
            "Tab did not return the program to the bottom before filling the suggestion");
    require(transactional.document.sendWheel(1, 1, 1),
            "A wheel before sending a suggestion was not queued");
    static_cast<void>(confirming_peer.read());
    confirming_press(Qt::Key_Tab, Qt::NoModifier, QStringLiteral("\t"));
    confirming_ordered = confirming_operations(2);
    require(confirming_ordered.size() == 2 && wheel_steps(confirming_ordered[0]) == -1 &&
                is_enter(confirming_ordered[1]),
            "Sending an admitted suggestion did not follow the return to the bottom");

    require(transactional.document.sendWheel(1, 1, 1), "A wheel before paste was not queued");
    static_cast<void>(confirming_peer.read());
    require(confirming_surface.pasteText(QStringLiteral("pasted")), "Fixture paste refused");
    confirming_ordered = confirming_operations(2);
    require(confirming_ordered.size() == 2 && wheel_steps(confirming_ordered[0]) == -1 &&
                payload(confirming_ordered[1]) == QByteArray("pasted"),
            "Paste did not follow the return to the bottom");

    require(transactional.document.sendWheel(1, 1, 1), "A wheel before IME input was not queued");
    static_cast<void>(confirming_peer.read());
    composition(confirming_surface, {}, QStringLiteral("ime"));
    confirming_ordered = confirming_operations(2);
    require(confirming_ordered.size() == 2 && wheel_steps(confirming_ordered[0]) == -1 &&
                payload(confirming_ordered[1]) == QByteArray("ime"),
            "Committed IME text did not follow the return to the bottom");

    // A replaced connection is another program even when it uses the same
    // endpoint and identity. Drive the session directly so the old peer's
    // closure cannot disturb the focused surface used by the cases above.
    Fixture replacement;
    replacement.document.startLive(replacement.endpoint, replacement.launch,
                                   wire::AttachMode::discover);
    auto replacement_peer = replacement.accept();
    static_cast<void>(replacement.request(replacement_peer));
    replacement.hello(replacement_peer);
    replacement.screen(replacement_peer);
    replacement.terminal.feed("\x1b[?1049h");
    replacement_peer.send(wire::Kind::snapshot,
                          wire::encode_snapshot_message(
                              {{replacement.identity, 1}, 2, replacement.terminal.snapshot()}));
    until([&] { return replacement.document.snapshot().alternate_screen; });
    require(replacement.document.sendWheel(2, 1, 1),
            "The dead connection did not accept its scroll-back debt");
    static_cast<void>(replacement_peer.read());

    replacement.document.startLive(replacement.endpoint, replacement.launch,
                                   wire::AttachMode::discover);
    auto restarted_peer = replacement.accept();
    static_cast<void>(replacement.request(restarted_peer));
    replacement.hello(restarted_peer);
    replacement.screen(restarted_peer);
    restarted_peer.send(wire::Kind::snapshot,
                        wire::encode_snapshot_message(
                            {{replacement.identity, 1}, 2, replacement.terminal.snapshot()}));
    until([&] { return replacement.document.snapshot().alternate_screen; });
    replacement.document.returnProgramToBottom();
    settle();
    restarted_peer.bytes += restarted_peer.socket->readAll();
    require(restarted_peer.bytes.isEmpty(),
            "The replaced connection inherited the dead program's wheel debt");
    require(replacement.document.sendText(QByteArray("s")), "Replacement input was refused");
    require(text_frames(restarted_peer, 1) == QByteArray("s"), "Replacement input was lost");
}

// A stage terminal covered by Visual View has interactive == false but
// drivesSize == true: it keeps the PTY sized to the stage so revealing the
// terminal triggers no resize/redraw, while a preview surface (both false)
// never resizes the PTY.
void covered_stage_keeps_size_and_switches_without_resize() {
    Fixture f;
    QQuickWindow window;
    window.setGeometry(100, 100, 640, 360);
    lapis::desktop::TerminalSurface preview(window.contentItem());
    preview.setSize(QSizeF(320, 180));
    f.document.startLive(f.endpoint, f.launch, wire::AttachMode::discover);
    preview.setDocument(&f.document);
    auto peer = f.accept();
    static_cast<void>(f.request(peer));
    f.hello(peer);
    f.screen(peer);
    require(resize_frames(peer).empty(), "A preview surface must not resize the terminal");

    lapis::desktop::TerminalSurface stage(window.contentItem());
    stage.setSize(QSizeF(640, 360));
    stage.setDrivesSize(true);
    stage.setDocument(&f.document);
    const lapis::session::TerminalSize desk{static_cast<std::uint16_t>(stage.gridSize().width()),
                                            static_cast<std::uint16_t>(stage.gridSize().height())};
    const auto initial = resize_frames(peer);
    require(!initial.empty() && initial.back() == desk,
            "A covered stage with drivesSize did not resize the terminal to its grid");
    f.terminal.resize(desk);
    peer.send(wire::Kind::snapshot,
              wire::encode_snapshot_message({{f.identity, 1}, 2, f.terminal.snapshot()}));
    until([&] { return f.document.snapshot().size == desk; });

    // Switching from Visual View to Terminal View flips interactive true.
    stage.setInteractive(true);
    require(resize_frames(peer).empty(),
            "Switching from Visual View to Terminal View sent a redundant resize");
}
} // namespace
int main(int argc, char** argv) {
    const bool background = argc == 2 && std::string_view(argv[1]) == "--background";
    if (argc != 1 && !background) {
        std::cerr << "Usage: lapis_terminal_input_tests [--background]\n";
        return 2;
    }
    if (background) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
        QQuickWindow::setSceneGraphBackend(QStringLiteral("software"));
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Software);
    } else {
        QQuickWindow::setGraphicsApi(QSGRendererInterface::Vulkan);
    }
    QCoreApplication::setAttribute(Qt::AA_MacDontSwapCtrlAndMeta);
    QGuiApplication app(argc, argv);
    try {
        require(background == (QGuiApplication::platformName() == QStringLiteral("offscreen")),
                "Offscreen input tests require explicit --background mode");
        input_contract(background);
        presentation_callback_lifetime();
        suggestions();
        long_pastes();
        refused_input_is_reported();
        composer_keys();
        composer_mentions();
        selection_and_scroll();
        typing_returns_to_bottom();
        links_follow_wrapped_rows();
        command_links_open();
        size_returns_to_this_window();
        held_resize_sends_once();
        covered_stage_keeps_size_and_switches_without_resize();
        if (background)
            std::cout << "Background Qt/software mode; native macOS input and GPU not exercised\n";
        std::cout << "Qt IME commit/cancel, replacement rejection, paste, long paste, suggestions, "
                     "refused input, selection/copy, "
                     "wheel, links, "
                     "history, focus, document, size claims "
                     "and disconnect ownership passed\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
