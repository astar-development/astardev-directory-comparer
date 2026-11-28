#include "directorycomparison.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QHash>
#include <QTemporaryDir>

#include <atomic>
#include <iostream>

namespace
{

bool writeFile(const QString &path, const QByteArray &contents, qint64 modifiedMs)
{
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(contents) != contents.size()) {
        return false;
    }

    if (!file.flush()) {
        return false;
    }

    return file.setFileTime(
        QDateTime::fromMSecsSinceEpoch(modifiedMs),
        QFileDevice::FileModificationTime);
}

bool expectAction(
    const QHash<QString, DirectoryComparison::Item> &items,
    const QString &path,
    DirectoryComparison::Action expected)
{
    const auto item = items.constFind(path);
    if (item == items.cend() || item->action != expected) {
        const QString actual = item == items.cend()
            ? QStringLiteral("missing")
            : DirectoryComparison::actionText(item->action);
        std::cerr << "Unexpected action for " << path.toStdString() << ": "
                  << actual.toStdString() << '\n';
        if (item != items.cend()) {
            std::cerr << "source mtime: " << item->sourceSignature.modified.toMSecsSinceEpoch()
                      << ", destination mtime: " << item->destinationSignature.modified.toMSecsSinceEpoch()
                      << '\n';
        }
        return false;
    }

    return true;
}

}

int main()
{
    QTemporaryDir temporaryDirectory;
    if (!temporaryDirectory.isValid()) {
        std::cerr << "Could not create temporary test directory.\n";
        return 1;
    }

    const QString sourceRoot = QDir(temporaryDirectory.path()).filePath(QStringLiteral("source"));
    const QString destinationRoot = QDir(temporaryDirectory.path()).filePath(QStringLiteral("destination"));
    const QString outsideRoot = QDir(temporaryDirectory.path()).filePath(QStringLiteral("outside"));
    if (!QDir().mkpath(sourceRoot) || !QDir().mkpath(destinationRoot) || !QDir().mkpath(outsideRoot)) {
        std::cerr << "Could not create test folders.\n";
        return 1;
    }

    const auto sourceFile = [&sourceRoot](const QString &name) {
        return QDir(sourceRoot).filePath(name);
    };
    const auto destinationFile = [&destinationRoot](const QString &name) {
        return QDir(destinationRoot).filePath(name);
    };

    if (!writeFile(sourceFile(QStringLiteral("source-only.txt")), "new", 5000)
        || !writeFile(sourceFile(QStringLiteral("same.txt")), "same", 5000)
        || !writeFile(destinationFile(QStringLiteral("same.txt")), "same", 1000)
        || !writeFile(sourceFile(QStringLiteral("source-newer.txt")), "source", 5000)
        || !writeFile(destinationFile(QStringLiteral("source-newer.txt")), "destination", 1000)
        || !writeFile(sourceFile(QStringLiteral("destination-newer.txt")), "source", 1000)
        || !writeFile(destinationFile(QStringLiteral("destination-newer.txt")), "destination", 5000)
        || !writeFile(sourceFile(QStringLiteral("equal-time.txt")), "source", 3000)
        || !writeFile(destinationFile(QStringLiteral("equal-time.txt")), "destination", 3000)
        || !writeFile(sourceFile(QStringLiteral("folder-as-file")), "source", 3000)
        || !QDir(destinationRoot).mkpath(QStringLiteral("folder-as-file"))
        || !writeFile(destinationFile(QStringLiteral("folder-as-file/child.txt")), "destination", 3000)
        || !writeFile(sourceFile(QStringLiteral("a")), "source", 3000)
        || !QDir(destinationRoot).mkpath(QStringLiteral("ab"))
        || !writeFile(destinationFile(QStringLiteral("ab/child.txt")), "destination", 3000)
        || !writeFile(QDir(outsideRoot).filePath(QStringLiteral("target.txt")), "external", 2000)) {
        std::cerr << "Could not create test files.\n";
        return 1;
    }

    const QString symlinkDirectory = QDir(destinationRoot).filePath(QStringLiteral("linked"));
    const QString symlinkTarget = QDir(outsideRoot).filePath(QStringLiteral("target.txt"));
    if (!QDir().mkpath(QDir(sourceRoot).filePath(QStringLiteral("linked")))
        || !QFile::link(symlinkTarget, symlinkDirectory)
        || !writeFile(sourceFile(QStringLiteral("linked/target.txt")), "must not follow", 2000)) {
        std::cerr << "Could not set up symbolic-link test.\n";
        return 1;
    }

    const QString sourceLink = QDir(sourceRoot).filePath(QStringLiteral("source-link"));
    if (!QFile::link(symlinkTarget, sourceLink)) {
        std::cerr << "Could not set up source symbolic-link test.\n";
        return 1;
    }

    const DirectoryComparison::Result result = DirectoryComparison::compare(sourceRoot, destinationRoot);
    if (!result.succeeded()) {
        std::cerr << result.error.toStdString() << '\n';
        return 1;
    }

    QHash<QString, DirectoryComparison::Item> items;
    for (const auto &item : result.items) {
        items.insert(item.relativePath, item);
    }

    if (!expectAction(items, QStringLiteral("source-only.txt"), DirectoryComparison::Action::MoveToDestination)
        || !expectAction(items, QStringLiteral("same.txt"), DirectoryComparison::Action::MoveToTrash)
        || !expectAction(items, QStringLiteral("source-newer.txt"), DirectoryComparison::Action::ReplaceDestination)
        || !expectAction(items, QStringLiteral("destination-newer.txt"), DirectoryComparison::Action::ManualReview)
        || !expectAction(items, QStringLiteral("equal-time.txt"), DirectoryComparison::Action::ManualReview)
        || !expectAction(items, QStringLiteral("folder-as-file"), DirectoryComparison::Action::ManualReview)
        || !expectAction(items, QStringLiteral("a"), DirectoryComparison::Action::MoveToDestination)
        || !expectAction(items, QStringLiteral("linked/target.txt"), DirectoryComparison::Action::BlockedBySymbolicLink)
        || items.contains(QStringLiteral("source-link"))) {
        return 1;
    }

    std::atomic_bool cancellationRequested{true};
    const DirectoryComparison::Result cancelledResult =
        DirectoryComparison::compare(sourceRoot, destinationRoot, &cancellationRequested);
    if (!cancelledResult.cancelled || cancelledResult.succeeded() || !cancelledResult.items.isEmpty()) {
        std::cerr << "A canceled comparison should stop without returning a partial preview.\n";
        return 1;
    }

    return 0;
}
