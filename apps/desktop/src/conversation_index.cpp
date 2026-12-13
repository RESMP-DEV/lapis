#include "conversation_index.hpp"
#include "platform/published_task.hpp"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QVariantMap>
#include <algorithm>
#include <cmath>

namespace lapis::desktop {
namespace {
constexpr qint64 kLineLimit = qint64{1} * 1024 * 1024; // longer lines are tool output, not metadata
constexpr int kClaudeHeadLines = 300;
constexpr int kCodexHeadLines = 200;
constexpr qint64 kTailBytes = qint64{128} * 1024;
constexpr int kTitleLength = 140;
constexpr double kHalfLifeDays = 14.0;
constexpr qint64 kDayMs = qint64{24} * 60 * 60 * 1000;

const QRegularExpression& uuid_name() {
    static const QRegularExpression pattern(
        QStringLiteral("^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$"));
    return pattern;
}

std::optional<QJsonObject> record(const QByteArray& line) {
    QJsonParseError error{};
    const auto document = QJsonDocument::fromJson(line, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return std::nullopt;
    return document.object();
}

// One line of typed text: the CLIs' own wrappers (<command-name>, injected
// context, the local-command caveat) are not what someone typed.
QString typed(QString text) {
    text = text.trimmed();
    if (text.isEmpty() || text.startsWith(QLatin1Char('<')) || text.startsWith(QLatin1Char('#')) ||
        text.startsWith(QLatin1String("Caveat:")))
        return {};
    text = text.simplified();
    return conversations::elide_title(text, kTitleLength);
}

QString claude_user_text(const QJsonObject& entry) {
    const auto content =
        entry.value(QStringLiteral("message")).toObject().value(QStringLiteral("content"));
    if (content.isString())
        return typed(content.toString());
    for (const auto& block : content.toArray()) {
        const auto part = block.toObject();
        if (part.value(QStringLiteral("type")).toString() == QLatin1String("text"))
            return typed(part.value(QStringLiteral("text")).toString());
    }
    return {};
}

// The newest title Claude Code gave the session, from the end of the file.
QString claude_tail_title(QFile& file) {
    const auto size = file.size();
    if (!file.seek(std::max<qint64>(0, size - kTailBytes)))
        return {};
    auto tail = file.read(kTailBytes);
    if (size > kTailBytes) {
        const auto newline = tail.indexOf('\n');
        if (newline < 0)
            return {}; // The entire window belongs to one partial record.
        tail = tail.mid(newline + 1);
    }
    QString title;
    for (const auto& line : tail.split('\n')) {
        if (!line.contains("\"ai-title\""))
            continue;
        if (const auto entry = record(line);
            entry && entry->value(QStringLiteral("type")).toString() == QLatin1String("ai-title")) {
            const auto candidate = typed(entry->value(QStringLiteral("aiTitle")).toString());
            if (!candidate.isEmpty())
                title = candidate;
        }
    }
    return title;
}

QString codex_user_text(const QJsonObject& payload) {
    if (payload.value(QStringLiteral("type")).toString() != QLatin1String("message") ||
        payload.value(QStringLiteral("role")).toString() != QLatin1String("user"))
        return {};
    for (const auto& item : payload.value(QStringLiteral("content")).toArray()) {
        const auto part = item.toObject();
        if (const auto text = typed(part.value(QStringLiteral("text")).toString()); !text.isEmpty())
            return text;
    }
    return {};
}

QJsonObject to_json(const Conversation& conversation) {
    return {{QStringLiteral("h"), conversation.harness},
            {QStringLiteral("i"), conversation.id},
            {QStringLiteral("d"), conversation.directory},
            {QStringLiteral("t"), conversation.title},
            {QStringLiteral("m"), conversation.modified}};
}

std::optional<Conversation> from_json(const QJsonValue& value) {
    if (!value.isObject())
        return std::nullopt;
    const auto entry = value.toObject();
    Conversation conversation{
        entry.value(QStringLiteral("h")).toString(), entry.value(QStringLiteral("i")).toString(),
        entry.value(QStringLiteral("d")).toString(), entry.value(QStringLiteral("t")).toString(),
        entry.value(QStringLiteral("m")).toInteger()};
    if (conversation.id.isEmpty() || conversation.directory.isEmpty())
        return std::nullopt;
    return conversation;
}

struct ScanPaths {
    QString claude_home;
    QString codex_home;
    QString cache;
};

// A minute's pass looks only at folders that gained or lost files and at
// conversations written in the last two days; a full pass, every half hour,
// also catches an old conversation resumed in place. The cache file is
// written at most every quarter hour.
constexpr qint64 kFullPassMs = qint64{30} * 60 * 1000;
constexpr qint64 kSaveMs = qint64{15} * 60 * 1000;
constexpr qint64 kRecentMs = qint64{2} * 24 * 60 * 60 * 1000;
// Folder times come from a coarse clock (a few milliseconds on Linux, two
// seconds on FAT); a folder changed this close to a pass could change again
// within the same tick, so its time is not trusted until it settles.
constexpr qint64 kSettleMs = 2000;
} // namespace

struct ScanMemory {
    QJsonObject files;              // path: size, time and what it held
    QHash<QString, qint64> folders; // folder: its time at the last pass
    bool loaded{};
    bool unsaved{};
    qint64 last_full{};
    qint64 last_saved{};
};

namespace {
// One pass over the session files, reusing what the last pass (or, at first,
// the cache) says about files whose size and time have not changed. `alive`
// stops it early when the index goes away.
class Scan {
  public:
    Scan(const ScanPaths& paths, const std::atomic_bool& alive, ScanMemory& memory, qint64 now)
        : paths_(paths), alive_(alive), memory_(memory), now_(now),
          full_(memory.last_full == 0 || now - memory.last_full >= kFullPassMs) {
        if (!memory_.loaded) {
            memory_.loaded = true;
            QFile file(paths_.cache);
            if (file.open(QIODevice::ReadOnly)) {
                const auto document = QJsonDocument::fromJson(file.readAll()).object();
                if (document.value(QStringLiteral("version")).toInt() == 1)
                    memory_.files = document.value(QStringLiteral("files")).toObject();
            }
        }
        cached_ = memory_.files;
        if (!full_)
            for (auto entry = cached_.begin(); entry != cached_.end(); ++entry)
                by_folder_[entry.key().left(entry.key().lastIndexOf(QLatin1Char('/')))].append(
                    entry.key());
    }

