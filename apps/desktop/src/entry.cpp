#include "entry.hpp"

#include "agent_request.hpp"
#include "app_paths.hpp"
#include "app_window.hpp"
#include "conversation_index.hpp"
#include "launch_options.hpp"
#include "platform_desktop.hpp"
#include "workspace.hpp"
#include "workspace_control.hpp"

#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QQuickWindow>

#include <algorithm>
#include <array>

namespace lapis::desktop {
namespace {
// The options a folder cannot be named with: each changes what lapis starts,
// as each agent mode's flag and a qualification do.
constexpr std::array changing{"socket",     "cwd",     "new-session", "discover",
                              "ui-preview", "capture", "serve",       "restore-agents"};
// The words before `--` name a program with an agent mode or a qualification;
// without either, they are a folder to open.
bool names_a_program(const QCommandLineParser& parser) {
    return !asked_agent_flags(parser).isEmpty() ||
           parser.isSet(QStringLiteral("development-shell")) ||
           parser.isSet(QStringLiteral("smoke-input"));
}
// How many positional arguments come after `--`.
qsizetype after_dash_dash(const QStringList& typed) {
    const auto at = typed.indexOf(QStringLiteral("--"));
    return at < 0 ? 0 : typed.size() - at - 1;
}
// The positional arguments before `--`.
QStringList before_dash_dash(const QCommandLineParser& parser, const QStringList& typed) {
    const auto positional = parser.positionalArguments();
    const auto after = after_dash_dash(typed);
    return after < positional.size() ? positional.mid(0, positional.size() - after) : QStringList{};
}
int refuse(const QString& why, int code) {
    qCritical().noquote() << why;
    return code;
}
// As the workspace finds its registry when the options name none.
QString registry_of(const WorkspaceOptions& options) {
    return options.storagePath.isEmpty()
               ? QDir(data_directory()).filePath(QStringLiteral("runtime/workspace.json"))
               : QFileInfo(options.storagePath).absoluteFilePath();
}
// The folder through every link, as two are compared; empty when it is none.
QString canonical_folder(const QString& directory) {
    const QFileInfo named(directory);
    return named.isDir() ? named.canonicalFilePath() : QString();
}
// Whether an agent works in `folder` on this Mac: it was launched there, and
// not over ssh, where its folder is on another machine.
bool works_here_in(const Workspace& workspace, const Agent& agent, const QString& folder) {
    const auto place = workspace.agentPlace(agent.agentId());
    if (!place.value(QStringLiteral("machine")).toString().isEmpty())
        return false;
    return canonical_folder(workspace.agentFolder(agent.agentId())) == folder;
}
} // namespace

QStringList launch_words(const QCommandLineParser& parser, const QStringList& typed) {
    if (names_a_program(parser))
        return parser.positionalArguments();
    // Without a mode the words before `--` are never a program's; the rest are
    // left for the launch checks, which refuse them as they always did.
    const auto positional = parser.positionalArguments();
    const auto after = after_dash_dash(typed);
    return after <= positional.size() ? positional.mid(positional.size() - after) : QStringList{};
}

std::optional<int> read_entry(const QCommandLineParser& parser, const QStringList& typed,
                              Entry& entry) {
    entry = Entry{};
    if (names_a_program(parser))
        return std::nullopt;
    const auto before = before_dash_dash(parser, typed);
    const auto with = std::find_if(changing.cbegin(), changing.cend(), [&](const char* option) {
        return parser.isSet(QLatin1String(option));
    });
    if (with != changing.cend()) {
        if (before.isEmpty())
            return std::nullopt;
        return refuse(QStringLiteral("A folder to open takes a plain lapis: not with --%1")
                          .arg(QLatin1String(*with)),
                      2);
    }
    if (after_dash_dash(typed) > 0)
        return std::nullopt; // A program without a mode: the launch checks name it.
    // A plain launch: the window alone, or with one folder to open. The window
    // alone goes on as it always did. A folder is not opened with `--registry`,
    // which a plain window does not read: the folder would go to the lapis
    // folder's own workspace, whatever was named.
    entry.plain = true;
    if (before.isEmpty())
        return std::nullopt;
    if (parser.isSet(QStringLiteral("registry")))
        return refuse(QStringLiteral("A folder to open takes a plain lapis: not with --registry"),
                      2);
    if (before.size() > 1)
        return refuse(QStringLiteral("lapis opens one folder, its options before it: not %1")
                          .arg(before.join(QLatin1Char(' '))),
                      2);
    entry.directory = canonical_folder(QDir::current().filePath(before.front()));
    if (entry.directory.isEmpty())
        return refuse(QStringLiteral("%1 is not a folder").arg(before.front()), 2);
    return std::nullopt;
}

std::optional<int> hand_to_owner(const WorkspaceOptions& options, const Entry& entry,
                                 int patience_ms) {
    if (!entry.plain)
        return std::nullopt;
    QLocalSocket socket;
    socket.connectToServer(WorkspaceControl::path(registry_of(options)));
    if (!socket.waitForConnected(500))
        return std::nullopt; // Nothing holds the workspace: this lapis opens the window.
    // An empty folder asks for the window alone.
    const QJsonObject request{{QStringLiteral("version"), 1},
                              {QStringLiteral("request"), QStringLiteral("open")},
                              {QStringLiteral("directory"), entry.directory}};
    socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
    // The answer comes once the agent is open in that folder. A connection the
    // window ends without one is not a refusal: the registry's lock decides
    // whether this lapis may open a window of its own.
    QElapsedTimer waited;
    waited.start();
    QByteArray answer;
    while (!answer.contains('\n') && answer.size() < 4096 && waited.elapsed() < patience_ms) {
        if (!socket.waitForReadyRead(500) && socket.state() != QLocalSocket::ConnectedState)
            return std::nullopt;
        answer += socket.readAll();
    }
    if (!answer.contains('\n')) {
        // Still connected and silent: the window is alive, so a second one must
        // not be opened over the workspace it holds. It may yet open the folder.
        socket.disconnectFromServer();
        return refuse(QStringLiteral("The lapis that is running has not answered in %1 s")
                          .arg(qMax(1, qRound(patience_ms / 1000.0))),
                      1);
    }
    const auto reply = QJsonDocument::fromJson(answer.trimmed()).object();
    if (reply.value(QStringLiteral("ok")).toBool())
        return 0;
    if (reply.value(QStringLiteral("host")).toBool())
        return std::nullopt; // The windowless host: this lapis opens the window and takes over.
    const auto reason = reply.value(QStringLiteral("error")).toString();
    return refuse(
        reason.isEmpty() ? QStringLiteral("The lapis that is running did not answer") : reason, 1);
}

QString open_folder(Workspace& workspace, const QString& directory, QString* error) {
    const auto fail = [error](const QString& why) {
        if (error != nullptr)
            *error = why;
        return QString();
    };
    const auto wanted = canonical_folder(directory);
    if (wanted.isEmpty())
        return fail(QStringLiteral("%1 is not a folder").arg(directory));
    // The agent already open in that folder on this Mac is shown; one over ssh
    // has no folder here.
    for (const auto& value : workspace.agents()) {
        const auto* agent = value.value<Agent*>();
        if (agent == nullptr || !works_here_in(workspace, *agent, wanted))
            continue;
        return workspace.selectAgent(agent->agentId()) ? agent->agentId()
                                                       : fail(workspace.workspaceError());
    }
    // None is: one starts there, with the CLI the config names for new agents
    // when it is installed, else the first the picker offers that is.
    const auto wanted_harness =
        workspace.agentDefaults().value(QStringLiteral("harness")).toString();
    QString first;
    QString chosen;
    for (const auto& value : workspace.availableHarnesses()) {
        const auto choice = value.toMap();
        const auto id = choice.value(QStringLiteral("id")).toString();
        if (!choice.value(QStringLiteral("installed")).toBool())
            continue;
        if (first.isEmpty())
            first = id;
        if (id == wanted_harness) {
            chosen = id;
            break;
        }
    }
    if (chosen.isEmpty() && first.isEmpty())
        return fail(QStringLiteral("No CLI to start an agent with is installed."));
    // As the new-agent form starts one with nothing chosen: in the folder the
    // person is in, named after it, with the CLI's own model and the mode the
    // config names, and shown.
    const auto id =
        workspace.startAgent({.category = workspace.activeCategoryId(),
                              .directory = wanted,
                              .title = conversations::elide_title(QDir(wanted).dirName(), 80),
                              .harness = chosen.isEmpty() ? first : chosen,
                              .machine = {},
                              .program = {},
                              .model = {},
                              .mode = {},
                              .effort = {},
                              .named = false,
                              .select = true,
                              .resume = {},
                              .prefill = {}});
    return id.isEmpty() ? fail(workspace.workspaceError()) : id;
}

void finish_entry(WorkspaceControl* control, Workspace& workspace, AppWindow& view,
                  const Entry& entry) {
    // A request from a terminal brings the window forward: the person's own
    // command asked for it, so taking the stage from the app in front is right.
    const auto show = [&view] {
        if (auto* window = view.window(); window != nullptr) {
            if (window->windowStates().testFlag(Qt::WindowMinimized))
                window->showNormal();
            else
                window->show();
            window->raise();
            window->requestActivate();
        }
        platform::activate_app();
    };
    if (control != nullptr)
        QObject::connect(control, &WorkspaceControl::showRequested, &view, show);
    if (!entry.plain || entry.directory.isEmpty())
        return;
    QString error;
    if (open_folder(workspace, entry.directory, &error).isEmpty())
        qWarning().noquote() << (error.isEmpty() ? QStringLiteral("The folder could not be opened")
                                                 : error);
}
} // namespace lapis::desktop
