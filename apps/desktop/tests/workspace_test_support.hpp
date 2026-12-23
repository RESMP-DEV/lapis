#ifndef LAPIS_DESKTOP_TESTS_WORKSPACE_TEST_SUPPORT_HPP
#define LAPIS_DESKTOP_TESTS_WORKSPACE_TEST_SUPPORT_HPP

// Fixture helpers shared by the workspace suites that start real agents, each
// in its own binary: a failed requirement, a bounded wait on the event loop,
// a stand-in executable, the text a terminal shows, and whether every agent
// has closed.

#include "workspace.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QString>
#include <QThread>

#include <functional>
#include <stdexcept>

namespace lapis::desktop::tests {

inline void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

// Runs the event loop until `condition` holds; false once `milliseconds`
// have passed without it.
inline bool waitFor(const std::function<bool()>& condition, int milliseconds) {
    QElapsedTimer clock;
    clock.start();
    while (!condition() && clock.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return condition();
}

inline void writeExecutable(const QString& path, const QByteArray& body) {
    QFile file(path);
    require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "write a fake executable");
    require(file.write(body) == body.size(), "write the fake executable body");
    file.close();
    require(QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner),
            "make the fake executable executable");
}

// The terminal's cells as text, one line per row.
inline QString screenText(const lapis::session::TerminalSnapshot& snapshot) {
    QString text;
    for (std::size_t index = 0; index < snapshot.cells.size(); ++index) {
        const auto cell = snapshot.text(index);
        text += cell.empty() ? QStringLiteral(" ")
                             : QString::fromUcs4(cell.data(), static_cast<qsizetype>(cell.size()));
        if ((index + 1) % snapshot.size.columns == 0)
            text += QLatin1Char('\n');
    }
    return text;
}

// No agent listed and none still closing: every close has ended its process.
inline bool closedFully(const Workspace& workspace) {
    return workspace.agents().isEmpty() && workspace.closingAgentIds().isEmpty();
}

} // namespace lapis::desktop::tests
#endif
