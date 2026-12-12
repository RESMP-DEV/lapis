// The keybinding budget counts bindings that reach the window. A config that
// names many actions lapis does not have must not spend the budget a later
// valid binding needs.
#include "config.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <iostream>
#include <stdexcept>

namespace {
using lapis::desktop::Config;

void require(bool value, const char* message) {
    if (!value)
        throw std::runtime_error(message);
}

[[nodiscard]] QString write_config(const QDir& directory, const QByteArray& contents) {
    const QString path = directory.filePath(QStringLiteral("lapis.json"));
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        throw std::runtime_error("could not create the test config");
    file.write(contents);
    file.close();
    return path;
}

void refusedBindingsDoNotSpendTheBudget() {
    QTemporaryDir directory;
    require(directory.isValid(), "temporary directory for a crowded config");
    const QDir dir(directory.path());
    QJsonObject bindings;
    // Unknown names fill the config first: a JSON object iterates in key
    // order, so they sort before the window action below.
    for (int index = 0; index < 80; ++index)
        bindings.insert(QStringLiteral("000refused%1").arg(index),
                        QJsonArray{QStringLiteral("Ctrl+Alt+F%1").arg(index)});
    // A window action named after them must still reach the window.
    bindings.insert(QStringLiteral("closeAgent"), QJsonArray{QStringLiteral("Ctrl+Alt+Shift+W")});
    const QString path = write_config(
        dir, QJsonDocument(QJsonObject{{QStringLiteral("keybindings"), bindings}}).toJson());
    Config config;
    config.setSourcePathForTesting(path);
    require(config.load(), "a config with many refused names loads");
    require(config.diagnostic().contains(QStringLiteral("000refused0")),
            "a refused name is still named");
    require(config.sequences(QStringLiteral("closeAgent")) ==
                QStringList{QStringLiteral("Ctrl+Alt+Shift+W")},
            "a valid binding after many refused names is applied");
}
} // namespace

int main(int argc, char** argv) {
    try {
        QCoreApplication app(argc, argv);
        refusedBindingsDoNotSpendTheBudget();
        std::cout << "config budget tests passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
