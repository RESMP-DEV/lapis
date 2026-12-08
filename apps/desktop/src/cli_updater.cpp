#include "cli_updater.hpp"

#include "platform/updater_process.hpp"

#include <QTimer>

namespace lapis::desktop {
namespace {
constexpr qint64 output_tail_bytes = 8192;
} // namespace

CliUpdater::CliUpdater(qint64 timeout_ms, QObject* parent)
    : QObject(parent), timeout_ms_(std::max(qint64{1}, timeout_ms)) {}

QProcess* CliUpdater::start(const QString& program, const QStringList& arguments,
                            const Finished& finished) {
    auto* process = new UpdaterProcess(this);
    process->setProgram(program);
    process->setArguments(arguments);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setProcessChannelMode(QProcess::MergedChannels);
    output_.insert(process, {});
    connect(process, &QProcess::readyRead, this, [this, process] { drain(process); });
    connect(process, &QProcess::finished, this,
            [this, process, finished](int code, QProcess::ExitStatus status) {
                const auto stopping = stopping_.take(process);
                const auto outcome = stopping ? QStringLiteral("stopped after timeout")
                                     : status == QProcess::NormalExit
                                         ? QStringLiteral("exit %1").arg(code)
                                         : QStringLiteral("crashed");
                const bool succeeded = !stopping && status == QProcess::NormalExit && code == 0;
                process->whenStopped([process, finished, outcome, succeeded] {
                    finished(process, outcome, succeeded);
                });
            });
    connect(process, &QProcess::errorOccurred, this,
            [process, finished](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart)
                    process->whenStopped([process, finished] {
                        finished(process, QStringLiteral("could not start"), false);
                    });
            });
    // A stuck update must not keep its agents waiting.
    QTimer::singleShot(timeout_ms_, process, [this, process] { timeOut(process); });
    return process;
}

void CliUpdater::timeOut(QProcess* process) {
    if (process->state() == QProcess::NotRunning)
        return;
    stopping_.insert(process, true);
    static_cast<UpdaterProcess*>(process)->stopGroup();
    // Only finished() releases waiting agents. Posting a signal is not a
    // process-exit acknowledgment; no fixed grace sleep substitutes for it.
}

void CliUpdater::drain(QProcess* process) {
    auto& tail = output_[process];
    while (process->bytesAvailable() > 0) {
        const auto chunk = process->read(output_tail_bytes);
        if (chunk.isEmpty())
            break;
        tail = (tail + chunk).right(output_tail_bytes);
    }
}

QString CliUpdater::takeOutput(QProcess* process) {
    const auto tail = QString::fromUtf8(output_.take(process)).simplified().right(600);
    stopping_.remove(process);
    return tail;
}

void CliUpdater::clear() {
    output_.clear();
    stopping_.clear();
}

} // namespace lapis::desktop
