// The new-agent form's folder list: the children of the folder typed so far,
// and a search through the folders below configured roots, ranked by where
// agents work. The walking, listing and matching run off the UI thread.
#include "folder_search.hpp"

#include "conversation_index.hpp"
#include "platform/folder_entries.hpp"
#include "platform/published_task.hpp"

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QMutexLocker>
#include <QSet>
#include <QThreadPool>
#include <QVariantMap>

#include <algorithm>
#include <array>
#include <deque>
#include <utility>

namespace lapis::desktop {
namespace {

// Folders that hold no project of their own and can hold thousands below them.
constexpr std::array<QStringView, 8> kSkipped{u"node_modules",  u"Library", u"Caches",
                                              u"DerivedData",   u"Pods",    u"__pycache__",
                                              u"site-packages", u"venv"};
// The children a field lists at most, as the folder list model did.
constexpr qsizetype kListedChildren = 4096;
// The levels whose folders are handed over as each ends, so the first rows
// come at once; the rest once, when the walk ends.
constexpr int kEarlyLevels = 3;

bool skipped(const QString& name) {
    return std::find(kSkipped.cbegin(), kSkipped.cend(), QStringView(name)) != kSkipped.cend();
}

// `name` below `path`. The disk's own folder ends in a slash already.
QString child_of(const QString& path, const QString& name) {
    return path.endsWith(QLatin1Char('/')) ? path + name : path + QLatin1Char('/') + name;
}

// Whether `path` is `folder` or below it. The disk's own folder ends in a
// slash already.
bool inside(const QString& path, const QString& folder) {
    return path.startsWith(folder.endsWith(QLatin1Char('/')) ? folder : folder + QLatin1Char('/'));
}

// The words of `text`, lowercased: a word ends at a space or a slash.
QStringList lower_words(const QString& text) {
    QStringList words;
    QString word;
    for (const QChar character : text) {
        if (character == QLatin1Char(' ') || character == QLatin1Char('/')) {
            if (!word.isEmpty())
                words.append(word.toLower());
            word.clear();
        } else {
            word += character;
        }
    }
    if (!word.isEmpty())
        words.append(word.toLower());
    return words;
}

// Whether `path` (lowercased) has every word, each after the previous one.
bool has_words(QStringView path, const QStringList& words) {
    qsizetype from = 0;
    for (const auto& word : words) {
        const auto at = path.indexOf(QStringView(word), from);
        if (at < 0)
            return false;
        from = at + word.size();
    }
    return true;
}

// The folders below `roots`, one level at a time, until `maximum` folders
// were found or `time` passed. `publish` receives what was found as each of
// the first levels ends. A budget spent or `alive` turning false ends the walk
// between two entries of the folder being read.
std::vector<SearchedFolder>
walk_roots(const QStringList& roots, int maximum, qint64 time, const std::atomic_bool& alive,
           const std::function<void(const std::vector<SearchedFolder>&)>& publish) {
    std::vector<SearchedFolder> found;
    std::deque<std::pair<QString, int>> level;
    for (const auto& root : roots)
        level.emplace_back(root, 0);
    QElapsedTimer clock;
    clock.start();
    const auto spent = [&] {
        return static_cast<int>(found.size()) >= maximum || clock.elapsed() >= time ||
               !alive.load();
    };
    while (!level.empty() && !spent()) {
        const int level_depth = level.front().second;
        std::deque<std::pair<QString, int>> next;
        while (!level.empty() && !spent()) {
            const auto [path, depth] = level.front();
            level.pop_front();
            auto entries = platform::folder_entries(path, spent);
            if (!entries.complete)
                return found;
            // Sorted, so a walk finds the same folders in the same order on
            // every disk; the rows are ranked later anyway.
            entries.names.sort(Qt::CaseInsensitive);
            for (const auto& name : entries.names) {
                if (name.startsWith(QLatin1Char('.')) || skipped(name))
                    continue;
                if (static_cast<int>(found.size()) >= maximum)
                    return found;
                const auto child = child_of(path, name);
                found.push_back({child, child.toLower(), depth + 1});
                next.emplace_back(child, depth + 1);
            }
        }
        // The nearest levels come at once; a deeper one only when the walk ends.
        if (!next.empty() && level_depth + 1 <= kEarlyLevels)
            publish(found);
        level = std::move(next);
    }
    return found;
}

// What the field's own folder holds: its folders, hidden ones only when the
// partial name starts with a dot.
QStringList list_children(const FolderQuery& query) {
    if (query.parent.isEmpty())
        return {};
    auto filters = QDir::Dirs | QDir::NoDotAndDotDot | QDir::Readable;
    if (query.prefix.startsWith(QLatin1Char('.')))
        filters |= QDir::Hidden;
    QStringList names;
    for (const auto& name : QDir(query.parent).entryList(filters, QDir::NoSort)) {
        if (names.size() >= kListedChildren)
            break;
        names.append(name);
    }
    return names;
}
} // namespace

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
FolderQuery parse_folder_query(const QString& text, const QString& home) {
    FolderQuery query;
    auto path = text.trimmed();
    if (path == QLatin1String("~") || path.startsWith(QLatin1String("~/")))
        path = home + path.mid(1);
    const bool absolute = path.startsWith(QLatin1Char('/'));
    const auto slash = path.lastIndexOf(QLatin1Char('/'));
    query.parent = absolute ? path.left(slash + 1) : QString();
    query.prefix = path.mid(slash + 1);
    query.words = lower_words(absolute ? query.prefix : path);
    return query;
}

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
QString folder_label(const QString& path, const QString& home) {
    const auto base = QDir::cleanPath(home);
    QString shown = path;
    if (path == base)
        shown = QStringLiteral("~");
    else if (path.startsWith(base + QLatin1Char('/')))
        shown = QLatin1Char('~') + path.mid(base.size());
    return shown + QLatin1Char('/');
}

QList<FolderMatch> rank_folder_matches(const FolderQuery& query, const QHash<QString, double>& heat,
                                       const QStringList& children,
                                       const std::vector<SearchedFolder>& searched,
                                       const QString& home, qsizetype limit) {
    QList<FolderMatch> rows;
    const auto prefix = query.prefix.toLower();
    QStringList matching;
    for (const auto& name : children)
        if (name.toLower().startsWith(prefix))
            matching.append(name);
    const auto base = query.parent;
    for (const auto& name : conversations::order_children(heat, base, matching)) {
        if (rows.size() >= std::min(limit, kFolderChildRows))
            break;
        rows.append({base + name, name + QLatin1Char('/')});
    }
    if (query.words.isEmpty())
        return rows;
    // The places in `searched` that have the words, best first.
    std::vector<std::size_t> found;
    for (std::size_t index = 0; index < searched.size(); ++index)
        if (has_words(searched[index].folded, query.words))
            found.push_back(index);
    std::sort(found.begin(), found.end(), [&heat, &searched](std::size_t left, std::size_t right) {
        const auto& first = searched[left];
        const auto& second = searched[right];
        const double left_heat = heat.value(first.path);
        const double right_heat = heat.value(second.path);
        if (left_heat != right_heat)
            return left_heat > right_heat;
        if (first.depth != second.depth)
            return first.depth < second.depth;
        return first.path.compare(second.path, Qt::CaseInsensitive) < 0;
    });
    QSet<QString> shown;
    for (const auto& row : rows)
        shown.insert(row.path.toLower());
    for (const auto index : found) {
        if (rows.size() >= limit)
            break;
        const auto& folder = searched[index];
        // A folder already listed is not listed again as a search result,
        // however its root spelled it.
        if (!shown.contains(folder.folded)) {
            rows.append({folder.path, folder_label(folder.path, home)});
            shown.insert(folder.folded);
        }
    }
    return rows;
}

FolderLibrary::FolderLibrary(const QString& home, QObject* parent)
    : QObject(parent), home_(QDir::cleanPath(home)),
      searched_(std::make_shared<const std::vector<SearchedFolder>>()) {
    // One thread walks, another answers searches meanwhile.
    pool_.setMaxThreadCount(2);
}

FolderLibrary::~FolderLibrary() {
    alive_->store(false);
    current_->store(false);
    pool_.waitForDone();
}

void FolderLibrary::setRoots(const QStringList& roots) {
    QStringList resolved;
    for (const auto& root : roots) {
        if (root.isEmpty())
            continue;
        // `~` and a relative root are read from the home folder.
        auto path = root;
        if (root == QLatin1String("~"))
            path = home_;
        else if (root.startsWith(QLatin1String("~/")))
            path = home_ + root.mid(1);
        else if (QDir::isRelativePath(root))
            path = home_ + QLatin1Char('/') + root;
        const auto clean = QDir::cleanPath(path);
        if (QFileInfo(clean).isDir())
            resolved.append(clean);
    }
    resolved.sort();
    resolved.removeDuplicates();
    // A root inside another one adds nothing.
    QStringList kept;
    for (const auto& root : resolved)
        if (std::none_of(kept.cbegin(), kept.cend(),
                         [&root](const QString& outer) { return inside(root, outer); }))
            kept.append(root);
    if (kept == roots_)
        return;
    roots_ = kept;
    // A walk of the roots replaced publishes nothing.
    current_->store(false);
    since_walk_.invalidate();
    {
        const QMutexLocker lock(&searched_lock_);
        searched_ = std::make_shared<const std::vector<SearchedFolder>>();
    }
    ready_ = false;
    emit changed();
}

void FolderLibrary::refresh() {
    if (walking_->load())
        return;
    if (since_walk_.isValid() && since_walk_.elapsed() < static_cast<qint64>(fresh_for_.count()))
        return;
    walk();
}

int FolderLibrary::search(const QString& text, int limit) {
    const auto request = latest_->fetch_add(1) + 1;
    const auto query = parse_folder_query(text, home_);
    auto heat = heat_ ? heat_() : QHash<QString, double>{};
    std::shared_ptr<const std::vector<SearchedFolder>> searched;
    {
        const QMutexLocker lock(&searched_lock_);
        searched = searched_;
    }
    // The snapshot is never written to, so the worker reads it without a lock.
    pool_.start(platform::PublishedTask([self = this, alive = alive_, latest = latest_, request,
                                         query, heat = std::move(heat),
                                         searched = std::move(searched), home = home_, limit] {
        // The pool's threads are the walk's too: a search that a later one has
        // superseded ends here, before it reads a folder.
        const auto superseded = [&] { return !alive->load() || latest->load() != request; };
        if (superseded())
            return;
        const auto children = list_children(query);
        if (superseded())
            return;
        QVariantList rows;
        for (const auto& row : rank_folder_matches(query, heat, children, *searched, home, limit))
            rows.append(QVariantMap{{QStringLiteral("name"), row.label},
                                    {QStringLiteral("path"), row.path}});
        // The destructor joins this pool before destroying the QObject. The
        // queued callback belongs to that QObject and is discarded on deletion.
        static_cast<void>(QMetaObject::invokeMethod(
            self, platform::PublishedTask([self, request, rows = std::move(rows)]() mutable {
                emit self->matched(request, rows);
            }),
            Qt::QueuedConnection));
    }));
    return request;
}

void FolderLibrary::setHeat(std::function<QHash<QString, double>()> heat) {
    heat_ = std::move(heat);
}

void FolderLibrary::walk() {
    if (walking_->exchange(true))
        return;
    since_walk_.start();
    ++walks_;
    emit changed();
    const auto current = current_ = std::make_shared<std::atomic_bool>(true);
    pool_.start(platform::PublishedTask([roots = roots_, maximum = maximum_, time = budget_.count(),
                                         busy = walking_, alive = alive_, current, self = this] {
        // A snapshot reaches the owner through Qt's queue; only the walk's
        // last one ends the walk. The owner is destroyed only after this pool
        // is joined, and a queued callback is discarded with its receiver.
        const auto hand_over = [self, alive, busy, current](std::vector<SearchedFolder>&& found,
                                                            bool last) {
            const auto queued = QMetaObject::invokeMethod(
                self,
                platform::PublishedTask(
                    [self, alive, busy, current, found = std::move(found), last]() mutable {
                        if (last)
                            busy->store(false);
                        if (alive->load())
                            self->publish(std::move(found), last, current->load());
                    }),
                Qt::QueuedConnection);
            if (!queued && last)
                busy->store(false);
        };
        // Each level's folders reach the owner through a task of their own.
        const auto levels = [&hand_over](const std::vector<SearchedFolder>& found) {
            hand_over(std::vector(found), false);
        };
        auto found = walk_roots(roots, maximum, time, *current, levels);
        if (alive->load())
            hand_over(std::move(found), true);
        else
            busy->store(false);
    }));
}

void FolderLibrary::publish(std::vector<SearchedFolder> found, bool last, bool wanted) {
    if (!wanted) {
        // The roots changed while this walk ran, so what it found is not
        // looked through. Now that it has ended, the roots set since are walked.
        if (last && alive_->load())
            walk();
        return;
    }
    {
        const QMutexLocker lock(&searched_lock_);
        searched_ = std::make_shared<const std::vector<SearchedFolder>>(std::move(found));
    }
    ready_ = true;
    emit changed();
}

void FolderLibrary::setBudgetForTesting(int folders, std::chrono::milliseconds time) {
    maximum_ = folders;
    budget_ = time;
}

void FolderLibrary::setFreshForTesting(std::chrono::milliseconds fresh) { fresh_for_ = fresh; }

std::vector<SearchedFolder> FolderLibrary::searchedForTesting() const {
    const QMutexLocker lock(&searched_lock_);
    return *searched_;
}
} // namespace lapis::desktop
