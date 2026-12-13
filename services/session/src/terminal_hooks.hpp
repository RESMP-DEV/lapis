#ifndef LAPIS_TERMINAL_HOOKS_HPP
#define LAPIS_TERMINAL_HOOKS_HPP
#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QString>
#include <cstdint>
#include <lapis/session/attention.hpp>
#include <utility>
#include <vector>

namespace lapis::session {
// An agent on another machine runs behind ssh, where lapis's local hook
// socket cannot reach. Its hooks (Claude Code) or notify program (Codex)
// instead print private sequences to the agent's own terminal, which ssh
// already carries here. Codex has no hook socket, so a local Codex agent's
// notify program writes the same sequences to its terminal, and lapis's OMP
// extension does so for a local OMP agent:
//
//   ESC ] 7717 ; lapis-init ; <cli> ; <nonce> BEL    once, by lapis's launch
//   ESC ] 7717 ; lapis-event ; <nonce> ; <base64 JSON> BEL    per hook
//
// The remote shell makes the 32-hex-digit nonce just before starting the CLI
// and keeps it only in that process tree's environment; it is on no command
// line and in no file. The first init sequence binds it; later inits, and
// events without it, are ignored, so text the agent displays cannot pose as
// a hook. For a local Codex agent the session service makes the nonce and
// binds it itself (bind), so no init sequence is ever printed. A lapis Shell
// binds one nonce per CLI the same way, since any of them may be typed; each
// alias (shell_alias.hpp) writes its own frames. Every lapis
// sequence is removed from the output before the terminal sees it. Frames
// carry bounded metadata only, never prompts.
struct TerminalHookEvent {
    // "claude", "codex" or "omp" as bound by an init sequence; for a lapis
    // Shell, the alias whose nonce the frame carried.
    QString cli;
    QJsonObject source;
};

class NotifyTurnsTestAccess;

class TerminalHookChannel {
  public:
    static constexpr qsizetype max_sequence = qsizetype{24} * 1024;
    // A malformed candidate has no timeout in this synchronous parser.
    // Quarantine is bounded in output bytes so a stream without a terminator
    // cannot suppress the terminal forever.
    static constexpr qsizetype max_discard = max_sequence * 4;
    // The most CLIs one terminal binds (a lapis Shell binds one per alias).
    static constexpr std::size_t max_bindings = 8;
    // The output without lapis sequences, in order. A possible sequence cut
    // by the end of this read is held until the next one; it cannot draw
    // anything by itself. Authenticated events are appended to `events`.
    [[nodiscard]] QByteArray filter(QByteArrayView output, std::vector<TerminalHookEvent>& events);
    // Binds a nonce lapis made itself, as the init sequence would: a local
    // Codex agent's notify program is started with it in its environment, so
    // nothing ever prints it. False when the CLI or the nonce is bound
    // already, the values are not valid, or max_bindings are bound. Init
    // sequences are ignored once anything is bound.
    bool bind(QByteArrayView cli, QByteArrayView nonce);
    [[nodiscard]] bool bound() const { return !bindings_.empty(); }
    // The CLI of the first binding, or empty when nothing is bound.
    [[nodiscard]] QString cli() const {
        return bindings_.empty() ? QString() : bindings_.front().cli;
    }

  private:
    enum class DiscardResult : std::uint8_t { recover, partial, ready };

    struct Binding {
        QByteArray nonce;
        QString cli;
    };

    void accept(QByteArrayView body, std::vector<TerminalHookEvent>& events);
    [[nodiscard]] DiscardResult advance_discard(QByteArrayView data, qsizetype& discard_from);
    bool begin_oversized_discard(qsizetype candidate_size);
    QByteArray carry_;
    bool discarding_{};
    qsizetype discarded_{};
    std::vector<Binding> bindings_;
};

// Turn boundaries of a CLI whose only real signal is a finished turn: Codex
// runs its notify program when a turn completes and has no matching start
// signal, and lapis's OMP extension reports OMP's agent_end the same way. A
// completed turn is observed; once the person submits input the activity is
// unknown again, and the desktop falls back to its output estimate until the
// next completed turn.
class NotifyTurns {
  public:
    explicit NotifyTurns(attention::State& state, QString label = QStringLiteral("Codex notify"))
        : state_(state), label_(std::move(label)) {}
    // Whether the state changed.
    bool completed(const QJsonObject& source, attention::Tick now);
    bool submitted();
    [[nodiscard]] QString diagnostic() const;

  private:
    friend class NotifyTurnsTestAccess;

    attention::State& state_;
    QString label_;
    std::uint64_t sequence_{};
    bool skip_completion_{};
    bool prompt_active_{};
};
} // namespace lapis::session
#endif
