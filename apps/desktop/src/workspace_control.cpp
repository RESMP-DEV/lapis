#include "workspace_control.hpp"
#include "conversation_index.hpp"

#include "config.hpp"
#include "entry.hpp"
#include "platform/posix/local_endpoint.hpp"
#include "terminals.hpp"
#include "workspace.hpp"
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTimer>
#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <iterator>
#include <limits>
#include <memory>
#include <string_view>
#include <utility>

namespace lapis::desktop {
namespace {
constexpr qsizetype max_request = qsizetype{16} * 1024;
constexpr int idle_ms = 5000;

QByteArray reply(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}
QByteArray refusal(const QString& message) {
    return reply({{QStringLiteral("ok"), false}, {QStringLiteral("error"), message}});
}
// A JSON number Qt can pass to the workspace as requested, instead of silently
// turning it into the default zero.
[[nodiscard]] bool is_whole_position(const QJsonValue& value) {
    const auto number = value.toDouble();
    return value.isDouble() && std::isfinite(number) && number >= 0 &&
           number <= static_cast<double>(std::numeric_limits<int>::max()) &&
           number == std::trunc(number);
}
} // namespace

QString WorkspaceControl::path(const QString& registry) {
    return QDir(QFileInfo(registry).absolutePath())
        .filePath(QStringLiteral("workspace-control.sock"));
}

WorkspaceControl::WorkspaceControl(Workspace& workspace, bool host, QObject* parent)
    : QObject(parent), workspace_(workspace), host_(host) {
    // Only the process holding the registry lock gets here, so a socket left
    // at this path is from one that died.
    try {
        const auto endpoint = session::posix::prepare_endpoint(path(workspace_.storagePath()));
        QLocalServer::removeServer(endpoint);
        server_.setSocketOptions(QLocalServer::UserAccessOption);
        if (!server_.listen(endpoint))
            qWarning().noquote() << "Workspace requests unavailable:" << server_.errorString();
    } catch (const std::exception& error) {
        qWarning().noquote() << "Workspace requests unavailable:" << error.what();
    }
    connect(&server_, &QLocalServer::newConnection, this, &WorkspaceControl::accept);
}

WorkspaceControl::~WorkspaceControl() { server_.close(); }

void WorkspaceControl::accept() {
    while (auto* socket = server_.nextPendingConnection()) {
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        // A connection that sends nothing for a while is dropped. One that has
        // asked is kept until it is answered, however long its request takes.
        auto* idle = new QTimer(socket);
        idle->setSingleShot(true);
        connect(idle, &QTimer::timeout, socket, &QLocalSocket::abort);
        idle->start(idle_ms);
        auto buffer = std::make_shared<QByteArray>();
        connect(socket, &QLocalSocket::readyRead, this, [this, socket, buffer, idle] {
            *buffer += socket->readAll();
            const auto end = buffer->indexOf('\n');
            if (end < 0 && buffer->size() <= max_request)
                return;
            idle->stop();
            // One request per connection; anything after it is ignored.
            disconnect(socket, &QLocalSocket::readyRead, this, nullptr);
            socket->write(end < 0 || end > max_request
                              ? refusal(QStringLiteral("Request too large"))
                              : answer(buffer->left(end)));
            socket->disconnectFromServer();
        });
    }
}

QByteArray WorkspaceControl::answer(const QByteArray& line) {
    QJsonParseError parse{};
    const auto document = QJsonDocument::fromJson(line, &parse);
    if (parse.error != QJsonParseError::NoError || !document.isObject())
        return refusal(QStringLiteral("Malformed request"));
    const auto request = document.object();
    if (request.value(QStringLiteral("version")).toInt() != 1)
        return refusal(QStringLiteral("Unsupported request version"));
    using Handler = QByteArray (WorkspaceControl::*)(const QString&, const QJsonObject&);
    static constexpr auto handlers = std::to_array<std::pair<std::string_view, Handler>>({
        {"harnesses", &WorkspaceControl::harnesses},
        {"createAgent", &WorkspaceControl::create},
        {"createCategory", &WorkspaceControl::category},
        {"renameCategory", &WorkspaceControl::category},
        {"removeCategory", &WorkspaceControl::category},
        {"placeCategory", &WorkspaceControl::category},
        {"closeAgent", &WorkspaceControl::agent},
        {"renameAgent", &WorkspaceControl::agent},
        {"placeAgent", &WorkspaceControl::agent},
        {"restartAgent", &WorkspaceControl::agent},
        {"open", &WorkspaceControl::open},
        {"openTerminal", &WorkspaceControl::terminal},
        {"closeTerminal", &WorkspaceControl::terminal},
        {"settings", &WorkspaceControl::settings},
        {"changeSettings", &WorkspaceControl::settings},
        {"handover", &WorkspaceControl::handover},
    });
    const auto kind = request.value(QStringLiteral("request")).toString();
    for (const auto& [name, handler] : handlers)
        if (kind == QLatin1String(name.data(), static_cast<qsizetype>(name.size())))
            return (this->*handler)(kind, request);
    return refusal(QStringLiteral("Unknown request"));
}

QByteArray WorkspaceControl::refused() {
    auto message = workspace_.workspaceError();
    workspace_.clearError();
    return refusal(message.isEmpty() ? QStringLiteral("The Mac refused the change") : message);
}

QByteArray WorkspaceControl::harnesses(const QString& /*kind*/, const QJsonObject& /*request*/) {
    return reply(
        {{QStringLiteral("ok"), true},
         {QStringLiteral("harnesses"),
          QJsonArray::fromVariantList(workspace_.availableHarnesses())},
         {QStringLiteral("defaults"), QJsonObject::fromVariantMap(workspace_.agentDefaults())}});
}

// A terminal's `lapis [FOLDER]` (entry.hpp): the window comes forward with the
// agent open in that folder, or a new one there. The windowless host has no
// window and says so, so that lapis opens one and takes the workspace over.
QByteArray WorkspaceControl::open(const QString& /*kind*/, const QJsonObject& request) {
    if (host_)
        return reply(
            {{QStringLiteral("ok"), false},
             {QStringLiteral("error"), QStringLiteral("The windowless host has no window")},
             {QStringLiteral("host"), true}});
    if (!request.value(QStringLiteral("directory")).isString())
        return refusal(QStringLiteral("Missing directory"));
    QString id;
    const auto directory = request.value(QStringLiteral("directory")).toString().trimmed();
    if (!directory.isEmpty()) {
        QString error;
        id = open_folder(workspace_, directory, &error);
        if (id.isEmpty())
            return error.isEmpty() ? refused() : refusal(error);
    }
    QTimer::singleShot(0, this, &WorkspaceControl::showRequested);
    return reply({{QStringLiteral("ok"), true}, {QStringLiteral("id"), id}});
}

QByteArray WorkspaceControl::handover(const QString& /*kind*/, const QJsonObject& /*request*/) {
    if (!host_)
        return refusal(QStringLiteral("A lapis window keeps this workspace"));
    // After the reply is written.
    QTimer::singleShot(0, this, &WorkspaceControl::handoverRequested);
    return reply({{QStringLiteral("ok"), true}});
}

QByteArray WorkspaceControl::create(const QString& /*kind*/, const QJsonObject& request) {
    for (const auto* field : {"category", "harness", "directory"})
        if (!request.value(QLatin1String(field)).isString())
            return refusal(QStringLiteral("Missing %1").arg(QLatin1String(field)));
    const auto directory = request.value(QStringLiteral("directory")).toString().trimmed();
    auto title = request.value(QStringLiteral("title")).toString().trimmed();
    const bool named = !title.isEmpty();
    if (!named) {
        // As the desktop form does: the project folder's name.
        const auto parts = QDir::cleanPath(directory).split(QLatin1Char('/'));
        title = parts.constLast().isEmpty() ? QStringLiteral("/") : parts.constLast();
    }
    for (const auto* field : {"machine", "program", "title", "model", "mode", "effort", "resume"})
        if (request.contains(QLatin1String(field)) &&
            !request.value(QLatin1String(field)).isString())
            return refusal(QStringLiteral("Invalid %1").arg(QLatin1String(field)));
    const auto id =
        workspace_.startAgent({.category = request.value(QStringLiteral("category")).toString(),
                               .directory = directory,
                               .title = conversations::elide_title(title, 80),
                               .harness = request.value(QStringLiteral("harness")).toString(),
                               .machine = request.value(QStringLiteral("machine")).toString(),
                               .program = request.value(QStringLiteral("program")).toString(),
                               .model = request.value(QStringLiteral("model")).toString(),
                               .mode = request.value(QStringLiteral("mode")).toString(),
                               .effort = request.value(QStringLiteral("effort")).toString(),
                               .named = named,
                               .select = false,
                               .resume = request.value(QStringLiteral("resume")).toString(),
                               .prefill = {}});
    if (id.isEmpty())
        return refused();
    const auto* item = workspace_.agent(id);
    return reply({{QStringLiteral("ok"), true},
                  {QStringLiteral("id"), id},
                  {QStringLiteral("updating"), item != nullptr && item->updating()}});
}

// Categories change as the Mac's own commands change them, under the same
// rules (a removed category must be empty, and one always stays), while the
// window keeps the category it shows.
QByteArray WorkspaceControl::category(const QString& kind, const QJsonObject& request) {
    const auto id = request.value(QStringLiteral("id")).toString();
    const auto name = request.value(QStringLiteral("name"));
    if (kind == QStringLiteral("createCategory") || kind == QStringLiteral("renameCategory")) {
        if (!name.isString())
            return refusal(QStringLiteral("Missing name"));
        if (kind == QStringLiteral("renameCategory"))
            return workspace_.renameCategory(id, name.toString())
                       ? reply({{QStringLiteral("ok"), true}})
                       : refused();
        const auto made = workspace_.createCategory(name.toString());
        return made.isEmpty() ? refused()
                              : reply({{QStringLiteral("ok"), true}, {QStringLiteral("id"), made}});
    }
    if (kind == QStringLiteral("removeCategory"))
        return workspace_.removeCategory(id) ? reply({{QStringLiteral("ok"), true}}) : refused();
    const auto index = request.value(QStringLiteral("index"));
    if (!is_whole_position(index))
        return refusal(QStringLiteral("Invalid index"));
    return workspace_.placeCategory(id, index.toInt()) ? reply({{QStringLiteral("ok"), true}})
                                                       : refused();
}

// Ends the agent, as Command-W on the Mac does after it asks; names it as
// Rename agent does there (that name stays over its conversation's title);
// puts it at a position in a category's strip; or restarts it once stopped.
QByteArray WorkspaceControl::agent(const QString& kind, const QJsonObject& request) {
    const auto id = request.value(QStringLiteral("id")).toString();
    if (workspace_.agent(id) == nullptr)
        return refusal(QStringLiteral("No such agent"));
    bool done = false;
    if (kind == QStringLiteral("renameAgent")) {
        const auto title = request.value(QStringLiteral("title"));
        if (!title.isString())
            return refusal(QStringLiteral("Missing title"));
        done = workspace_.renameAgent(id, title.toString());
    } else if (kind == QStringLiteral("placeAgent")) {
        const auto category = request.value(QStringLiteral("category"));
        const auto index = request.value(QStringLiteral("index"));
        if (!category.isString() || !is_whole_position(index))
            return refusal(QStringLiteral("Missing category or index"));
        done = workspace_.placeAgents({id}, category.toString(), index.toInt());
    } else if (kind == QStringLiteral("restartAgent")) {
        done = workspace_.restartAgent(id);
    } else if (kind == QStringLiteral("closeAgent")) {
        done = workspace_.closeAgent(id, false);
    } else {
        return refusal(QStringLiteral("Unsupported agent request"));
    }
    return done ? reply({{QStringLiteral("ok"), true}}) : refused();
}

// A plain shell on a machine, apart from agents; one per machine.
QByteArray WorkspaceControl::terminal(const QString& kind, const QJsonObject& request) {
    if (terminals_ == nullptr)
        return refusal(QStringLiteral("Terminals are not available"));
    if (kind == QStringLiteral("closeTerminal"))
        return terminals_->close(request.value(QStringLiteral("id")).toString())
                   ? reply({{QStringLiteral("ok"), true}})
                   : refusal(QStringLiteral("No such terminal"));
    const auto machine = request.value(QStringLiteral("machine"));
    if (!machine.isString() && !machine.isUndefined())
        return refusal(QStringLiteral("Invalid machine"));
    const auto id = terminals_->open(machine.toString());
    return id.isEmpty() ? refusal(terminals_->error())
                        : reply({{QStringLiteral("ok"), true}, {QStringLiteral("id"), id}});
}

namespace {
// The Mac's settings that matter away from it, which its Settings window
// also sets: staying awake for the phone and the Mac's alerts. How the window
// looks stays the Mac's to choose.
struct Switch {
    std::string_view name;
    std::optional<bool> Config::RemoteSettingsPatch::* field{};
    bool (Config::*get)() const {};
};
constexpr auto switches = std::to_array<Switch>({
    {"keepAwake", &Config::RemoteSettingsPatch::keepAwake, &Config::keepAwake},
    {"finishSound", &Config::RemoteSettingsPatch::finishSound, &Config::finishSound},
});
// Settings of retired features: the repeating request chime (alertSound,
// alertRepeat), the plan usage meter (showUsage) and background notifications
// (notify). Phone builds from before their removal still send them and
// require them in the answer, so a change to any is accepted and ignored, and
// the answer reports them as off.
struct Retired {
    std::string_view name;
    bool is_switch{}; // reported as false; otherwise as `count`
    int count{};
};
constexpr auto retired = std::to_array<Retired>({
    {.name = "alertSound", .is_switch = true},
    {.name = "alertRepeat", .count = 1},
    {.name = "showUsage", .is_switch = true},
    {.name = "notify", .is_switch = true},
});

QString text(std::string_view name) {
    return QString::fromLatin1(name.data(), static_cast<qsizetype>(name.size()));
}

QJsonObject current_settings(const Config& config) {
    QJsonObject values;
    for (const auto& item : retired)
        values.insert(text(item.name), item.is_switch ? QJsonValue(false) : QJsonValue(item.count));
    for (const auto& item : switches)
        values.insert(text(item.name), (config.*item.get)());
    return values;
}

// Why `changes` cannot be applied, or empty. Nothing is applied unless every
// present value has the type the Mac accepts.
QString invalid_change(const QJsonObject& changes) {
    for (auto entry = changes.begin(); entry != changes.end(); ++entry) {
        if (std::any_of(retired.begin(), retired.end(),
                        [&](const auto& item) { return entry.key() == text(item.name); }))
            continue;
        const bool is_switch = std::any_of(switches.begin(), switches.end(), [&](const auto& item) {
            return entry.key() == text(item.name);
        });
        if (!is_switch || !entry.value().isBool())
            return QStringLiteral("Invalid setting %1").arg(entry.key());
    }
    return {};
}
} // namespace

QByteArray WorkspaceControl::settings(const QString& kind, const QJsonObject& request) {
    if (config_ == nullptr)
        return refusal(QStringLiteral("Settings are not available"));
    if (kind == QStringLiteral("changeSettings")) {
        const auto field = request.value(QStringLiteral("settings"));
        if (!field.isObject())
            return refusal(QStringLiteral("Missing settings"));
        const auto changes = field.toObject();
        if (const auto problem = invalid_change(changes); !problem.isEmpty())
            return refusal(problem);
        Config::RemoteSettingsPatch patch;
        for (const auto& item : switches)
            if (const auto value = changes.value(text(item.name)); value.isBool())
                patch.*item.field = value.toBool();
        QString problem;
        if (!config_->applyRemoteSettings(patch, &problem))
            return reply({{QStringLiteral("ok"), false},
                          {QStringLiteral("error"), problem},
                          {QStringLiteral("settings"), current_settings(*config_)}});
    }
    return reply(
        {{QStringLiteral("ok"), true}, {QStringLiteral("settings"), current_settings(*config_)}});
}

bool WorkspaceControl::requestHandover(const QString& registry) {
    QLocalSocket socket;
    socket.connectToServer(path(registry));
    if (!socket.waitForConnected(500))
        return false;
    socket.write(R"({"version":1,"request":"handover"})"
                 "\n");
    if (!socket.waitForBytesWritten(500))
        return false;
    QByteArray answer;
    while (!answer.contains('\n') && answer.size() < 4096 && socket.waitForReadyRead(1000))
        answer += socket.readAll();
    return QJsonDocument::fromJson(answer.trimmed()).object().value(QStringLiteral("ok")).toBool();
}
} // namespace lapis::desktop
