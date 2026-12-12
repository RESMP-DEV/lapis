#ifndef LAPIS_DESKTOP_TESTS_TERMINAL_INPUT_SUPPORT_HPP
#define LAPIS_DESKTOP_TESTS_TERMINAL_INPUT_SUPPORT_HPP

// Input-fixture helpers shared by the terminal input suites: the bytes the
// desktop sent as typed or pasted text, and a composed IME event.

#include "terminal_surface.hpp"
#include "wire_fixture.hpp"

#include <QCoreApplication>
#include <QInputMethodEvent>
#include <QString>
#include <source_location>

namespace lapis::desktop::tests {

// The text and paste bytes the desktop sent, after the frames settle, and
// nothing but them: a resize or history request is tolerated, any other input
// frame is a failure.
[[nodiscard]] inline QByteArray
text_frames(WirePeer& peer, qsizetype minimum = 0,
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

// One composition event: a preedit string, and a commit replacing `replace`
// characters (one when a replacement is asked for at all).
inline void composition(lapis::desktop::TerminalSurface& surface, QStringView preedit,
                        const QString& commit = {}, int replace = 0) {
    QInputMethodEvent event(preedit.toString(), {});
    event.setCommitString(commit, replace, replace == 0 ? 0 : 1);
    QCoreApplication::sendEvent(&surface, &event);
}

} // namespace lapis::desktop::tests

#endif
