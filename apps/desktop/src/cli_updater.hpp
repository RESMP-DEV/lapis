// The mechanics of one CLI updater process: its bounded output tail, the flag
// that says its whole group is being stopped, and the timeout that stops it.
// The caller owns the policy: which CLI to update, and which agents wait.
#ifndef LAPIS_DESKTOP_CLI_UPDATER_HPP
#define LAPIS_DESKTOP_CLI_UPDATER_HPP

#include <QByteArray>
#include <QHash>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <functional>

namespace lapis::desktop {

class CliUpdater final : public QObject {
    Q_OBJECT

  public:
    // How one updater ended, and whether its installer succeeded.
    using Finished = std::function<void(QProcess*, const QString&, bool)>;

    explicit CliUpdater(qint64 timeout_ms, QObject* parent);

    // Starts one updater, and reports how it ended once its group has stopped.
    [[nodiscard]] QProcess* start(const QString& program, const QStringList& arguments,
                                  const Finished& finished);
    // Keeps the tail of an updater's merged output, bounded.
    void drain(QProcess* process);
    // The tail, and forgets the updater.
    [[nodiscard]] QString takeOutput(QProcess* process);
    // Forgets every updater, for a window that is going away. Stopping their
    // groups stays with the caller, which holds the processes.
    void clear();

  private:
    void timeOut(QProcess* process);

    QHash<QProcess*, QByteArray> output_;
    QHash<QProcess*, bool> stopping_;
    qint64 timeout_ms_;
};

} // namespace lapis::desktop
#endif // LAPIS_DESKTOP_CLI_UPDATER_HPP
