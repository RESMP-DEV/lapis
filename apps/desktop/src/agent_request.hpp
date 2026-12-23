#ifndef LAPIS_DESKTOP_AGENT_REQUEST_HPP
#define LAPIS_DESKTOP_AGENT_REQUEST_HPP

// An agent to start, before any launch words are made of it: what the
// new-agent form, the phone and the workspace control socket ask for.

#include <QString>

namespace lapis::desktop {

// An agent to start: a CLI in a folder, in a category, on this Mac or over ssh.
struct AgentRequest {
    QString category;
    QString directory; // on `machine`; ~ is that machine's home
    QString title;
    QString harness;
    QString machine; // an ssh host; empty for this Mac
    QString program; // the CLI's path on `machine`, when known
    QString model;   // passed with the CLI's model flag; empty for its default
    QString mode;    // ask, edits, plan, auto or full; empty for the CLI's own setting
    QString effort;  // low, medium, high, xhigh or max; empty for the CLI's own setting
    // An explicit form or wire title is someone's choice, even when it happens
    // to match the folder. A wire request that omits the title still gets the
    // generated folder default and can follow the conversation.
    bool named{};
    // Show it on the stage; otherwise the category's selection stays.
    bool select{};
    // A conversation to resume, as the CLI's resume option takes it.
    QString resume;
    // Text left in a Claude Code agent's prompt, unsent (its --prefill).
    QString prefill;
};

} // namespace lapis::desktop
#endif
