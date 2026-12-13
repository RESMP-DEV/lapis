// The config's "newAgent" section, the defaults of the new-agent form. It
// lives in its own unit: config.cpp is at its line budget.
#include "config.hpp"
#include "workspace_launch.hpp"

#include <QJsonValue>

namespace lapis::desktop {

// Paths are kept as written (~ is the machine's home); the new-agent forms
// check them where they are used.
void Config::load_agent_defaults(const QJsonValue& value) {
    const auto section = value.toObject();
    const auto text = [](const QJsonValue& item) {
        const auto string = item.toString().trimmed();
        return string.size() <= 4096 && !string.contains(QChar::Null) ? string : QString();
    };
    agent_defaults_.harness = text(section.value(QStringLiteral("harness")));
    agent_defaults_.folder = text(section.value(QStringLiteral("folder")));
    agent_defaults_.folderRoots = {QStringLiteral("~")};
    const auto roots = section.value(QStringLiteral("folderRoots"));
    if (roots.isArray()) {
        agent_defaults_.folderRoots.clear();
        for (const auto& item : roots.toArray()) {
            const auto root = text(item);
            if (!root.isEmpty() && agent_defaults_.folderRoots.size() < kMaximumFolderRoots)
                agent_defaults_.folderRoots << root;
        }
    }
    const auto mode = text(section.value(QStringLiteral("mode")));
    if (validApprovalMode(mode))
        agent_defaults_.mode = mode;
    const auto machines = section.value(QStringLiteral("machines")).toObject();
    for (auto it = machines.begin(); it != machines.end() && it.key().size() <= 128; ++it) {
        const auto folder = text(it.value().toObject().value(QStringLiteral("folder")));
        if (!folder.isEmpty())
            agent_defaults_.machineFolders.insert(it.key(), folder);
    }
    const auto models = section.value(QStringLiteral("models")).toObject();
    for (auto it = models.begin(); it != models.end(); ++it) {
        QStringList names;
        for (const auto& item : it.value().toArray()) {
            const auto name = text(item);
            if (!name.isEmpty() && !name.startsWith(QLatin1Char('-')) && names.size() < 24)
                names << name;
        }
        agent_defaults_.models.insert(it.key(), names);
    }
}
} // namespace lapis::desktop