    bool claude() {
        const QDir projects(QDir(paths_.claude_home).filePath(QStringLiteral("projects")));
        const auto read = [](const QString& path) { return conversations::read_claude(path); };
        for (const auto& project : projects.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const auto ok = folder(project, read, [&project] {
                auto sessions = QDir(project.absoluteFilePath())
                                    .entryInfoList({QStringLiteral("*.jsonl")}, QDir::Files);
                sessions.removeIf([](const QFileInfo& session) {
                    return !uuid_name().match(session.completeBaseName()).hasMatch();
                });
                return sessions;
            });
            if (!ok)
                return false;
        }
        return true;
    }

    // The cache keeps each rollout's own first message; names apply in
    // finish(), as Codex renames a thread without touching its rollout.
    bool codex() {
        const QString sessions = QDir(paths_.codex_home).filePath(QStringLiteral("sessions"));
        if (!QFileInfo(sessions).isDir())
            return true;
        const auto read = [](const QString& path) { return conversations::read_codex(path, {}); };
        QFileInfoList folders{QFileInfo(sessions)};
        QDirIterator below(sessions, QDir::Dirs | QDir::NoDotAndDotDot,
                           QDirIterator::Subdirectories);
        while (below.hasNext())
            folders.append(below.nextFileInfo());
        for (const auto& day : folders) {
            const auto ok = folder(day, read, [&day] {
                return QDir(day.absoluteFilePath())
                    .entryInfoList({QStringLiteral("rollout-*.jsonl")}, QDir::Files);
            });
            if (!ok)
                return false;
        }
        return true;
    }

