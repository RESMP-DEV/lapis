// The new-agent form's folder search: what the field's text asks for, how its
// rows are ranked, the walk through the roots, and the config's roots.
#include "config.hpp"
#include "folder_search.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <chrono>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <utility>

namespace {
using namespace lapis::desktop;
using lapis::desktop::FolderLibrary;
using lapis::desktop::FolderMatch;
using lapis::desktop::FolderQuery;
using lapis::desktop::SearchedFolder;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void pump(int milliseconds) {
    QElapsedTimer clock;
    clock.start();
    while (clock.elapsed() < milliseconds) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
}

bool until(const std::function<bool()>& ready, int milliseconds = 10000) {
    QElapsedTimer clock;
    clock.start();
    while (!ready() && clock.elapsed() < milliseconds)
        pump(5);
    return ready();
}

// A field's text, parsed against a home folder.
FolderQuery parsed(const char* text, const QString& home = QStringLiteral("/Users/u")) {
    return parse_folder_query(QString::fromLatin1(text), home);
}

// A path says where to look and what its last word is; other text is all
// search words.
void a_fields_text_reads_as_a_folder_and_words() {
    const auto typed = parsed("~/src/Lap old");
    require(typed.parent == QStringLiteral("/Users/u/src/") &&
                typed.prefix == QStringLiteral("Lap old"),
            "a path's folder and partial name");
    require(typed.words == QStringList{QStringLiteral("lap"), QStringLiteral("old")},
            "a path's last word and the words after spaces, lowercased");
    const auto whole = parsed("~/src/");
    require(whole.parent == QStringLiteral("/Users/u/src/") && whole.prefix.isEmpty() &&
                whole.words.isEmpty(),
            "a whole folder has no words");
    const auto home_itself = parsed("~");
    require(home_itself.parent == QStringLiteral("/Users/") &&
                home_itself.prefix == QStringLiteral("u"),
            "a lone tilde is the home folder's own partial name");
    const auto spaced = parsed("  /opt/x/pro  ");
    require(spaced.parent == QStringLiteral("/opt/x/") && spaced.prefix == QStringLiteral("pro"),
            "spaces around a path are not part of it");
    const auto words = parsed("src/Lap old");
    require(words.parent.isEmpty() && words.prefix == QStringLiteral("Lap old") &&
                words.words == QStringList{QStringLiteral("src"), QStringLiteral("lap"),
                                           QStringLiteral("old")},
            "text that is not a path is words, split at slashes and spaces");
    const auto one = parsed("lap");
    require(one.parent.isEmpty() && one.words == QStringList{QStringLiteral("lap")},
            "one word, no folder");
    require(parsed("").parent.isEmpty() && parsed("").words.isEmpty(), "nothing typed");
}

void a_row_shows_the_home_folder_as_a_tilde() {
    const auto home = QStringLiteral("/Users/u/");
    require(folder_label(QStringLiteral("/Users/u/src/lapis"), home) ==
                QStringLiteral("~/src/lapis/"),
            "a folder under the home folder");
    require(folder_label(QStringLiteral("/Users/unrelated/x"), home) ==
                QStringLiteral("/Users/unrelated/x/"),
            "a folder that only shares the home folder's first letters");
    require(folder_label(QStringLiteral("/Volumes/disk/p"), home) ==
                QStringLiteral("/Volumes/disk/p/"),
            "a folder elsewhere");
    require(folder_label(QStringLiteral("/Users/u"), home) == QStringLiteral("~/"),
            "the home folder");
}

std::vector<SearchedFolder> searched(std::initializer_list<const char*> paths) {
    std::vector<SearchedFolder> folders;
    int depth = 2;
    for (const auto* path : paths) {
        const QString text = QString::fromLatin1(path);
        folders.push_back({text, text.toLower(), depth++});
    }
    return folders;
}

QStringList paths(const QList<FolderMatch>& rows) {
    QStringList names;
    for (const auto& row : rows)
        names.append(row.path);
    return names;
}

// The children of the typed folder come first in the form's usual order; then
// the searched folders that have the words, the warmest, then the nearest,
// then by name.
void rows_put_the_typed_folders_children_first() {
    const auto heat = QHash<QString, double>{{QStringLiteral("/h/b/proxy"), 3.0},
                                             {QStringLiteral("/h/c/x/probe"), 1.0}};
    const auto query = parsed("/h/pro");
    const auto rows = rank_folder_matches(
        query, heat, {"projects", "nope", "probe"},
        searched({"/h/c/x/probe", "/h/zzz/my-proj", "/h/b/proxy", "/h/a/lapis"}),
        QStringLiteral("/h"));
    require(paths(rows) == QStringList{"/h/probe", "/h/projects", "/h/b/proxy", "/h/c/x/probe",
                                       "/h/zzz/my-proj"},
            "the children by name, then the warmest folders, then the nearest");
    require(rows.at(0).label == QStringLiteral("probe/") &&
                rows.at(2).label == QStringLiteral("~/b/proxy/"),
            "a child shows its name, a search result its path from the home folder");
}

void a_child_is_not_listed_twice() {
    const auto rows =
        rank_folder_matches(parsed("/h/b/pro"), {}, {"proxy"},
                            searched({"/h/b/proxy", "/h/b/proxy/deep"}), QStringLiteral("/h"));
    require(paths(rows) == QStringList{"/h/b/proxy", "/h/b/proxy/deep"},
            "the child once, then what is below");
    const auto spelled = rank_folder_matches(
        parsed("/h/pro"), {}, {}, searched({"/h/B/Proxy", "/h/b/proxy"}), QStringLiteral("/h"));
    require(paths(spelled) == QStringList{"/h/B/Proxy"},
            "a folder two roots spelled differently is listed once");
}

void words_are_found_in_order_anywhere_in_a_path() {
    const auto found =
        searched({"/h/b/old-pro", "/h/old/proxy", "/h/b/prox", "/h/b/pro/old", "/h/b/proxy/old"});
    const auto rows =
        rank_folder_matches(parsed("/h/pro Old"), {}, {}, found, QStringLiteral("/h"));
    require(paths(rows) == QStringList{"/h/b/pro/old", "/h/b/proxy/old"},
            "each word after the previous one, lowercased; a word that comes first is no match");
    const auto none = rank_folder_matches(parsed("/h/zzz"), {}, {}, found, QStringLiteral("/h"));
    require(none.isEmpty(), "a word no folder has");
}

void nothing_typed_shows_only_the_children() {
    const auto rows = rank_folder_matches(parsed("/h/"), {}, {"b", "a"}, searched({"/h/b/deep"}),
                                          QStringLiteral("/h"));
    require(paths(rows) == QStringList{"/h/a", "/h/b"}, "no search results without words");
}

void work_in_a_folder_below_a_child_counts_for_it() {
    const auto heat = QHash<QString, double>{{QStringLiteral("/h/alpha/deep/proj"), 2.0}};
    const auto rows =
        rank_folder_matches(parsed("/h/"), heat, {"zeta", "alpha"}, {}, QStringLiteral("/h"));
    require(paths(rows) == QStringList{"/h/alpha", "/h/zeta"},
            "the child with work under it first");
}

void rows_stop_at_their_limits() {
    QStringList many;
    for (int index = 0; index < 80; ++index)
        many.append(QStringLiteral("p%1").arg(index));
    const auto found = searched({"/h/x/prefix"});
    const auto rows = rank_folder_matches(parsed("/h/p"), {}, many, found, QStringLiteral("/h"));
    require(paths(rows).size() == kFolderChildRows + 1 &&
                rows.constLast().path == QStringLiteral("/h/x/prefix"),
            "at most sixty children, then search results up to a hundred rows");
    const auto few = rank_folder_matches(parsed("/h/p"), {}, many, found, QStringLiteral("/h"), 7);
    require(paths(few).size() == 7, "a smaller limit");
}

void a_hidden_partial_name_lists_hidden_children() {
    // Listing the children is the library's work; the ranking keeps a dot name
    // like any other.
    const auto rows = rank_folder_matches(parsed("/h/.conf"), {}, {".config", "config"}, {},
                                          QStringLiteral("/h"));
    require(paths(rows) == QStringList{"/h/.config"},
            "the prefix is matched lowercased, as written");
}

// A small tree: work/{a/{lapis}, b/{node_modules/x, .hidden/y, Library/z}, a
// link to a, a file}, under a home folder of its own.
struct Tree {
    QTemporaryDir directory{QStringLiteral("/tmp/lpfs-XXXXXX")};
    QString home;
    QString work;
    Tree() {
        require(directory.isValid(), "a temporary home folder");
        home = QFileInfo(directory.path()).canonicalFilePath() + QStringLiteral("/home");
        work = home + QStringLiteral("/work");
        const QDir root;
        for (const auto* below :
             {"/a/lapis-search-target", "/b/node_modules/x", "/b/.hidden/y", "/b/Library/z"})
            require(root.mkpath(work + QLatin1String(below)), "a folder of the tree");
        QFile file(work + QStringLiteral("/notes.txt"));
        require(file.open(QIODevice::WriteOnly), "a file of the tree");
        file.write("not a folder");
        file.close();
        require(QFile::link(work + QStringLiteral("/a"), work + QStringLiteral("/link")),
                "a link to a folder of the tree");
    }
};

struct Answers {
    QList<int> requests;
    QVariantList rows;
};

// The library walks a root's folders off the UI thread, breadth-first, without
// hidden folders, links or the folders that hold no project.
void a_walk_finds_the_folders_below_the_roots() {
    Tree tree;
    FolderLibrary library(tree.home);
    Answers answers;
    QObject::connect(&library, &FolderLibrary::matched,
                     [&answers](int request, const QVariantList& rows) {
                         answers.requests.append(request);
                         answers.rows = rows;
                     });
    require(!library.ready() && !library.walking(), "nothing walked yet");
    library.setRoots({QStringLiteral("~/work"), tree.work + QStringLiteral("/a")});
    require(!library.ready(), "new roots drop what was found");
    library.refresh();
    require(library.walking() && library.walksForTesting() == 1, "the walk runs at once");
    require(until([&] { return !library.walking(); }), "the walk ends");
    require(library.ready(), "something was found");

    QStringList found;
    for (const auto& folder : library.searchedForTesting())
        found.append(folder.path);
    const auto target = tree.work + QStringLiteral("/a/lapis-search-target");
    require(found == QStringList{tree.work + QStringLiteral("/a"), tree.work + QStringLiteral("/b"),
                                 target},
            "a level at a time: no hidden folder, no link, no node_modules, no Library, no file, "
            "and a root inside another adds nothing");
    require(library.searchedForTesting().at(2).depth == 2 &&
                library.searchedForTesting().at(2).folded == target.toLower(),
            "depth below the root and the lowercased path");

    // Fresh for a while: asking again walks nothing.
    library.refresh();
    pump(20);
    require(library.walksForTesting() == 1, "a fresh walk is not repeated");
    library.setFreshForTesting(std::chrono::milliseconds{0});
    library.refresh();
    require(until([&] { return !library.walking(); }) && library.walksForTesting() == 2,
            "a stale walk runs again");

    // A budget ends a walk with the nearest folders found first.
    library.setBudgetForTesting(2, std::chrono::milliseconds{10000});
    library.refresh();
    require(until([&] { return !library.walking(); }), "the budgeted walk ends");
    found.clear();
    for (const auto& folder : library.searchedForTesting())
        found.append(folder.path);
    require(found ==
                QStringList{tree.work + QStringLiteral("/a"), tree.work + QStringLiteral("/b")},
            "two folders, the first level's");

    // No roots: nothing to search.
    library.setBudgetForTesting(FolderLibrary::kMaximumFolders, FolderLibrary::kWalkBudget);
    library.setRoots({});
    require(!library.ready() && library.searchedForTesting().empty(), "no roots, nothing found");
}

// A search lists the typed folder's children itself and searches what was
// found; its answer carries the number it was asked under.
void a_search_answers_with_the_fields_rows() {
    Tree tree;
    FolderLibrary library(tree.home);
    Answers answers;
    QObject::connect(&library, &FolderLibrary::matched,
                     [&answers](int request, const QVariantList& rows) {
                         answers.requests.append(request);
                         answers.rows = rows;
                     });
    // The work folder is the warm one.
    QHash<QString, double> heat{{tree.work + QStringLiteral("/b"), 2.0}};
    library.setHeat([&heat] { return heat; });
    library.setRoots({QStringLiteral("~")});
    library.refresh();
    require(until([&] { return !library.walking(); }), "the walk ends");

    // No temporary folder's name can hold this word.
    const auto first = library.search(tree.work + QStringLiteral("/lapis-search"));
    require(first == 1, "searches are numbered from one");
    require(until([&] { return !answers.requests.isEmpty(); }), "the first answer");
    require(answers.requests == QList<int>{first}, "the answer carries its number");
    require(answers.rows.size() == 1,
            "one row: no child of work starts with la, one folder below has it");
    const auto row = answers.rows.constFirst().toMap();
    require(row.value(QStringLiteral("path")).toString() ==
                    tree.work + QStringLiteral("/a/lapis-search-target") &&
                row.value(QStringLiteral("name")).toString() ==
                    QStringLiteral("~/work/a/lapis-search-target/"),
            "the search result's path and its label");

    answers.requests.clear();
    const auto second = library.search(tree.work + QStringLiteral("/"));
    require(until([&] { return !answers.requests.isEmpty(); }) &&
                answers.requests == QList<int>{second},
            "the second answer");
    QStringList shown;
    for (const auto& value : answers.rows) {
        const auto item = value.toMap();
        shown.append(item.value(QStringLiteral("path")).toString());
    }
    require(shown == QStringList{tree.work + QStringLiteral("/b"), tree.work + QStringLiteral("/a"),
                                 tree.work + QStringLiteral("/link")},
            "the children of the typed folder, the warm one first; a link to a folder is one");
}

QStringList paths(const std::vector<SearchedFolder>& folders) {
    QStringList found;
    for (const auto& folder : folders)
        found.append(folder.path);
    return found;
}

// A relative root is read from the home folder. The disk's own root ends in a
// slash already, and holds every other root.
void roots_are_read_from_the_home_folder() {
    Tree tree;
    FolderLibrary library(tree.home);
    library.setRoots({QStringLiteral("work")});
    library.refresh();
    require(until([&] { return !library.walking(); }) && library.ready(), "the walk ends");
    require(paths(library.searchedForTesting()) ==
                QStringList{tree.work + QStringLiteral("/a"), tree.work + QStringLiteral("/b"),
                            tree.work + QStringLiteral("/a/lapis-search-target")},
            "a relative root is the folder of that name under the home folder");

    // The disk's own root: its children have one slash before their names, and
    // a root inside it adds nothing. The walk reads the disk's own top folders.
    library.setBudgetForTesting(60, std::chrono::milliseconds{10000});
    library.setRoots({QStringLiteral("/"), tree.work + QStringLiteral("/a")});
    library.refresh();
    require(until([&] { return !library.walking(); }) && library.ready(), "the walk ends");
    const auto found = library.searchedForTesting();
    require(!found.empty(), "the disk's own root has folders");
    require(std::none_of(found.cbegin(), found.cend(),
                         [](const SearchedFolder& folder) {
                             return folder.path.startsWith(QStringLiteral("//"));
                         }),
            "a child of the disk's own root is not joined with a second slash");
    require(std::none_of(found.cbegin(), found.cend(),
                         [&tree](const SearchedFolder& folder) {
                             return folder.depth == 1 && folder.path.startsWith(tree.home);
                         }),
            "a root inside the disk's own adds none of its folders as a first level");
}

// The roots set while a walk runs: that walk publishes nothing, and the roots
// set since are walked once it has ended.
void a_walk_of_replaced_roots_is_dropped() {
    Tree tree;
    FolderLibrary library(tree.home);
    library.setRoots({QStringLiteral("~")});
    library.refresh();
    require(library.walking(), "the walk of the home folder runs");
    library.setRoots({tree.work + QStringLiteral("/a")});
    require(!library.ready(), "nothing of the roots replaced is shown");
    require(until([&] { return !library.walking(); }), "the walk of the roots set since ends");
    require(library.ready() && library.walksForTesting() == 2,
            "the roots set while a walk ran are walked at once, once that walk has ended");
    require(paths(library.searchedForTesting()) ==
                QStringList{tree.work + QStringLiteral("/a/lapis-search-target")},
            "only the folders of the roots set since");
}

// A config names the roots; until it does the home folder is the one root.
void the_config_names_the_roots() {
    QTemporaryDir directory;
    require(directory.isValid(), "a temporary config folder");
    const QDir folder(directory.path());
    const auto load = [&folder](const QByteArray& section) {
        QFile file(folder.filePath(QStringLiteral("lapis.json")));
        require(file.open(QIODevice::WriteOnly | QIODevice::Truncate), "write the test config");
        file.write("{\"newAgent\":" + section + "}");
        file.close();
        auto config = std::make_unique<Config>();
        config->setSourcePathForTesting(folder.filePath(QStringLiteral("lapis.json")));
        require(config->load(), "the test config loads");
        return config;
    };
    const auto default_roots = load(R"({"folder": "~/dev"})");
    require(default_roots->agentDefaults().folderRoots == QStringList{QStringLiteral("~")},
            "the home folder is the one root until the config names them");
    const auto named = load(R"({"folderRoots": ["~/src", " ", 5, "/opt/x", ""]})");
    require(named->agentDefaults().folderRoots ==
                QStringList{QStringLiteral("~/src"), QStringLiteral("/opt/x")},
            "the folders as written, without blanks or other types");
    require(named->settings().value(QStringLiteral("newAgent.folderRoots")).toStringList() ==
                QStringList{QStringLiteral("~/src"), QStringLiteral("/opt/x")},
            "Settings can read the roots");
    const auto none = load(R"({"folderRoots": []})");
    require(none->agentDefaults().folderRoots.isEmpty(), "an empty list searches nothing");
    const auto not_a_list = load(R"({"folderRoots": "~/src"})");
    require(not_a_list->agentDefaults().folderRoots == QStringList{QStringLiteral("~")},
            "a list that is not one keeps the default");

    std::array<QString, 17> many;
    many.fill(QStringLiteral("~/r"));
    const auto capped =
        load("{\"folderRoots\": " +
             QJsonDocument(QJsonArray::fromStringList(QStringList(many.cbegin(), many.cend())))
                 .toJson(QJsonDocument::Compact) +
             "}");
    require(capped->agentDefaults().folderRoots.size() == kMaximumFolderRoots,
            "at most sixteen roots");

    // Settings can choose them, and the choice is written for the file.
    require(load(R"({})")->setSetting(QStringLiteral("newAgent.folderRoots"),
                                      QStringList{QStringLiteral("~/a"), QStringLiteral("~/b")}),
            "Settings can choose the roots");
    QFile saved(folder.filePath(QStringLiteral("lapis.json")));
    require(saved.open(QIODevice::ReadOnly), "read the saved config");
    const auto document = QJsonDocument::fromJson(saved.readAll());
    const auto written = document.object()
                             .value(QStringLiteral("newAgent"))
                             .toObject()
                             .value(QStringLiteral("folderRoots"))
                             .toArray();
    require(written.size() == 2 && written.at(0).toString() == QStringLiteral("~/a"),
            "the roots are written as written");
    auto config = load(R"({"folderRoots": ["~/a"]})");
    // More roots than the most are refused, not left out: what Settings reads
    // back is what it set.
    QStringList seventeen;
    for (qsizetype index = 0; index <= kMaximumFolderRoots; ++index)
        seventeen.append(QStringLiteral("~/r%1").arg(index));
    require(!config->setSetting(QStringLiteral("newAgent.folderRoots"), seventeen),
            "seventeen roots are refused");
    require(config->agentDefaults().folderRoots == QStringList{QStringLiteral("~/a")},
            "and the roots are as they were");
    require(config->setSetting(QStringLiteral("newAgent.folderRoots"),
                               QStringList{QStringLiteral(" "), QString(), QStringLiteral("~/b")}),
            "blanks among the roots are no roots");
    require(!config->setSetting(QStringLiteral("newAgent.folderRoots"),
                                QString(5000, QLatin1Char('x'))),
            "one long string is not a list of roots");
    require(!config->setSetting(QStringLiteral("newAgent.folderRoots"),
                                QStringList{QString(5000, QLatin1Char('x'))}),
            "a root that is too long is refused");
    require(config->setSetting(QStringLiteral("newAgent.folderRoots"), QVariantList{}),
            "an empty list is a choice");
    require(config->agentDefaults().folderRoots.isEmpty(), "and it means nothing is searched");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    // Each word given names the cases to run, by part of its name
    // (lapis_folder_search_tests walk config); none runs them all.
    QStringList wanted;
    for (int index = 1; index < argc; ++index)
        wanted.append(QString::fromLocal8Bit(argv[index]));
    const std::pair<const char*, void (*)()> cases[] = {
        {"a field's text reads as a folder and words", a_fields_text_reads_as_a_folder_and_words},
        {"a row shows the home folder as a tilde", a_row_shows_the_home_folder_as_a_tilde},
        {"rows put the typed folder's children first", rows_put_the_typed_folders_children_first},
        {"a child is not listed twice", a_child_is_not_listed_twice},
        {"words are found in order anywhere in a path",
         words_are_found_in_order_anywhere_in_a_path},
        {"nothing typed shows only the children", nothing_typed_shows_only_the_children},
        {"work in a folder below a child counts for it",
         work_in_a_folder_below_a_child_counts_for_it},
        {"rows stop at their limits", rows_stop_at_their_limits},
        {"a hidden partial name lists hidden children",
         a_hidden_partial_name_lists_hidden_children},
        {"roots are read from the home folder", roots_are_read_from_the_home_folder},
        {"a walk of replaced roots is dropped", a_walk_of_replaced_roots_is_dropped},
        {"a walk finds the folders below the roots", a_walk_finds_the_folders_below_the_roots},
        {"a search answers with the field's rows", a_search_answers_with_the_fields_rows},
        {"the config names the roots", the_config_names_the_roots},
    };
    try {
        for (const auto& [name, run] : cases) {
            if (std::any_of(wanted.cbegin(), wanted.cend(), [name](const QString& word) {
                    return !QString::fromLatin1(name).contains(word);
                }))
                continue;
            run();
            std::cout << "ok " << name << '\n';
        }
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return EXIT_FAILURE;
    }
    std::cout << "folder_search_test: text, rows, walk, search and config roots\n";
    return EXIT_SUCCESS;
}
