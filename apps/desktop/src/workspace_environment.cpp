#include "workspace.hpp"

#include "platform/posix/private_file.hpp"
#include "transcript.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>

#include <array>

namespace lapis::desktop {
namespace {
// Writes `content` to `path` atomically and owner-only.
bool update_private_file(const QString& path, const QByteArray& content) {
    QString error;
    if (!session::posix::write_private_file(path, content, &error)) {
        qWarning().noquote() << "lapis cannot write" << error;
        return false;
    }
    return true;
}
// A fresh 32-hex-digit nonce for the terminal hook channel.
QString hook_nonce() {
    std::array<quint32, 4> words{};
    QRandomGenerator::system()->fillRange(words.data(), words.size());
    QString text;
    for (const auto word : words)
        text += QStringLiteral("%1").arg(word, 8, 16, QLatin1Char('0'));
    return text;
}
// OMP has no hook socket or observer, so its turns are reported by an
// extension the overlay below loads. It prints the terminal sequences of the
// session service's terminal_hooks.hpp with the nonce lapis puts in OMP's
// environment, from the top-level agent only (OMP rebinds extensions to every
// subagent). OMP does not expose an agent identity in ExtensionContext, but
// its top-level TUI runner is mode "tui" while rebound subagent runners stay
// in the default print mode. Without the nonce, as in an OMP lapis did not
// start, it prints nothing. Frames carry the event name and OMP's session id,
// never text.
constexpr char kOmpTurnsExtension[] =
    R"ts(// Written by lapis: report this OMP agent's turns to lapis.
const nonce = process.env.LAPIS_HOOK_NONCE ?? "";
// The run of the alias this OMP belongs to, as its start frame names it.
const inv = process.env.LAPIS_INVOCATION ?? "";
let bound = false;
function send(event: Record<string, string>) {
  const body = Buffer.from(JSON.stringify(event)).toString("base64");
  process.stdout.write(`\x1b]7717;lapis-event;${nonce};${body}\x07`);
}
export default function lapisTurns(api: any) {
  if (!/^[0-9a-f]{32}$/.test(nonce)) return;
  const run = /^[0-9a-f]{32}$/.test(inv) ? { inv } : {};
  const main = (ctx: any) => ctx?.mode === "tui";
  const report = (type: string) => (_event: unknown, ctx: any) => {
    if (!main(ctx)) return;
    if (!bound) {
      process.stdout.write(`\x1b]7717;lapis-init;omp;${nonce}\x07`);
      bound = true;
    }
    const session = ctx?.sessionManager?.getSessionId?.();
    send(
      typeof session === "string" && session
        ? { type, session_id: session, ...run }
        : { type, ...run },
    );
  };
  api.on("session_start", report("session_start"));
  api.on("session_switch", report("session_switch"));
  api.on("agent_end", report("agent_end"));
}
)ts";
// lapis's OMP config overlay (PI_CONFIG_FILES). OMP's main UI is inline, and
// its default `tui.resizeScrollback` rebuild erases the scrollback and replays
// the whole transcript on every settled resize; lapis shows that as the
// conversation scrolling past, so the overlay keeps the repaint to the
// viewport. It also loads the turn extension above.
QString omp_overlay(const QString& directory) {
    if (directory.isEmpty())
        return {};
    const QDir root(directory);
    const auto extension = root.filePath(QStringLiteral("omp-lapis-turns.ts"));
    if (!update_private_file(extension, QByteArray(kOmpTurnsExtension)))
        return {};
    const auto path = root.filePath(QStringLiteral("omp-lapis.yml"));
    const QByteArray content =
        "# Written by lapis: keep an inline OMP transcript in place when the\n"
        "# terminal resizes; the default rebuild erases and replays every row.\n"
        "tui:\n  resizeScrollback: preserve\n"
        "# Report this agent's turns to lapis.\n"
        "extensions:\n  - " +
        QJsonDocument(QJsonArray{extension}).toJson(QJsonDocument::Compact).mid(1).chopped(1) +
        "\n";
    return update_private_file(path, content) ? path : QString();
}
} // namespace

QByteArray omp_turns_extension() { return QByteArray(kOmpTurnsExtension); }

void Workspace::prepareStart(AgentRecord& agent, Agent& item) {
    QHash<QString, QString> environment;
    // Charts a local agent draws follow the visual view's theme: matplotlib
    // reads the style lapis writes, and other plotting code can read the
    // palette. Only once the view has written one, and never over a
    // MATPLOTLIBRC the person set.
    const auto charts = transcript::chart_style_folder();
    if (!remoteCommand(agent.launch) && QFile::exists(charts + QStringLiteral("/matplotlibrc")) &&
        qEnvironmentVariableIsEmpty("MATPLOTLIBRC")) {
        environment.insert(QStringLiteral("MATPLOTLIBRC"), charts);
        environment.insert(QStringLiteral("LAPIS_CHART_PALETTE"),
                           charts + QStringLiteral("/palette.json"));
    }
    if (agent.harness == QLatin1String("shell") && !remoteCommand(agent.launch))
        environment.insert(alias_environment());
    if (agent.harness == QLatin1String("omp") && !remoteCommand(agent.launch)) {
        const auto overlay = omp_overlay(QFileInfo(storage_path_).absolutePath());
        if (!overlay.isEmpty()) {
            // Append to a user's overlays rather than replace them.
            const auto existing = qEnvironmentVariable("PI_CONFIG_FILES");
            environment.insert(QStringLiteral("PI_CONFIG_FILES"),
                               existing.isEmpty() ? overlay
                                                  : existing + QDir::listSeparator() + overlay);
            environment.insert(QStringLiteral("LAPIS_HOOK_NONCE"), hook_nonce());
        }
    }
    if (remoteCommand(agent.launch))
        agent.launch.arguments.last().remove(retiredPlanPreamble());
    item.setServiceEnvironment(std::move(environment));
}
QHash<QString, QString> Workspace::alias_environment() const {
    AliasSources sources;
    sources.fallback_mode = agent_defaults_.mode;
    sources.configured = harness_arguments_;
    // Before there is a private folder (an explicit launch) nothing is written.
    sources.omp_overlay =
        omp_overlay(storage_path_.isEmpty() ? QString() : QFileInfo(storage_path_).absolutePath());
    for (const auto& harness : harnesses())
        sources.programs.insert(harness.id, harness_program(harness.id));
    return {{QStringLiteral("LAPIS_ALIASES"), alias_settings(sources)}};
}
} // namespace lapis::desktop