    std::vector<Conversation> finish() {
        const auto names = conversations::codex_thread_names(
            QDir(paths_.codex_home).filePath(QStringLiteral("session_index.jsonl")));
        for (auto& conversation : found_) {
            const auto name = names.value(conversation.id);
            if (conversation.harness == QLatin1String("codex") && !name.isEmpty())
                conversation.title = name;
        }
        memory_.unsaved = memory_.unsaved || dirty_ || files_.size() != cached_.size();
        memory_.files = files_;
        memory_.folders = std::move(folders_);
        if (full_)
            memory_.last_full = now_;
        if (memory_.unsaved && (memory_.last_saved == 0 || now_ - memory_.last_saved >= kSaveMs))
            save();
        std::sort(found_.begin(), found_.end(),
                  [](const auto& a, const auto& b) { return a.modified > b.modified; });
        return std::move(found_);
    }

  private:
    // A folder whose time is unchanged has the files it had: only those
    // written lately are looked at again, the rest come from memory.
    template <typename Read, typename List>
    bool folder(const QFileInfo& info, const Read& read, const List& list) {
        const auto path = info.absoluteFilePath();
        const auto time = info.lastModified().toMSecsSinceEpoch();
        folders_.insert(path, time >= now_ - kSettleMs ? -1 : time);
        if (full_ || memory_.folders.value(path, -1) != time) {
            for (const auto& file : list()) {
                if (!alive_.load())
                    return false;
                visit(file, read);
            }
            return true;
        }
        for (const auto& file : by_folder_.value(path)) {
            if (!alive_.load())
                return false;
            const auto entry = cached_.value(file).toObject();
            if (entry.value(QStringLiteral("m")).toInteger() >= now_ - kRecentMs) {
                if (const QFileInfo current(file); current.exists())
                    visit(current, read);
            } else {
                keep(file, entry);
            }
        }
        return true;
    }

    template <typename Read> void visit(const QFileInfo& info, const Read& read) {
        const auto path = info.absoluteFilePath();
        const auto size = info.size();
        const auto time = info.lastModified().toMSecsSinceEpoch();
        auto entry = cached_.value(path).toObject();
        if (entry.isEmpty() || entry.value(QStringLiteral("s")).toInteger() != size ||
            entry.value(QStringLiteral("m")).toInteger() != time) {
            dirty_ = true;
            entry = {{QStringLiteral("s"), size}, {QStringLiteral("m"), time}};
            if (const auto conversation = read(path))
                entry.insert(QStringLiteral("c"), to_json(*conversation));
        }
        keep(path, entry);
    }

    void keep(const QString& path, const QJsonObject& entry) {
        files_.insert(path, entry);
        if (const auto conversation = from_json(entry.value(QStringLiteral("c"))))
            found_.push_back(*conversation);
    }

    void save() {
        QSaveFile out(paths_.cache);
        if (!out.open(QIODevice::WriteOnly)) {
            qWarning().noquote() << "Conversation cache not saved:" << out.errorString();
            return;
        }
        out.write(QJsonDocument(QJsonObject{{QStringLiteral("version"), 1},
                                            {QStringLiteral("files"), files_}})
                      .toJson(QJsonDocument::Compact));
        if (!out.commit()) {
            qWarning().noquote() << "Conversation cache not saved:" << paths_.cache;
            return;
        }
        memory_.unsaved = false;
        memory_.last_saved = now_;
    }

