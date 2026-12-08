// Claude Code session JSONL records as the visual view's items. The record
// types and fields are those Claude Code writes; see ClaudeReader in
// transcript.hpp.
#include "transcript.hpp"
#include "transcript_parts.hpp"

#include <QByteArrayView>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

namespace lapis::desktop::transcript {
using namespace detail;

namespace {
// The API name for a model as /model reports it: "Opus 5.5 (1M context)"
// is "claude-opus-5-5[1m]"; an API name stays as it is.
QString model_id(QString shown) {
    shown = without_escapes(shown).remove(QLatin1Char('`')).trimmed();
    if (shown.startsWith(QLatin1String("claude-")) ||
        shown.startsWith(QLatin1String("glm-"), Qt::CaseInsensitive))
        return shown.section(QLatin1Char(' '), 0, 0);
    static const QRegularExpression glm(QStringLiteral(R"(^GLM (\d+(?:\.\d+)?))"),
                                        QRegularExpression::CaseInsensitiveOption);
    if (const auto match = glm.match(shown); match.hasMatch())
        return QStringLiteral("glm-") + match.captured(1);
    static const QRegularExpression name(QStringLiteral(R"(^([A-Za-z]+) (\d+)(?:\.(\d+))?)"));
    const auto match = name.match(shown);
    if (!match.hasMatch())
        return {};
    auto id = QStringLiteral("claude-%1-%2").arg(match.captured(1).toLower(), match.captured(2));
    if (match.hasCaptured(3))
        id += QLatin1Char('-') + match.captured(3);
    if (shown.contains(QLatin1String("1M context")))
        id += QLatin1String("[1m]");
    return id;
}

// The text between <tag> and </tag>, or empty.
QString tagged(const QString& text, QStringView tag) {
    const auto open = QStringLiteral("<%1>").arg(tag);
    const auto close = QStringLiteral("</%1>").arg(tag);
    const auto start = text.indexOf(open);
    if (start < 0)
        return {};
    const auto from = start + open.size();
    const auto end = text.indexOf(close, from);
    return text.mid(from, end < 0 ? -1 : end - from).trimmed();
}

// Claude Code saves pasted text inside <pasted_content id="..."> tags (its
// terminal shows "[Pasted text #1]"); the prompt shows what was pasted.
QString unwrap_pastes(QString text) {
    if (!text.contains(QLatin1String("pasted_content")))
        return text;
    static const QRegularExpression tags(
        QStringLiteral(R"(<pasted_content(?: [^>\n]*)?>\n?|\n?</pasted_content>)"));
    return text.remove(tags);
}

// A tool result's content as text: its text parts, the others named.
QString result_text(const QJsonValue& content) {
    if (content.isString())
        return content.toString();
    QStringList parts;
    for (const auto& value : content.toArray()) {
        const auto block = value.toObject();
        const auto type = block.value(QLatin1String("type")).toString();
        if (type == QLatin1String("text"))
            parts << block.value(QLatin1String("text")).toString();
        else if (type == QLatin1String("image"))
            parts << QStringLiteral("[image]");
        else
            parts << QStringLiteral("[%1]").arg(type);
    }
    return parts.join(QLatin1Char('\n'));
}

// A tool call as one step: a past-tense verb and its target, in the words
// that matter, the way a person would summarize it.
// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
Item tool_item(const QJsonObject& block) {
    Item item;
    item.kind = Kind::tool;
    item.tool_id = block.value(QLatin1String("id")).toString();
    const auto name = block.value(QLatin1String("name")).toString();
    const auto input = block.value(QLatin1String("input")).toObject();
    const auto text = [&input](const char* key) {
        return input.value(QLatin1String(key)).toString();
    };
    const auto step = [&item](const char* verb, QString target, QString detail = {}) {
        item.title = QString::fromUtf8(verb);
        item.body = std::move(target);
        item.detail = std::move(detail);
    };
    // Claude Code has written run_in_background as true and as "true".
    const auto background = input.value(QLatin1String("run_in_background"));
    const bool in_background =
        background.toBool() || background.toString() == QLatin1String("true");
    if (name == QLatin1String("Bash")) {
        step(in_background ? "Started in background" : "Ran", clip(text("command"), 2000),
             text("description"));
    } else if (name == QLatin1String("Read")) {
        step("Read", homeless(text("file_path")));
    } else if (name == QLatin1String("Write")) {
        step("Wrote", homeless(text("file_path")));
        add_lines(item, QLatin1Char('+'), text("content"));
    } else if (name == QLatin1String("Edit")) {
        step("Edited", homeless(text("file_path")));
        add_lines(item, QLatin1Char('-'), text("old_string"));
        add_lines(item, QLatin1Char('+'), text("new_string"));
    } else if (name == QLatin1String("MultiEdit")) {
        step("Edited", homeless(text("file_path")));
        for (const auto& edit : input.value(QLatin1String("edits")).toArray()) {
            add_lines(item, QLatin1Char('-'),
                      edit.toObject().value(QLatin1String("old_string")).toString());
            add_lines(item, QLatin1Char('+'),
                      edit.toObject().value(QLatin1String("new_string")).toString());
        }
    } else if (name == QLatin1String("Grep")) {
        step("Searched for", text("pattern"), homeless(text("path")));
    } else if (name == QLatin1String("Glob")) {
        step("Listed", text("pattern"), homeless(text("path")));
    } else if (name == QLatin1String("Agent") || name == QLatin1String("Task")) {
        step("Subagent", text("description"), clip(text("prompt"), 600));
    } else if (name == QLatin1String("WebFetch")) {
        step("Fetched", text("url"));
    } else if (name == QLatin1String("WebSearch")) {
        step("Searched the web for", text("query"));
    } else if (name == QLatin1String("Monitor")) {
        step("Started in background",
             text("description").isEmpty() ? first_line(text("command")) : text("description"),
             clip(text("command"), 2000));
    } else if (name == QLatin1String("SendMessage")) {
        step("Messaged", text("to"), text("summary"));
    } else if (name == QLatin1String("ScheduleWakeup")) {
        step("Scheduled a wakeup", text("reason"));
    } else if (name == QLatin1String("Skill")) {
        step("Used skill", text("skill"));
    } else if (name == QLatin1String("TaskStop")) {
        step("Stopped task", text("task_id"));
    } else if (name == QLatin1String("ToolSearch")) {
        step("Loaded tools", text("query"));
    } else if (name == QLatin1String("AskUserQuestion")) {
        QStringList questions;
        for (const auto& question : input.value(QLatin1String("questions")).toArray())
            questions << question.toObject().value(QLatin1String("question")).toString();
        step("Asked", questions.join(QLatin1Char('\n')));
    } else if (name == QLatin1String("TodoWrite")) {
        QStringList todos;
        for (const auto& todo : input.value(QLatin1String("todos")).toArray()) {
            const auto entry = todo.toObject();
            const auto status = entry.value(QLatin1String("status")).toString();
            const auto mark = status == QLatin1String("completed")     ? QStringLiteral("✓")
                              : status == QLatin1String("in_progress") ? QStringLiteral("▸")
                                                                       : QStringLiteral("·");
            todos << QStringLiteral("%1 %2").arg(mark,
                                                 entry.value(QLatin1String("content")).toString());
        }
        step("Updated the plan", {}, todos.join(QLatin1Char('\n')));
    } else if (name.startsWith(QLatin1String("mcp__"))) {
        // mcp__server__tool: "Called tool" with the server as its detail.
        const auto parts = name.mid(5).split(QStringLiteral("__"));
        if (parts.size() == 2)
            step("Called", QString(parts[1]).replace(QLatin1Char('_'), QLatin1Char(' ')),
                 QString(parts[0]).replace(QLatin1Char('-'), QLatin1Char(' ')));
        else
            step("Called", name);
    } else {
        step("Called", name, input.isEmpty() ? QString{} : compact_json(input, 600));
    }
    return item;
}

void attach_result(Item& item, const QJsonObject& block) {
    item.answered = true;
    item.failed = block.value(QLatin1String("is_error")).toBool();
    // A file change that worked says so in a sentence the diff already shows.
    if (!item.failed && !item.diff.empty())
        return;
    // Claude Code adds notes for the model before or after some results
    // ("This file is already in your context", how old a memory file is);
    // the terminal never shows them.
    static const QRegularExpression trailing(
        QStringLiteral(R"((?:^|\n)<system-reminder>[\s\S]*</system-reminder>\s*$)"));
    static const QRegularExpression leading(
        QStringLiteral(R"(^\s*<system-reminder>[\s\S]*?</system-reminder>\n?)"));
    set_result(item,
               result_text(block.value(QLatin1String("content"))).remove(leading).remove(trailing));
}

} // namespace

void ClaudeReader::push(Item item) {
    item.record = record_;
    item.at_ms = at_ms_;
    item.after_step = is_step(item.kind) && !items_.empty() && is_step(items_.back().kind);
    items_.push_back(std::move(item));
}

void ClaudeReader::command(const QString& raw) {
    const auto name = tagged(raw, u"command-name");
    status_.compacting_since = 0;
    // The record a started /compact gets when it ends: already shown.
    if (compact_item_ >= 0 && name == QLatin1String("/compact"))
        return;
    compact_item_ = -1;
    auto item = make(Kind::command, name, tagged(raw, u"command-args"));
    item.between_turns = name == QLatin1String("/compact");
    push(std::move(item));
}

int ClaudeReader::command_output(const QString& raw) {
    // /model and /effort take effect now, before the next answer reports them.
    const auto said = without_escapes(tagged(raw, u"local-command-stdout")).trimmed();
    const auto first = said.section(QLatin1Char('\n'), 0, 0);
    static const QRegularExpression model(
        QStringLiteral(R"(^Set model to (.+?)(?: and saved| for this session|$))"));
    static const QRegularExpression effort(QStringLiteral(R"(^Set effort level to ([a-z]+))"));
    if (const auto set = model.match(first); set.hasMatch()) {
        if (const auto id = model_id(set.captured(1)); !id.isEmpty())
            status_.model = id;
    } else if (const auto level = effort.match(first); level.hasMatch()) {
        status_.effort = level.captured(1);
    }
    QStringList parts;
    for (const auto tag :
         {u"local-command-stdout", u"local-command-stderr", u"bash-stdout", u"bash-stderr"}) {
        if (const auto text = without_escapes(tagged(raw, tag)).trimmed(); !text.isEmpty())
            parts << text;
    }
    // Output belongs to the command just run; with anything else between
    // (a compaction, a reply) there is no telling which command it answers,
    // except a /compact's, which comes after the compaction it ran.
    int at = -1;
    if (!items_.empty() && items_.back().kind == Kind::command)
        at = static_cast<int>(items_.size()) - 1;
    else if (compact_item_ >= 0)
        at = compact_item_;
    compact_item_ = -1;
    if (parts.isEmpty() || at < 0)
        return -1;
    auto& item = items_[static_cast<size_t>(at)];
    // stdout and stderr can arrive as separate records for one command.
    const auto text = item.result.isEmpty()
                          ? parts.join(QLatin1Char('\n'))
                          : item.result + QLatin1Char('\n') + parts.join(QLatin1Char('\n'));
    item.result_lines = static_cast<int>(text.count(QLatin1Char('\n'))) + 1;
    // A table (/context) reads whole, so only its size is bounded, not its lines.
    item.result = clip(text, result_preview_chars);
    return at;
}

void ClaudeReader::check_call(Item& item, const QString& name, const QJsonObject& input) {
    const auto text = [&input](const char* key) {
        return input.value(QLatin1String(key)).toString();
    };
    int task = -1;
    if (name == QLatin1String("BashOutput"))
        task = task_ids_.value(text("bash_id"), -1);
    else if (name == QLatin1String("KillShell"))
        task = task_ids_.value(text("shell_id"), -1);
    else if (name == QLatin1String("TaskOutput") || name == QLatin1String("TaskStop"))
        task = task_ids_.value(text("task_id").isEmpty() ? text("shell_id") : text("task_id"), -1);
    else if (name == QLatin1String("Read"))
        task = outputs_.value(text("file_path"), -1);
    else if (name == QLatin1String("Bash") && !open_outputs_.empty() &&
             text("command").contains(QLatin1String(".output"))) {
        // A command that reads a running task's output file ("tail -5
        // .../tasks/<id>.output"); only those still running are looked for,
        // and ended ones leave.
        std::erase_if(open_outputs_,
                      [this](int at) { return !tasks_[static_cast<size_t>(at)].status.isEmpty(); });
        const auto command = text("command");
        for (const int at : open_outputs_)
            if (command.contains(tasks_[static_cast<size_t>(at)].file)) {
                task = at;
                break;
            }
    }
    if (task < 0)
        return;
    item.quiet = true;
    checks_.insert(item.tool_id, task);
}

int ClaudeReader::task_result(int at, const QJsonObject& result, const Item& step) {
    auto& task = tasks_[static_cast<size_t>(at)];
    const auto text = [&result](const char* key) {
        return result.value(QLatin1String(key)).toString();
    };
    switch (task.type) {
    case Task::Type::subagent:
        name_task(at, text("agentId"));
        if (!text("resolvedModel").isEmpty())
            task.model = text("resolvedModel");
        if (task.file.isEmpty())
            task.file = text("outputFile");
        // A subagent run in the foreground answers with its whole run.
        if (text("status") == QLatin1String("completed") ||
            result.contains(QLatin1String("totalDurationMs"))) {
            end_task(task, QStringLiteral("completed"), at_ms_);
            task.duration_ms =
                static_cast<qint64>(result.value(QLatin1String("totalDurationMs")).toDouble());
            if (result.contains(QLatin1String("totalToolUseCount")))
                task.steps = result.value(QLatin1String("totalToolUseCount")).toInt();
            task.tokens =
                static_cast<qint64>(result.value(QLatin1String("totalTokens")).toDouble());
            task.report = step.result;
        }
        break;
    case Task::Type::background: {
        name_task(at, text("backgroundTaskId"));
        // "Command running in background with ID: x. Output is being
        // written to: /path ..."
        static const QRegularExpression written(QStringLiteral(R"(written to: (\S+))"));
        if (const auto match = written.match(step.result); match.hasMatch()) {
            task.file = match.captured(1);
            outputs_.insert(task.file, at);
            open_outputs_.push_back(at);
        }
        break;
    }
    case Task::Type::monitor: {
        name_task(at, text("taskId"));
        const auto timeout =
            static_cast<qint64>(result.value(QLatin1String("timeoutMs")).toDouble());
        if (timeout > 0 && !result.value(QLatin1String("persistent")).toBool())
            task.expires_ms = task.started_ms + timeout;
        break;
    }
    }
    if (step.failed && task.status.isEmpty())
        end_task(task, QStringLiteral("failed"), at_ms_);
    return task.item;
}

int ClaudeReader::notified(const QString& raw) {
    const auto id = tagged(raw, u"task-id");
    const auto status = tagged(raw, u"status");
    const auto summary = tagged(raw, u"summary");
    int at = id.isEmpty() ? -1 : task_ids_.value(id, -1);
    if (at < 0) {
        at = launches_.value(tagged(raw, u"tool-use-id"), -1);
        name_task(at, id);
    }
    if (at < 0) {
        // "2 background shell command tasks didn't finish before the
        // previous session ended": none of those still open is running.
        int first = -1;
        if (summary.contains(QLatin1String("previous session")))
            for (auto& task : tasks_)
                if (task.type != Task::Type::subagent && task.status.isEmpty() &&
                    task.started_ms <= at_ms_) {
                    const int item = end_task(task, QStringLiteral("stopped"), at_ms_);
                    first = first < 0 ? item : std::min(first, item);
                }
        return first;
    }
    auto& task = tasks_[static_cast<size_t>(at)];
    task.seen_ms = std::max(task.seen_ms, at_ms_);
    if (status.isEmpty()) {
        // A monitor's event: one more check, the newest shown.
        ++task.checks;
        task.last_check = clip(tagged(raw, u"event"), result_preview_chars);
        return task.item;
    }
    end_task(task, status, at_ms_);
    const auto usage = tagged(raw, u"usage");
    const auto number = [&usage](QStringView tag) {
        bool ok = false;
        const auto value = tagged(usage, tag).toLongLong(&ok);
        return ok ? value : -1;
    };
    if (const auto steps = number(u"tool_uses"); steps >= 0)
        task.steps = static_cast<int>(steps);
    if (const auto tokens = number(u"subagent_tokens"); tokens > 0)
        task.tokens = tokens;
    else if (const auto total = number(u"total_tokens"); total > 0)
        task.tokens = total;
    if (const auto ms = number(u"duration_ms"); ms > 0)
        task.duration_ms = ms;
    if (task.type == Task::Type::subagent) {
        if (const auto report = tagged(raw, u"result"); !report.isEmpty())
            task.report = clip(report, result_preview_chars);
    }
    static const QRegularExpression exit_code(QStringLiteral(R"(exit code (-?\d+))"));
    if (const auto match = exit_code.match(summary); match.hasMatch()) {
        task.exit_code = match.captured(1).toInt();
        task.exited = true;
    }
    if (task.file.isEmpty())
        task.file = tagged(raw, u"output-file");
    return task.item;
}

// Cohesive parser/test flow; branching stays local.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
int ClaudeReader::add(const QByteArray& line) {
    // Claude Code's request logs and file snapshots are a quarter of a long
    // conversation's bytes and never shown: skip them by the type they lead
    // with, before parsing.
    if (line.startsWith("{\"type\":\"")) {
        const auto type = QByteArrayView(line).mid(9, 24);
        for (const auto prefix : {QByteArrayView("api-request"), QByteArrayView("file-history-"),
                                  QByteArrayView("ai-title\""), QByteArrayView("last-prompt\""),
                                  QByteArrayView("pr-link\""), QByteArrayView("frame-link\"")})
            if (type.startsWith(prefix))
                return -1;
    }
    QJsonParseError error{};
    const auto document = QJsonDocument::fromJson(line, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return -1;
    const auto record = document.object();
    if (!sidechain_ && record.value(QLatin1String("isSidechain")).toBool())
        return -1;
    const auto type = record.value(QLatin1String("type")).toString();
    record_ = record.value(QLatin1String("uuid")).toString();
    const auto stamp = record.value(QLatin1String("timestamp")).toString();
    at_ms_ =
        stamp.isEmpty() ? 0 : QDateTime::fromString(stamp, Qt::ISODateWithMs).toMSecsSinceEpoch();
    const auto first = static_cast<int>(items_.size());
    int changed = -1;

    if (type == QLatin1String("system")) {
        const auto subtype = record.value(QLatin1String("subtype")).toString();
        const auto content = record.value(QLatin1String("content")).toString();
        if (subtype == QLatin1String("compact_boundary")) {
            // The context is now the summary; the size before no longer applies.
            status_.context_tokens =
                static_cast<qint64>(record.value(QLatin1String("compactMetadata"))
                                        .toObject()
                                        .value(QLatin1String("postTokens"))
                                        .toDouble());
            status_.compacting_since = 0;
            push(make(Kind::divider, QStringLiteral("Conversation compacted")));
        } else if (subtype == QLatin1String("turn_duration")) {
            const auto ms =
                static_cast<qint64>(record.value(QLatin1String("durationMs")).toDouble());
            if (ms > 0) {
                auto item =
                    make(Kind::turn, QStringLiteral("Worked for %1").arg(duration_text(ms)));
                item.duration_ms = ms;
                push(std::move(item));
            }
        } else if (subtype == QLatin1String("api_error") ||
                   subtype.startsWith(QLatin1String("model_refusal"))) {
            auto item = make(Kind::notice, content.isEmpty() ? subtype : clip(content, 300));
            item.failed = true;
            push(std::move(item));
        } else if (subtype == QLatin1String("away_summary") && !content.isEmpty()) {
            push(make(Kind::notice, clip(content, 600)));
        } else if (subtype == QLatin1String("local_command")) {
            // A command run while a dialog was involved is recorded here
            // rather than as the person's message; it reads the same.
            if (content.contains(QLatin1String("<command-name>")))
                command(content);
            else
                changed = command_output(content);
        } else if (subtype == QLatin1String("informational") ||
                   subtype == QLatin1String("model_consent_fallback") ||
                   subtype == QLatin1String("scheduled_task_fire")) {
            const auto text = without_escapes(content).trimmed();
            if (!text.isEmpty()) {
                auto item = make(Kind::notice, clip(text, 300));
                // A scheduled wakeup prompts the agent, as a background task does.
                item.starts_turn = subtype == QLatin1String("scheduled_task_fire");
                push(std::move(item));
            }
        }
        return static_cast<int>(items_.size()) > first ? first : changed;
    }
    // A prompt sent while the agent works waits in Claude Code's queue: shown
    // at once as queued, then taken in by the running turn (absorbed), sent
    // on as the next turn (dequeued, and recorded again as a prompt), or
    // withdrawn.
    if (type == QLatin1String("queue-operation")) {
        const auto operation = record.value(QLatin1String("operation")).toString();
        const auto text = record.value(QLatin1String("content")).toString();
        if (operation == QLatin1String("enqueue")) {
            // Background task notices are not the person's words.
            // A prompt that starts with a paste is still the person's.
            if (text.trimmed().isEmpty() || (text.startsWith(QLatin1Char('<')) &&
                                             !text.startsWith(QLatin1String("<pasted_content")))) {
                queued_.emplace_back(text, -1);
                return -1;
            }
            auto item = make(Kind::prompt, {}, clip(unwrap_pastes(text).trimmed(), body_chars));
            item.queued = true;
            taken(item);
            mark_peer(item);
            queued_.emplace_back(text, first);
            push(std::move(item));
            return first;
        }
        if (operation == QLatin1String("popAll")) {
            // The whole queue taken at once (an interrupt sends it on as one
            // prompt, or it goes back to the input box): every entry its
            // content holds, or all of them when it names none.
            int changed_at = -1;
            std::erase_if(queued_, [&](const auto& entry) {
                if (!text.trimmed().isEmpty() && !holds_prompt(text, entry.first))
                    return false;
                if (entry.second >= 0) {
                    auto& item = items_[static_cast<size_t>(entry.second)];
                    item.queued = false;
                    item.dropped = true;
                    changed_at = changed_at < 0 ? entry.second : std::min(changed_at, entry.second);
                }
                return true;
            });
            return changed_at;
        }
        auto waiting = queued_.begin();
        if (operation != QLatin1String("dequeue") || !text.isEmpty())
            waiting = std::find_if(queued_.begin(), queued_.end(),
                                   [&text](const auto& entry) { return entry.first == text; });
        if (waiting == queued_.end())
            return -1;
        const int at = waiting->second;
        queued_.erase(waiting);
        if (at < 0)
            return -1;
        auto& item = items_[static_cast<size_t>(at)];
        item.queued = false;
        item.dropped = true;
        if (record.value(QLatin1String("reason")).toString() ==
            QLatin1String("absorbed_mid_turn")) {
            // Read by the running turn between two steps: it moves to where
            // it was read (Claude Code then records it as a queued_command
            // attachment), counting the steps it waited.
            auto steered = item;
            steered.dropped = false;
            steered.steered = true;
            steered.waited = static_cast<int>(
                std::count_if(items_.begin() + at + 1, items_.end(),
                              [](const Item& step) { return step.kind == Kind::tool; }));
            push(std::move(steered));
        }
        return at;
    }
    // Records without a message (titles, modes, file snapshots, attachments)
    // are the CLI's bookkeeping, not conversation.
    const auto message = record.value(QLatin1String("message")).toObject();
    if (message.isEmpty() || (type != QLatin1String("user") && type != QLatin1String("assistant")))
        return -1;
    const bool meta = record.value(QLatin1String("isMeta")).toBool();
    const auto content = message.value(QLatin1String("content"));
    const auto thought_ms =
        static_cast<qint64>(record.value(QLatin1String("thinkingDurationMs")).toDouble());

    bool prompted = false; // this record carried prompt text of its own
    // Cohesive parser/test flow; branching stays local.
    // NOLINTNEXTLINE(readability-function-cognitive-complexity)
    const auto user_text = [&](const QString& raw) {
        if (raw.startsWith(QLatin1String("<local-command-std")) ||
            raw.startsWith(QLatin1String("<bash-std"))) {
            if (const int at = command_output(raw); at >= 0)
                changed = changed < 0 ? at : std::min(changed, at);
            return;
        }
        if (meta && raw.startsWith(QLatin1String("[Image: source: "))) {
            // Where a pasted image was saved, written after the prompt that
            // names it ("[Image #1]"): the prompt shows it when it exists.
            const auto end = raw.lastIndexOf(QLatin1Char(']'));
            const auto path = raw.mid(16, end < 16 ? -1 : end - 16).trimmed();
            for (auto at = static_cast<int>(items_.size()) - 1; at >= 0; --at) {
                auto& item = items_[static_cast<size_t>(at)];
                if (item.kind != Kind::prompt)
                    continue;
                if (!path.isEmpty() && !item.detail.contains(path))
                    item.detail +=
                        (item.detail.isEmpty() ? QString() : QStringLiteral("\n")) + path;
                changed = changed < 0 ? at : std::min(changed, at);
                break;
            }
            return;
        }
        if (meta || raw.startsWith(QLatin1String("<local-command-")))
            return;
        if (raw.startsWith(QLatin1String("<bash-input>"))) {
            // A "!" command runs in the shell; it does not prompt the agent.
            push(make(Kind::command, QStringLiteral("!"), tagged(raw, u"bash-input")));
            return;
        }
        if (raw.startsWith(QLatin1String("[Request interrupted by user"))) {
            push(make(Kind::notice, QStringLiteral("Interrupted")));
            return;
        }
        if (raw.startsWith(QLatin1String("<task-notification>")) && peer_message(raw)) {
            // Another agent's message delivered by a hook wake reads as one
            // pasted in: a peer prompt starting its turn.
            status_.compacting_since = 0;
            compact_item_ = -1;
            auto item = make(Kind::prompt, {}, raw);
            item.starts_turn = true;
            mark_peer(item); // whole: a clipped wake would lose its end
            item.body = clip(item.body, body_chars);
            push(std::move(item));
            prompted = true;
            return;
        }
        if (raw.startsWith(QLatin1String("<task-notification>"))) {
            // It ends (or, for a monitor's event, checks) its task, whose
            // step shows the result when opened.
            if (const int at = notified(raw); at >= 0)
                changed = changed < 0 ? at : std::min(changed, at);
            // A background task waking the agent starts a turn of its own.
            auto summary = tagged(raw, u"summary");
            auto item =
                make(Kind::notice, summary.isEmpty() ? QStringLiteral("Background task finished")
                                                     : clip(summary, 300));
            item.starts_turn = true;
            item.quiet = true; // the turn's "Worked for" line says enough
            push(std::move(item));
            return;
        }
        if (raw.startsWith(QLatin1String("This session is being continued"))) {
            // Right after the compaction's own divider it is the same event.
            if (items_.empty() || items_.back().kind != Kind::divider)
                push(make(Kind::divider, QStringLiteral("Continued from an earlier conversation")));
            return;
        }
        if (raw.contains(QLatin1String("<command-name>"))) {
            command(raw);
            return;
        }
        const auto text = raw.trimmed();
        if (text == QLatin1String("/compact") || text.startsWith(QLatin1String("/compact "))) {
            // Claude Code writes a /compact as the person's text when the
            // compaction starts, and its command record when it ends. It
            // runs between turns: it starts none and joins none.
            auto item = make(Kind::command, QStringLiteral("/compact"),
                             text.mid(QLatin1String("/compact").size()).trimmed());
            item.between_turns = true;
            compact_item_ = static_cast<int>(items_.size());
            status_.compacting_since = at_ms_;
            push(std::move(item));
            return;
        }
        status_.compacting_since = 0;
        compact_item_ = -1;
        auto item = make(Kind::prompt, {}, clip(unwrap_pastes(text).trimmed(), body_chars));
        item.starts_turn = true;
        // Matched as sent first: a message lapis pasted in for another
        // agent is waited for with its envelope.
        taken(item);
        mark_peer(item);
        push(std::move(item));
        prompted = true;
    };

    // What the agent reports with each answer: model, effort, context use.
    if (type == QLatin1String("assistant")) {
        const auto model = message.value(QLatin1String("model")).toString();
        if (!model.isEmpty() && !model.startsWith(QLatin1Char('<'))) // "<synthetic>" errors
            status_.model = model;
        if (const auto effort = record.value(QLatin1String("effort")).toString(); !effort.isEmpty())
            status_.effort = effort;
        const auto usage = message.value(QLatin1String("usage")).toObject();
        const auto tokens = [&usage](const char* key) {
            return static_cast<qint64>(usage.value(QLatin1String(key)).toDouble());
        };
        const auto used = tokens("input_tokens") + tokens("cache_read_input_tokens") +
                          tokens("cache_creation_input_tokens") + tokens("output_tokens");
        if (used > 0)
            status_.context_tokens = used;
    }

    if (content.isString()) {
        if (type == QLatin1String("user"))
            user_text(content.toString());
        else
            push(make(Kind::reply, {}, clip(content.toString().trimmed(), body_chars)));
    }
    QStringList attached; // "[image]", "[document]" in order
    for (const auto& value : content.toArray()) {
        const auto block = value.toObject();
        const auto kind = block.value(QLatin1String("type")).toString();
        if (kind == QLatin1String("text")) {
            const auto text = block.value(QLatin1String("text")).toString();
            if (type == QLatin1String("user"))
                user_text(text);
            else if (!text.trimmed().isEmpty())
                push(make(Kind::reply, {}, clip(text.trimmed(), body_chars)));
        } else if (kind == QLatin1String("thinking") ||
                   kind == QLatin1String("redacted_thinking")) {
            auto thought = make(
                Kind::thinking,
                thought_ms > 0 ? QStringLiteral("Thought for %1").arg(duration_text(thought_ms))
                               : QStringLiteral("Thought"),
                clip(thought_text(block.value(QLatin1String("thinking")).toString()), body_chars));
            thought.duration_ms = thought_ms;
            push(std::move(thought));
        } else if (kind == QLatin1String("tool_use")) {
            auto item = tool_item(block);
            const auto name = block.value(QLatin1String("name")).toString();
            const auto input = block.value(QLatin1String("input")).toObject();
            check_call(item, name, input);
            const bool agent = name == QLatin1String("Agent") || name == QLatin1String("Task");
            if (!item.quiet && (agent || item.title == QLatin1String("Started in background"))) {
                Task task;
                task.type = agent                              ? Task::Type::subagent
                            : name == QLatin1String("Monitor") ? Task::Type::monitor
                                                               : Task::Type::background;
                // A subagent by its description; a command by itself (its
                // description in its detail), a monitor by what it watches.
                const auto said = input.value(QLatin1String("description")).toString();
                task.description = agent || task.type == Task::Type::monitor || item.body.isEmpty()
                                       ? said
                                       : first_line(item.body);
                if (task.description.isEmpty())
                    task.description = first_line(item.body);
                task.agent_type = input.value(QLatin1String("subagent_type")).toString();
                task.model = input.value(QLatin1String("model")).toString();
                task.seen_ms = at_ms_;
                item.task = start_task(std::move(task));
                launches_.insert(item.tool_id, item.task);
            }
            tools_.insert(item.tool_id, static_cast<int>(items_.size()));
            push(std::move(item));
        } else if (kind == QLatin1String("tool_result")) {
            const auto id = block.value(QLatin1String("tool_use_id")).toString();
            const auto at = tools_.value(id, -1);
            if (at >= 0) {
                auto& step = items_[static_cast<size_t>(at)];
                attach_result(step, block);
                if (step.at_ms > 0 && at_ms_ > step.at_ms)
                    step.duration_ms = at_ms_ - step.at_ms; // call to result
                changed = changed < 0 ? at : std::min(changed, at);
                const auto result = record.value(QLatin1String("toolUseResult")).toObject();
                // A command that ran long and was moved to the background.
                if (step.task < 0 && step.title == QLatin1String("Ran") &&
                    !result.value(QLatin1String("backgroundTaskId")).toString().isEmpty()) {
                    step.title = QStringLiteral("Started in background");
                    Task task;
                    task.type = Task::Type::background;
                    task.item = at;
                    task.description = first_line(step.body);
                    task.started_ms = step.at_ms;
                    task.seen_ms = at_ms_;
                    step.task = start_task(std::move(task));
                    launches_.insert(id, step.task);
                }
                if (const int launched = launches_.value(id, -1); launched >= 0) {
                    task_result(launched, result, step);
                    // "Async agent launched", "Command running in background
                    // with ID ...": the task's own line says it.
                    if (!step.failed) {
                        step.result.clear();
                        step.result_lines = 0;
                    }
                } else if (const int checked = checks_.value(id, -1); checked >= 0) {
                    auto& task = tasks_[static_cast<size_t>(checked)];
                    ++task.checks;
                    task.seen_ms = std::max(task.seen_ms, at_ms_);
                    task.last_check = step.result;
                    const bool stops = step.title == QLatin1String("Stopped task") ||
                                       step.body == QLatin1String("KillShell");
                    if (task.status.isEmpty() && stops && !step.failed)
                        end_task(task, QStringLiteral("stopped"), at_ms_);
                    changed = std::min(changed, task.item);
                }
                // SendMessage to a finished subagent runs it again.
                for (const auto key : {"resumedAgentId", "revivedAgentId"})
                    if (auto* task = task_named(result.value(QLatin1String(key)).toString())) {
                        task->status.clear();
                        task->ended_ms = 0;
                        task->seen_ms = at_ms_;
                        changed = std::min(changed, task->item);
                    }
            }
        } else if (kind == QLatin1String("image") || kind == QLatin1String("document")) {
            if (!meta)
                attached << QStringLiteral("[%1]").arg(kind);
        } else {
            push(make(Kind::other, kind, {}, compact_json(block, 400)));
        }
    }
    // Text sent with an image already names it ("[Image #2] is this good?");
    // an attachment stands as the prompt only when the record has no text.
    if (!prompted) {
        for (const auto& name : attached) {
            auto item = make(Kind::prompt, {}, name);
            item.starts_turn = true;
            taken(item);
            push(std::move(item));
        }
    }
    if (static_cast<int>(items_.size()) > first)
        changed = changed < 0 ? first : std::min(changed, first);
    return changed;
}
} // namespace lapis::desktop::transcript
