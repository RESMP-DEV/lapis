// AgentStatePublisher writes what the window knows about each agent to
// runtime/agent_state.json for other local readers (lapis-peers): owner-only,
// replaced atomically, rate-limited publish-to-publish, and only on change.
#include "agent_state.hpp"
#include "workspace.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <functional>
#include <iostream>
#include <stdexcept>

using lapis::desktop::Agent;
using lapis::desktop::AgentStatePublisher;
using lapis::desktop::Workspace;
using lapis::desktop::WorkspaceMode;

namespace {
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
bool waitFor(const std::function<bool()>& done, int ms = 5000) {
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    return done();
}
QJsonObject read(const QString& path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object()
                                          : QJsonObject{};
}
QJsonObject agent(const QJsonObject& state, const QString& id) {
    for (const auto& value : state.value(QStringLiteral("agents")).toArray())
        if (value.toObject().value(QStringLiteral("id")).toString() == id)
            return value.toObject();
    return {};
}

void publishesEachAgentPrivately() {
    QTemporaryDir directory;
    require(directory.isValid(), "fixture directory");
    Workspace workspace(WorkspaceMode::fixture);
    require(workspace.selectAgent(QStringLiteral("renderer")), "show the renderer");
    const auto path = directory.filePath(QStringLiteral("agent_state.json"));
    QElapsedTimer clock;
    clock.start();
    AgentStatePublisher publisher(workspace, nullptr, path, 400);
    require(waitFor([&] { return publisher.writes() == 1; }), "the first state is published");
    require(clock.elapsed() < 380, "the first state is not held for the interval");
    publisher.waitForWrites();
    const auto state = read(path);
    require(state.value(QStringLiteral("version")).toInt() == AgentStatePublisher::version &&
                state.value(QStringLiteral("pid")).toInteger() ==
                    QCoreApplication::applicationPid() &&
                state.value(QStringLiteral("publishedAtMs")).toInteger() > 0,
            "versioned, with the writer and the time");
    require(state.value(QStringLiteral("agents")).toArray().size() == workspace.agents().size(),
            "every agent, in workspace order");
    const auto quiet = agent(state, QStringLiteral("agent"));
    require(quiet.value(QStringLiteral("requests")).toInt() == 0 &&
                !quiet.contains(QStringLiteral("request")) &&
                !quiet.contains(QStringLiteral("offer")) &&
                !quiet.value(QStringLiteral("status")).toString().isEmpty(),
            "status without requests or an offer");
    require(QFile::permissions(path) ==
                (QFile::ReadOwner | QFile::WriteOwner | QFile::ReadUser | QFile::WriteUser),
            "owner-only");

    // A burst inside the interval is written once, at the deadline, newest.
    clock.restart();
    require(workspace.replayAttention(QStringLiteral("arrival")), "a request arrives");
    require(waitFor([&] { return publisher.writes() == 2; }), "the request is published");
    require(clock.elapsed() >= 300, "a change inside the interval waits for its deadline");
    publisher.waitForWrites();
    const auto asked = agent(read(path), QStringLiteral("agent"));
    require(asked.value(QStringLiteral("requests")).toInt() == 1 &&
                asked.value(QStringLiteral("request")).toString() ==
                    QLatin1String("Review the next step") &&
                asked.value(QStringLiteral("unseen")).toBool() &&
                asked.value(QStringLiteral("neededAtMs")).toInteger() > 0 &&
                asked.value(QStringLiteral("turnAtMs")).toInteger() > 0,
            "the request, its reason and when it began to wait");

    // Adding and selecting a category is now part of the published ground
    // truth: activeCategoryId changes, so this must be written.
    require(workspace.addCategory(QStringLiteral("Research")), "a new category");
    require(waitFor([&] { return publisher.writes() == 3; }), "the category is published");
    publisher.waitForWrites();
    const auto categoryState = read(path);
    require(categoryState.value(QStringLiteral("activeCategoryId")).toString() ==
                workspace.activeCategoryId(),
            "the active category follows a new category");
    // Selecting the active category again changes nothing to publish.
    require(workspace.selectCategory(workspace.activeCategoryId()),
            "the active category can be selected again");
    QElapsedTimer settle;
    settle.start();
    while (settle.elapsed() < 700) // labeled negative interval: past one deadline
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    require(publisher.writes() == 3, "an unchanged state is not rewritten");
}

void publishesFocusAndAgentGroundTruth() {
    QTemporaryDir directory;
    require(directory.isValid(), "fixture directory");
    Workspace workspace(WorkspaceMode::fixture);
    require(workspace.addFixtureAgent(QStringLiteral("ground"), QStringLiteral("Ground truth"),
                                      workspace.activeCategoryId(), QStringLiteral("codex"), ""),
            "an agent with testable identity");
    require(workspace.addFixtureAgent(QStringLiteral("ground2"), QStringLiteral("Second ground"),
                                      workspace.activeCategoryId(), QStringLiteral("codex"), ""),
            "a second agent in the same category");
    require(workspace.selectAgent(QStringLiteral("ground")), "show the ground-truth agent");
    AgentStatePublisher publisher(workspace, nullptr,
                                  directory.filePath(QStringLiteral("agent_state.json")), 0);
    require(waitFor([&] { return publisher.writes() == 1; }), "the focused state is published");
    publisher.waitForWrites();
    auto state = read(publisher.path());
    require(state.value(QStringLiteral("focusedId")).toString() == QStringLiteral("ground") &&
                state.value(QStringLiteral("activeCategoryId")).toString() ==
                    workspace.activeCategoryId(),
            "the stage and active category are identified");
    const auto focused = agent(state, QStringLiteral("ground"));
    require(focused.value(QStringLiteral("harnessId")).toString() == QStringLiteral("codex") &&
                focused.value(QStringLiteral("title")).toString() ==
                    QStringLiteral("Ground truth") &&
                agent(state, QStringLiteral("renderer"))
                        .value(QStringLiteral("directory"))
                        .toString() == QStringLiteral("lapis/apps/desktop"),
            "exact agent identity is present");

    // A rename after publication is an identity change and must republish.
    require(workspace.renameAgent(QStringLiteral("ground"), QStringLiteral("Renamed ground")),
            "rename the focused agent");
    require(waitFor([&] { return publisher.writes() == 2; }), "the rename is republished");
    publisher.waitForWrites();
    require(agent(read(publisher.path()), QStringLiteral("ground"))
                    .value(QStringLiteral("title"))
                    .toString() == QStringLiteral("Renamed ground"),
            "the published title follows the rename");

    // Selecting the focused agent again is not a change to publish.
    require(workspace.selectAgent(QStringLiteral("ground")), "the focus can be selected again");
    QElapsedTimer settle;
    settle.start();
    while (settle.elapsed() < 100) // a few event-loop passes past interval zero
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    require(publisher.writes() == 2, "an unchanged focus is not rewritten");

    require(workspace.selectAgent(QStringLiteral("renderer")), "switch focus");
    require(waitFor([&] { return publisher.writes() == 3; }), "focus is republished");
    publisher.waitForWrites();
    state = read(publisher.path());
    require(state.value(QStringLiteral("focusedId")).toString() == QStringLiteral("renderer") &&
                agent(state, QStringLiteral("ground")).value(QStringLiteral("harnessId")) ==
                    QStringLiteral("codex"),
            "a changed focus identifies the new stage");

    require(workspace.addCategory(QStringLiteral("Empty")), "add an empty category");
    const auto empty = workspace.activeCategoryId();
    require(workspace.selectCategory(empty), "show no agent");
    require(workspace.focusedAgent() == nullptr, "the empty category has no focus");
    require(waitFor([&] { return publisher.writes() == 4; }), "the category is republished");
    publisher.waitForWrites();
    state = read(publisher.path());
    require(state.value(QStringLiteral("focusedId")).isNull() &&
                state.value(QStringLiteral("activeCategoryId")).toString() == empty,
            "no focus is null while the category stays identified");

    // A workspace can have no active category; the field stays JSON null.
    workspace.setFixtureActiveCategory(QString{});
    require(waitFor([&] { return publisher.writes() == 5; }), "the empty category is republished");
    publisher.waitForWrites();
    require(read(publisher.path()).value(QStringLiteral("activeCategoryId")).isNull(),
            "no active category is null");

    // Removing the focused agent hands focus to the remaining neighbor.
    require(workspace.selectAgent(QStringLiteral("ground2")), "focus the last agent");
    require(waitFor([&] { return publisher.writes() == 6; }), "the restored focus is published");
    require(workspace.removeAgent(QStringLiteral("ground2")), "remove the focused agent");
    require(waitFor([&] { return publisher.writes() == 7; }), "the removal is republished");
    publisher.waitForWrites();
    state = read(publisher.path());
    require(state.value(QStringLiteral("focusedId")).toString() == QStringLiteral("ground"),
            "focus moves to the remaining neighbor");
}

void publishesLinkFolderAndRestoresFixtureFocus() {
    QTemporaryDir directory;
    require(directory.isValid(), "fixture directory");
    Workspace workspace(WorkspaceMode::fixture);
    require(workspace.addFixtureAgent(QStringLiteral("first"), QStringLiteral("First"),
                                      workspace.activeCategoryId(), QStringLiteral("codex"), ""),
            "the first fixture agent");
    require(workspace.addFixtureAgent(QStringLiteral("second"), QStringLiteral("Second"),
                                      workspace.activeCategoryId(), QStringLiteral("codex"), ""),
            "the second fixture agent");
    require(workspace.selectAgent(QStringLiteral("first")), "focus the first agent");
    AgentStatePublisher publisher(workspace, nullptr,
                                  directory.filePath(QStringLiteral("agent_state.json")), 0);
    require(waitFor([&] { return publisher.writes() == 1; }), "the initial state is published");
    publisher.waitForWrites();

    // A fixture category switch restores the category's own selection, so the
    // published focus never names an agent outside activeCategoryId.
    const auto original = workspace.activeCategoryId();
    require(workspace.addCategory(QStringLiteral("Elsewhere")), "add an empty category");
    const auto elsewhere = workspace.activeCategoryId();
    require(workspace.selectCategory(elsewhere), "leave the first category");
    require(waitFor([&] { return publisher.writes() == 2; }), "the empty focus is published");
    publisher.waitForWrites();
    require(read(publisher.path()).value(QStringLiteral("focusedId")).isNull(),
            "the empty category has no focus");
    workspace.setFixtureActiveCategory(original);
    require(waitFor([&] { return publisher.writes() == 3; }), "the fixture focus is published");
    publisher.waitForWrites();
    const auto focused = read(publisher.path()).value(QStringLiteral("focusedId")).toString();
    require(focused == QStringLiteral("first"), "the category selection is restored");
    bool focused_in_category = false;
    for (const auto& value : workspace.categoryAgents())
        if (const auto* item = value.value<Agent*>(); item != nullptr && item->agentId() == focused)
            focused_in_category = true;
    require(focused_in_category, "the restored focus is inside the active category");

    // Identity changes through the agent itself publish the link folder, and
    // setting the same folder again is not a change to publish.
    auto* mutable_first = workspace.focusedAgent();
    require(mutable_first != nullptr, "find the fixture agent");
    require(mutable_first->agentId() == QStringLiteral("first"), "the fixture agent is focused");
    mutable_first->setLinkFolder(QStringLiteral("Shared transcripts"));
    require(waitFor([&] { return publisher.writes() == 4; }), "the link folder is published");
    publisher.waitForWrites();
    require(agent(read(publisher.path()), QStringLiteral("first"))
                    .value(QStringLiteral("linkFolder"))
                    .toString() == QStringLiteral("Shared transcripts"),
            "the published link folder follows the agent");
    mutable_first->setLinkFolder(QStringLiteral("Shared transcripts"));
    QElapsedTimer settle;
    settle.start();
    while (settle.elapsed() < 100) // a few event-loop passes past interval zero
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
    require(publisher.writes() == 4, "an unchanged link folder is not rewritten");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("lapis"));
    try {
        publishesEachAgentPrivately();
        publishesFocusAndAgentGroundTruth();
        publishesLinkFolderAndRestoresFixtureFocus();
    } catch (const std::exception& error) {
        std::cerr << "agent state test failed: " << error.what() << '\n';
        return 1;
    }
    std::cout << "agent state tests passed\n";
    return 0;
}
