#ifndef LAPIS_DESKTOP_FOLDER_SEARCH_HPP
#define LAPIS_DESKTOP_FOLDER_SEARCH_HPP

#include <QElapsedTimer>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QVariantList>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <vector>

namespace lapis::desktop {

// What the new-agent form's folder field holds.
struct FolderQuery {
    // The folder whose children are offered: absolute, ending in a slash.
    // Empty when the text is not a path of its own.
    QString parent;
    // The partial name after the field's last slash.
    QString prefix;
    // Lowercased, in typing order: what a searched folder's path contains,
    // each word after the previous one. A path's last word and whatever
    // follows a space; for text that is not a path, every word of it.
    QStringList words;
};

// A folder the search looks through.
struct SearchedFolder {
    QString path;   // absolute, no trailing slash
    QString folded; // the path lowercased
    int depth{};    // folders below its root
};

// One row of the form's folder list.
struct FolderMatch {
    QString path;  // absolute, no trailing slash
    QString label; // what the row shows
};

// `home` stands in for a leading ~.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
[[nodiscard]] FolderQuery parse_folder_query(const QString& text, const QString& home);

// A folder's name in the list: itself under the home folder, as ~/... there.
// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
[[nodiscard]] QString folder_label(const QString& path, const QString& home);

// The rows for a field. The children of the typed folder whose names start
// with its prefix come first, at most kFolderChildRows of them, the most
// active first (work in a folder below a child counts for it, then by name
// with _folders last). Then, when the field has words, the searched folders
// whose path has them in order: the most active first, then the nearest to
// its root, then by name. `heat` is how active each folder is
// (conversations::folder_heat). At most `limit` rows.
inline constexpr qsizetype kFolderChildRows = 60;
[[nodiscard]] QList<FolderMatch> rank_folder_matches(const FolderQuery& query,
                                                     const QHash<QString, double>& heat,
                                                     const QStringList& children,
                                                     const std::vector<SearchedFolder>& searched,
                                                     const QString& home, qsizetype limit = 100);

// The folders the search looks through: the roots' folders below them, walked
// off the UI thread breadth-first, so the ones nearest a root are always found
// and a budget spent cuts the deepest levels rather than a wide one. Hidden
// folders, links and folders that hold no project of their own are not walked
// into.
class FolderLibrary final : public QObject {
    Q_OBJECT
    // ready: a walk has handed folders over, whether or not there are any.
    // walking: a walk is running now.
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(bool walking READ walking NOTIFY changed)
  public:
    // A walk ends at whichever comes first. Measured with
    // lapis_folder_walk_probe on a developer Mac (2026-12-13): a home folder
    // holds about 22,000 folders through five levels and 46,000 through six;
    // one walk found 29,000 in the 1.5 s with cold caches, and all 40,000 in
    // 0.4 to 0.9 s once warm, so the nearest levels are always covered. These
    // bound what one walk may spend; they are not a limit on what a person
    // may do.
    static constexpr int kMaximumFolders = 40'000;
    static constexpr std::chrono::milliseconds kWalkBudget{1500};
    // A walk is fresh for this long; the form asks again after it.
    static constexpr std::chrono::milliseconds kFreshFor{60'000};

    explicit FolderLibrary(const QString& home, QObject* parent = nullptr);
    ~FolderLibrary() override;
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] bool walking() const { return walking_->load(); }
    // `~` is the home folder, and a relative root is read from there. An
    // empty list searches nothing. What was found is dropped. A walk of the
    // roots replaced ends without publishing, and the roots set since are
    // walked once it has ended.
    Q_INVOKABLE void setRoots(const QStringList& roots);
    // Walks the roots again unless a walk is running or one finished lately.
    Q_INVOKABLE void refresh();
    // The rows for what the field holds, at most `limit`. `matched` follows
    // on this object's thread with the same number. A search that a later one
    // has superseded is not answered: it ends before it reads a folder.
    Q_INVOKABLE int search(const QString& text, int limit = 100);
    // How active each folder is, read on this object's thread when a search
    // starts.
    void setHeat(std::function<QHash<QString, double>()> heat);

    void setBudgetForTesting(int folders, std::chrono::milliseconds time);
    void setFreshForTesting(std::chrono::milliseconds fresh);
    [[nodiscard]] int walksForTesting() const { return walks_; }
    [[nodiscard]] std::vector<SearchedFolder> searchedForTesting() const;

  signals:
    // What was found changed: a level was walked, or a walk ended.
    void changed();
    void matched(int request, const QVariantList& rows);

  private:
    void walk();
    // `wanted`: the walk handing over is still of the roots set. One whose
    // roots were replaced while it ran publishes nothing, and the roots set
    // since are walked once it has ended (`last`).
    void publish(std::vector<SearchedFolder> found, bool last, bool wanted);

    QString home_;
    QStringList roots_;
    int maximum_{kMaximumFolders};
    std::chrono::milliseconds budget_{kWalkBudget};
    std::chrono::milliseconds fresh_for_{kFreshFor};
    QElapsedTimer since_walk_{};
    int walks_{};
    bool ready_{};
    std::function<QHash<QString, double>()> heat_;
    mutable QMutex searched_lock_;
    std::shared_ptr<const std::vector<SearchedFolder>> searched_;
    // Joined before this QObject is destroyed: a walk or a search may safely
    // queue its result to this owner.
    QThreadPool pool_;
    std::shared_ptr<std::atomic_bool> walking_{std::make_shared<std::atomic_bool>(false)};
    std::shared_ptr<std::atomic_bool> alive_{std::make_shared<std::atomic_bool>(true)};
    // The latest search asked for, which a search reads on the pool's thread.
    std::shared_ptr<std::atomic_int> latest_{std::make_shared<std::atomic_int>(0)};
    // True while the walk running now is of the roots set. setRoots turns it
    // off for the roots it replaces, as the destructor does for the walk that
    // is running, so that walk ends between two entries of the folder it reads.
    std::shared_ptr<std::atomic_bool> current_{std::make_shared<std::atomic_bool>(false)};
};
} // namespace lapis::desktop

#endif // LAPIS_DESKTOP_FOLDER_SEARCH_HPP
