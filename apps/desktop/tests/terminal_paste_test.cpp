// Paste admission through the real service: a long paste keeps its raw bytes
// and gets one request, a service refusal is reported without losing the
// connection, an oversized paste is refused with its real limit, and a lost
// receipt reports uncertainty instead of replaying.
#include "platform/window_activation.hpp"
#include "terminal_input_support.hpp"
#include "terminal_surface.hpp"
#include "transport/local_protocol.hpp"
#include "wire_fixture.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QObject>
#include <QQuickWindow>
#include <QSGRendererInterface>
#include <QStringList>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {
namespace wire = lapis::session::wire;
using lapis::desktop::tests::composition;
using lapis::desktop::tests::require;
using lapis::desktop::tests::settle;
using lapis::desktop::tests::text_frames;
using lapis::desktop::tests::until;
using Fixture = lapis::desktop::tests::WireFixture;
using Peer = lapis::desktop::tests::WirePeer;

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
} // namespace

int main(int argc, char** argv) {
    const bool background = argc == 2 && std::string_view(argv[1]) == "--background";
    if (argc != 1 && !background) {
        std::cerr << "Usage: lapis_terminal_paste_tests [--background]\n";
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
        long_pastes();
        refused_input_is_reported();
        std::cout << "Long paste, paste refusal and refused-input reporting passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
