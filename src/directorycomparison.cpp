#include "directorycomparison.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStringList>

namespace
{

struct DirectoryContents {
    QHash<QString, QString> files;
    QSet<QString> directories;
    QSet<QString> symbolicLinks;
};

bool scanDirectory(const QString &root, const QString &relativeDirectory, DirectoryContents &contents, QString &error)
{
    const QString absoluteDirectory = relativeDirectory.isEmpty()
        ? root
        : QDir(root).filePath(relativeDirectory);
    const QDir directory(absoluteDirectory);
    const QFileInfoList entries = directory.entryInfoList(
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
        QDir::Name);

    if (!QFileInfo(absoluteDirectory).isReadable()) {
        error = QStringLiteral("Cannot read directory: %1").arg(absoluteDirectory);
        return false;
    }

    for (const QFileInfo &entry : entries) {
        const QString relativePath = relativeDirectory.isEmpty()
            ? entry.fileName()
            : relativeDirectory + QLatin1Char('/') + entry.fileName();

        if (entry.isSymLink()) {
            contents.symbolicLinks.insert(relativePath);
            continue;
        }

        if (entry.isDir()) {
            contents.directories.insert(relativePath);
            if (!scanDirectory(root, relativePath, contents, error)) {
                return false;
            }
        } else if (entry.isFile()) {
            contents.files.insert(relativePath, entry.absoluteFilePath());
        }
    }

    return true;
}

bool makeSignature(const QString &path, bool calculateHash, DirectoryComparison::FileSignature &signature, QString &error)
{
    const QFileInfo before(path);
    if (!before.exists() || !before.isFile() || before.isSymLink() || !before.isReadable()) {
        error = QStringLiteral("File is unavailable or unreadable: %1").arg(path);
        return false;
    }

    signature.size = before.size();
    signature.modified = before.lastModified();
    signature.hasHash = calculateHash;

    if (!calculateHash) {
        return true;
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = QStringLiteral("Cannot read file: %1 (%2)").arg(path, file.errorString());
        return false;
    }

    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(1024 * 1024);
        if (chunk.isEmpty() && file.error() != QFileDevice::NoError) {
            error = QStringLiteral("Error reading file: %1 (%2)").arg(path, file.errorString());
            return false;
        }
        hash.addData(chunk);
    }

    const QFileInfo after(path);
    if (after.size() != signature.size || after.lastModified() != signature.modified || !after.exists()) {
        error = QStringLiteral("File changed while it was being compared: %1").arg(path);
        return false;
    }

    signature.sha256 = hash.result();
    return true;
}

bool hasSymbolicLinkConflict(const QString &relativePath, const QSet<QString> &links)
{
    if (links.contains(relativePath)) {
        return true;
    }

    QString parent = relativePath;
    while (parent.contains(QLatin1Char('/'))) {
        parent.truncate(parent.lastIndexOf(QLatin1Char('/')));
        if (links.contains(parent)) {
            return true;
        }
    }

    return false;
}

bool hasPathTypeConflict(
    const QString &relativePath,
    const DirectoryContents &destination)
{
    if (destination.directories.contains(relativePath)) {
        return true;
    }

    const QString prefix = relativePath + QLatin1Char('/');
    for (auto it = destination.files.cbegin(); it != destination.files.cend(); ++it) {
        if (it.key().startsWith(prefix)) {
            return true;
        }
    }

    QString parent = relativePath;
    while (parent.contains(QLatin1Char('/'))) {
        parent.truncate(parent.lastIndexOf(QLatin1Char('/')));
        if (destination.files.contains(parent)) {
            return true;
        }
    }

    return false;
}

}

namespace DirectoryComparison
{

bool FileSignature::operator==(const FileSignature &other) const
{
    return size == other.size
        && modified == other.modified
        && hasHash == other.hasHash
        && (!hasHash || sha256 == other.sha256);
}

bool Item::operator==(const Item &other) const
{
    return relativePath == other.relativePath
        && sourcePath == other.sourcePath
        && destinationPath == other.destinationPath
        && action == other.action
        && sourceSignature == other.sourceSignature
        && destinationSignature == other.destinationSignature
        && hasDestination == other.hasDestination;
}

bool Result::succeeded() const
{
    return error.isEmpty();
}

Result compare(const QString &sourceRoot, const QString &destinationRoot)
{
    Result result;
    DirectoryContents source;
    DirectoryContents destination;

    if (!scanDirectory(sourceRoot, {}, source, result.error)
        || !scanDirectory(destinationRoot, {}, destination, result.error)) {
        return result;
    }

    QStringList paths = source.files.keys();
    paths.sort(Qt::CaseSensitive);

    for (const QString &relativePath : paths) {
        Item item;
        item.relativePath = relativePath;
        item.sourcePath = source.files.value(relativePath);
        item.destinationPath = QDir(destinationRoot).filePath(relativePath);

        if (hasSymbolicLinkConflict(relativePath, destination.symbolicLinks)) {
            item.action = Action::BlockedBySymbolicLink;
            item.details = QStringLiteral("A destination symbolic link occupies this path or one of its parent directories.");
            result.items.append(item);
            continue;
        }

        const auto destinationFile = destination.files.constFind(relativePath);
        item.hasDestination = destinationFile != destination.files.cend();

        if (hasPathTypeConflict(relativePath, destination)) {
            item.action = Action::ManualReview;
            item.details = QStringLiteral("A destination file or directory conflicts with this path.");
            result.items.append(item);
            continue;
        }

        if (!item.hasDestination) {
            item.action = Action::MoveToDestination;
            item.details = QStringLiteral("No file exists at this relative path in the destination.");
            if (!makeSignature(item.sourcePath, false, item.sourceSignature, result.error)) {
                return result;
            }
            result.items.append(item);
            continue;
        }

        item.destinationPath = destinationFile.value();
        if (!makeSignature(item.sourcePath, true, item.sourceSignature, result.error)
            || !makeSignature(item.destinationPath, true, item.destinationSignature, result.error)) {
            return result;
        }

        if (item.sourceSignature.sha256 == item.destinationSignature.sha256) {
            item.action = Action::MoveToTrash;
            item.details = QStringLiteral("Contents are identical; the source copy will be moved to KDE Trash.");
        } else if (item.sourceSignature.modified > item.destinationSignature.modified) {
            item.action = Action::ReplaceDestination;
            item.details = QStringLiteral("Source is newer; the destination file will be permanently replaced.");
        } else if (item.sourceSignature.modified < item.destinationSignature.modified) {
            item.action = Action::ManualReview;
            item.details = QStringLiteral("Destination is newer; both files will be left in place.");
        } else {
            item.action = Action::ManualReview;
            item.details = QStringLiteral("Contents differ and timestamps are equal; both files will be left in place.");
        }

        result.items.append(item);
    }

    return result;
}

QString actionText(Action action)
{
    switch (action) {
    case Action::MoveToDestination:
        return QStringLiteral("Move to destination");
    case Action::MoveToTrash:
        return QStringLiteral("Move source to KDE Trash");
    case Action::ReplaceDestination:
        return QStringLiteral("Replace destination permanently");
    case Action::ManualReview:
        return QStringLiteral("Manual review");
    case Action::BlockedBySymbolicLink:
        return QStringLiteral("Skipped: symbolic link conflict");
    }

    return QStringLiteral("Unknown");
}

bool isAutomatic(Action action)
{
    return action == Action::MoveToDestination
        || action == Action::MoveToTrash
        || action == Action::ReplaceDestination;
}

}
