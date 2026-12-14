// Opt-in measurement of the folder search's walk through a real tree with the
// production budgets: how long until the first rows, until the walk ends, how
// many folders and how deep. No GUI and no agent; not in CTest, because the
// numbers depend on the machine's disks and folders.
// Usage: lapis_folder_walk_probe [root] [runs]   (~ is the default root)
#include "folder_search.hpp"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QThread>

#include <chrono>
#include <functional>
#include <iostream>
#include <stdexcept>

namespace {
using lapis::desktop::FolderLibrary;

void until(const std::function<bool()>& ready) {
    QElapsedTimer clock;
    clock.start();
    while (!ready() && clock.elapsed() < 60000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        QThread::msleep(1);
    }
    if (!ready())
        throw std::runtime_error("the walk did not end within 60 s");
}
} // namespace

int main(int argc, char** argv) {
    QCoreApplication application(argc, argv);
    QCommandLineParser parser;
    parser.setApplicationDescription(QStringLiteral("Measures the folder search's walk."));
    parser.addHelpOption();
    parser.addPositionalArgument(QStringLiteral("root"),
                                 QStringLiteral("A folder to walk; ~ by default."));
    parser.addPositionalArgument(QStringLiteral("runs"),
                                 QStringLiteral("How many walks; 3 by default."));
    parser.process(application);
    try {
        const auto arguments = parser.positionalArguments();
        const auto root = arguments.value(0, QStringLiteral("~"));
        const auto runs = arguments.size() > 1 ? qMax(1, arguments.at(1).toInt()) : 3;
        FolderLibrary library(QDir::homePath());
        library.setRoots({root});
        for (int run = 1; run <= runs; ++run) {
            QElapsedTimer clock;
            clock.start();
            library.setFreshForTesting(std::chrono::milliseconds{0});
            library.refresh();
            until([&] { return library.ready(); });
            const auto first_rows = clock.elapsed();
            until([&] { return !library.walking(); });
            int deepest = 0;
            const auto found = library.searchedForTesting();
            for (const auto& folder : found)
                deepest = qMax(deepest, folder.depth);
            std::cout << QJsonDocument(QJsonObject{{QStringLiteral("run"), run},
                                                   {QStringLiteral("root"), root},
                                                   {QStringLiteral("folders"),
                                                    static_cast<int>(found.size())},
                                                   {QStringLiteral("first_rows_ms"), first_rows},
                                                   {QStringLiteral("walk_ms"), clock.elapsed()},
                                                   {QStringLiteral("deepest"), deepest}})
                             .toJson(QJsonDocument::Compact)
                             .constData()
                      << '\n';
        }
        return EXIT_SUCCESS;
    } catch (const std::exception& error) {
        std::cerr << "folder_walk_probe: " << error.what() << '\n';
        return EXIT_FAILURE;
    }
}
