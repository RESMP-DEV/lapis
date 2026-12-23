#include "agent_state.hpp"
#include "next_prompt.hpp"
#include "workspace.hpp"

#include "platform/posix/private_file.hpp"
#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <algorithm>
#include <utility>

namespace lapis::desktop {
namespace {
constexpr qsizetype kReasonLimit = 256;

bool write_private(const QString& path, const QByteArray& bytes) {
    QString error;
    if (!session::posix::write_private_file(path, bytes, &error)) {
        qWarning().noquote() << "Agent state not published:" << error;
        return false;
    }
    return true;
}
} // namespace

AgentStatePublisher::AgentStatePublisher(Workspace& workspace, NextPrompt* next, QString path,
                                         int interval_ms, QObject* parent)
    : QObject(parent), workspace_(workspace), next_(next), path_(std::move(path)),
      interval_ms_(std::max(0, interval_ms)) {
    writer_.setMaxThreadCount(1);
    timer_.setSingleShot(true);
    connect(&timer_, &QTimer::timeout, this, &AgentStatePublisher::publish);
    connect(&workspace_, &Workspace::agentsChanged, this, [this] {
        watchAgents();
        changed();
    });
    connect(&workspace_, &Workspace::categoriesChanged, this, &AgentStatePublisher::changed);
    connect(&workspace_, &Workspace::focusChanged, this, &AgentStatePublisher::changed);
    connect(&workspace_, &Workspace::parkedChanged, this, &AgentStatePublisher::changed);
    connect(&workspace_, &Workspace::categoryChanged, this, &AgentStatePublisher::changed);
    connect(&workspace_, &Workspace::turnFinished, this, [this](Agent* item) {
        if (item != nullptr)
            turn_at_ms_.insert(item->agentId(), QDateTime::currentMSecsSinceEpoch());
        changed();
    });
    if (next_) {
        connect(next_, &NextPrompt::changed, this, &AgentStatePublisher::changed);
        connect(next_, &NextPrompt::seenChanged, this, &AgentStatePublisher::changed);
    }
    watchAgents();
    changed();
}

AgentStatePublisher::~AgentStatePublisher() { writer_.waitForDone(); }

void AgentStatePublisher::watchAgents() {
    QSet<QString> live;
    for (const auto& value : workspace_.agents()) {
        auto* item = value.value<Agent*>();
        if (item == nullptr)
            continue;
        live.insert(item->agentId());
        connect(item, &Agent::identityChanged, this, &AgentStatePublisher::changed,
                Qt::UniqueConnection);
        connect(item, &Agent::statusChanged, this, &AgentStatePublisher::changed,
                Qt::UniqueConnection);
        connect(item, &Agent::attentionChanged, this, &AgentStatePublisher::changed,
                Qt::UniqueConnection);
        connect(item, &Agent::unseenChanged, this, &AgentStatePublisher::changed,
                Qt::UniqueConnection);
    }
    // Agents that were removed keep no turn time.
    turn_at_ms_.removeIf([&live](auto entry) { return !live.contains(entry.key()); });
}

void AgentStatePublisher::changed() {
    if (timer_.isActive())
        return; // the pending deadline publishes the newest state
    const qint64 since = since_publish_.isValid() ? since_publish_.elapsed() : interval_ms_;
    timer_.start(static_cast<int>(std::max<qint64>(0, interval_ms_ - since)));
}

QJsonObject AgentStatePublisher::state() const {
    QJsonArray agents;
    for (const auto& value : workspace_.agents()) {
        const auto* item = value.value<Agent*>();
        if (item == nullptr)
            continue;
        const auto& id = item->agentId();
        QJsonObject agent{{QStringLiteral("id"), id},
                          {QStringLiteral("status"), item->statusKind()},
                          {QStringLiteral("harnessId"), item->harnessId()},
                          {QStringLiteral("directory"), item->directory()},
                          {QStringLiteral("title"), item->title()},
                          {QStringLiteral("linkFolder"), item->linkFolder()},
                          {QStringLiteral("unseen"), item->unseen()},
                          {QStringLiteral("requests"), item->attentionCount()},
                          {QStringLiteral("neededAtMs"), item->neededAtMs()},
                          {QStringLiteral("turnAtMs"), turn_at_ms_.value(id)}};
        if (item->attentionPending())
            agent.insert(QStringLiteral("request"), item->attentionReason().left(kReasonLimit));
        if (const auto parked = workspace_.parkedAtMs(id); parked > 0)
            agent.insert(QStringLiteral("parkedAtMs"), parked);
        if (next_)
            if (const auto offer = next_->offerState(id); !offer.isEmpty())
                agent.insert(QStringLiteral("offer"), offer);
        agents.append(agent);
    }
    auto* focused = workspace_.focusedAgent();
    return {{QStringLiteral("version"), version},
            {QStringLiteral("pid"), QCoreApplication::applicationPid()},
            {QStringLiteral("focusedId"), focused ? QJsonValue(focused->agentId()) : QJsonValue()},
            {QStringLiteral("activeCategoryId"), workspace_.activeCategoryId().isEmpty()
                                                     ? QJsonValue()
                                                     : QJsonValue(workspace_.activeCategoryId())},
            {QStringLiteral("agents"), agents}};
}

QByteArray AgentStatePublisher::document() const {
    return QJsonDocument(state()).toJson(QJsonDocument::Compact);
}

void AgentStatePublisher::publish() {
    since_publish_.start();
    auto object = state();
    auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
    if (bytes == last_)
        return;
    last_ = std::move(bytes);
    // The time is added after the comparison so an unchanged state is not
    // rewritten just because the clock moved.
    object.insert(QStringLiteral("publishedAtMs"), QDateTime::currentMSecsSinceEpoch());
    ++writes_;
    writer_.start([this, path = path_, out = QJsonDocument(object).toJson(QJsonDocument::Compact)] {
        if (write_private(path, out))
            return;
        // Not on disk: forget it so the same state is written again.
        QMetaObject::invokeMethod(
            this,
            [this] {
                last_.clear();
                changed();
            },
            Qt::QueuedConnection);
    });
}

void AgentStatePublisher::waitForWrites() { writer_.waitForDone(); }
} // namespace lapis::desktop