    const ScanPaths& paths_;
    const std::atomic_bool& alive_;
    ScanMemory& memory_;
    qint64 now_;
    bool full_;
    QJsonObject cached_;
    QHash<QString, QStringList> by_folder_;
    QJsonObject files_;
    QHash<QString, qint64> folders_;
    bool dirty_{};
    std::vector<Conversation> found_;
};

std::vector<Conversation> scan(const ScanPaths& paths, const std::atomic_bool& alive,
                               ScanMemory& memory) {
    Scan pass(paths, alive, memory, QDateTime::currentMSecsSinceEpoch());
    if (!pass.claude() || !pass.codex())
        return {};
    return pass.finish();
}

QString place(const QString& directory) {
    const auto home = QDir::homePath();
    if (directory == home)
        return QStringLiteral("~");
    if (directory.startsWith(home + QLatin1Char('/')))
        return QStringLiteral("~") + directory.mid(home.size());
    return directory;
}
} // namespace

namespace conversations {
QString elide_title(QStringView text, qsizetype limit) {
    if (limit <= 0)
        return {};
    if (text.size() <= limit)
        return text.toString();
    auto retained = limit - 1;
    if (retained > 0 && text.at(retained - 1).isHighSurrogate() &&
        text.at(retained).isLowSurrogate())
        --retained;
    return text.left(retained).toString() + QChar(0x2026);
}

std::optional<Conversation> read_claude(const QString& path) {
    QFile file(path);
    const QFileInfo info(path);
    if (!uuid_name().match(info.completeBaseName()).hasMatch() || !file.open(QIODevice::ReadOnly))
        return std::nullopt;
    QString entrypoint;
    QString cwd;
    QString first;
    QString title;
    for (int count = 0; count < kClaudeHeadLines && !file.atEnd(); ++count) {
        const auto line = file.readLine(kLineLimit);
        const auto entry = record(line);
        if (!entry)
            continue;
        if (entrypoint.isEmpty())
            entrypoint = entry->value(QStringLiteral("entrypoint")).toString();
        // The first recorded entrypoint identifies the conversation's origin.
        // A later resume does not turn an interactive conversation into automation.
        if (!entrypoint.isEmpty() && entrypoint != QLatin1String("cli"))
            return std::nullopt;
        if (cwd.isEmpty())
            cwd = entry->value(QStringLiteral("cwd")).toString();
        const auto type = entry->value(QStringLiteral("type")).toString();
        if (type == QLatin1String("ai-title")) {
            const auto candidate = typed(entry->value(QStringLiteral("aiTitle")).toString());
            if (!candidate.isEmpty())
                title = candidate;
        } else if (type == QLatin1String("user") && first.isEmpty() &&
                   !entry->value(QStringLiteral("isMeta")).toBool())
            first = claude_user_text(*entry);
    }
    if (entrypoint != QLatin1String("cli") || cwd.isEmpty())
        return std::nullopt;
    const auto later = file.atEnd() ? QString{} : claude_tail_title(file);
    if (!later.isEmpty())
        title = later;
    return Conversation{QStringLiteral("claude"), info.completeBaseName(), QDir::cleanPath(cwd),
                        title.isEmpty() ? first : title, info.lastModified().toMSecsSinceEpoch()};
}

std::optional<Conversation> read_codex(const QString& path, const QHash<QString, QString>& names) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return std::nullopt;
    const auto head = record(file.readLine(kLineLimit));
    if (!head || head->value(QStringLiteral("type")).toString() != QLatin1String("session_meta"))
        return std::nullopt;
    const auto meta = head->value(QStringLiteral("payload")).toObject();
    const auto source = meta.value(QStringLiteral("source"));
    if (source.isObject() || source.toString() == QLatin1String("exec") ||
        !meta.value(QStringLiteral("parent_thread_id")).toString().isEmpty() ||
        meta.value(QStringLiteral("thread_source")).toString() == QLatin1String("subagent"))
        return std::nullopt;
    const auto id = meta.value(QStringLiteral("id")).toString();
    const auto cwd = meta.value(QStringLiteral("cwd")).toString();
    if (!uuid_name().match(id).hasMatch() || cwd.isEmpty())
        return std::nullopt;
    QString title = names.value(id);
    for (int count = 0; title.isEmpty() && count < kCodexHeadLines && !file.atEnd(); ++count)
        if (const auto entry = record(file.readLine(kLineLimit));
            entry &&
            entry->value(QStringLiteral("type")).toString() == QLatin1String("response_item"))
            title = codex_user_text(entry->value(QStringLiteral("payload")).toObject());
    return Conversation{QStringLiteral("codex"), id, QDir::cleanPath(cwd), title,
                        QFileInfo(path).lastModified().toMSecsSinceEpoch()};
}

QHash<QString, QString> codex_thread_names(const QString& path) {
    QHash<QString, QString> names;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return names;
    while (!file.atEnd()) {
        const auto entry = record(file.readLine(kLineLimit));
        if (!entry)
            continue;
        const auto id = entry->value(QStringLiteral("id")).toString();
        const auto name = entry->value(QStringLiteral("thread_name")).toString().simplified();
        if (!id.isEmpty() && !name.isEmpty())
            names.insert(id, elide_title(name, kTitleLength));
    }
    return names;
}

QHash<QString, double> folder_heat(const std::vector<Conversation>& all, qint64 now_ms,
                                   const QStringList& open) {
    QHash<QString, double> heat;
    for (const auto& conversation : all) {
        const auto days = static_cast<double>(std::max<qint64>(0, now_ms - conversation.modified)) /
                          static_cast<double>(kDayMs);
        heat[conversation.directory] += std::pow(0.5, days / kHalfLifeDays);
    }
    for (const auto& folder : open)
        heat[QDir::cleanPath(folder)] += 1.0;
    return heat;
}

QStringList order_children(const QHash<QString, double>& heat, const QString& parent,
                           const QStringList& names, int hot) {
    // Work in a folder under a child counts for that child.
    auto base = QDir::cleanPath(parent);
    if (!base.endsWith(QLatin1Char('/')))
        base += QLatin1Char('/');
    QHash<QString, double> child_heat;
    for (auto entry = heat.cbegin(); entry != heat.cend(); ++entry) {
        if (entry.key().startsWith(base) && entry.key().size() > base.size())
            child_heat[entry.key().mid(base.size()).section(QLatin1Char('/'), 0, 0)] +=
                entry.value();
    }
    QStringList warm;
    QStringList rest;
    for (const auto& name : names)
        (child_heat.value(name) > 0.0 ? warm : rest).append(name);
    std::stable_sort(warm.begin(), warm.end(), [&](const QString& a, const QString& b) {
        const auto left = child_heat.value(a);
        const auto right = child_heat.value(b);
        return left != right ? left > right : a.compare(b, Qt::CaseInsensitive) < 0;
    });
    if (warm.size() > hot) {
        rest += warm.mid(hot);
        warm = warm.mid(0, hot);
    }
    std::stable_sort(rest.begin(), rest.end(), [](const QString& a, const QString& b) {
        const bool a_last = a.startsWith(QLatin1Char('_'));
        const bool b_last = b.startsWith(QLatin1Char('_'));
        if (a_last != b_last)
            return b_last;
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    return warm + rest;
}

QString age_text(qint64 then_ms, qint64 now_ms) {
    constexpr qint64 minute = 60;
    constexpr qint64 hour = 60 * minute;
    constexpr qint64 day = 24 * hour;
    const auto seconds = std::max<qint64>(0, now_ms - then_ms) / 1000;
    if (seconds < minute)
        return QStringLiteral("now");
    if (seconds < hour)
        return QStringLiteral("%1 min").arg(seconds / minute);
    if (seconds < day)
        return QStringLiteral("%1 h").arg(seconds / hour);
    if (seconds < 2 * day)
        return QStringLiteral("yesterday");
    if (seconds < 7 * day)
        return QStringLiteral("%1 d").arg(seconds / day);
    const auto then = QDateTime::fromMSecsSinceEpoch(then_ms).date();
    const auto now = QDateTime::fromMSecsSinceEpoch(now_ms).date();
    return then.toString(then.year() == now.year() ? QStringLiteral("MMM d")
                                                   : QStringLiteral("MMM d yyyy"));
}
} // namespace conversations

ConversationIndex::ConversationIndex(QString claude_home, QString codex_home, QString cache_path,
                                     QObject* parent)
    : QObject(parent), claude_home_(std::move(claude_home)), codex_home_(std::move(codex_home)),
      cache_path_(std::move(cache_path)), memory_(std::make_shared<ScanMemory>()) {}

ConversationIndex::~ConversationIndex() {
    alive_->store(false);
    scan_pool_.waitForDone();
}

void ConversationIndex::refresh() {
    if (scanning_->exchange(true))
        return;
    // PublishedTask makes both hand-offs, through Qt's uninstrumented
    // queues, visible to ThreadSanitizer.
    scan_pool_.start(platform::PublishedTask([paths =
                                                  ScanPaths{claude_home_, codex_home_, cache_path_},
                                              busy = scanning_, alive = alive_, memory = memory_,
                                              self = this] {
        QElapsedTimer timer;
        timer.start();
        auto found = scan(paths, *alive, *memory);
        qInfo().noquote() << "Conversations:" << found.size() << "in" << timer.elapsed() << "ms";
        if (!alive->load()) {
            busy->store(false);
            return;
        }
        // The destructor joins this pool before destroying the QObject. The
        // queued callback belongs to that QObject and is discarded on deletion.
        if (!QMetaObject::invokeMethod(
                self,
                platform::PublishedTask([self, alive, busy, found = std::move(found)]() mutable {
                    busy->store(false);
                    if (alive->load())
                        self->setConversations(std::move(found));
                }),
                Qt::QueuedConnection))
            busy->store(false);
    }));
}

void ConversationIndex::setConversations(std::vector<Conversation> all) {
    all_ = std::move(all);
    titles_.clear();
    for (const auto& conversation : all_)
        if (!conversation.title.isEmpty())
            titles_.insert(conversation.id, conversation.title);
    ready_ = true;
    emit changed();
}

QVariantList ConversationIndex::recent(const QString& query, int limit) const {
    const auto words = query.toLower().split(QLatin1Char(' '), Qt::SkipEmptyParts);
    const auto now = QDateTime::currentMSecsSinceEpoch();
    QVariantList rows;
    for (const auto& conversation : all_) {
        if (rows.size() >= limit)
            break;
        const auto where = place(conversation.directory);
        const auto haystack = (conversation.title + QLatin1Char(' ') + where + QLatin1Char(' ') +
                               conversation.harness)
                                  .toLower();
        if (!std::all_of(words.cbegin(), words.cend(),
                         [&](const QString& word) { return haystack.contains(word); }))
            continue;
        rows.append(QVariantMap{
            {QStringLiteral("harness"), conversation.harness},
            {QStringLiteral("id"), conversation.id},
            {QStringLiteral("directory"), conversation.directory},
            {QStringLiteral("place"), where},
            {QStringLiteral("title"),
             conversation.title.isEmpty() ? QStringLiteral("(no message)") : conversation.title},
            {QStringLiteral("when"), conversations::age_text(conversation.modified, now)},
        });
    }
    return rows;
}

QHash<QString, double> ConversationIndex::folderHeat() const {
    return conversations::folder_heat(all_, QDateTime::currentMSecsSinceEpoch(),
                                      open_folders_ ? open_folders_() : QStringList{});
}

QStringList ConversationIndex::orderFolders(const QString& parent, const QStringList& names) const {
    return conversations::order_children(folderHeat(), parent, names);
}
} // namespace lapis::desktop
