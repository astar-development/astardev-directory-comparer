#include "directorycomparison.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QStringList>

#include <algorithm>

namespace
{

struct DirectoryContents {
    QHash<QString, QString> files;
    QSet<QString> directories;
    QSet<QString> symbolicLinks;
};

bool cancellationWasRequested(const std::atomic_bool *cancellationRequested)
{
    return cancellationRequested
        && cancellationRequested->load(std::memory_order_relaxed);
}

bool scanDirectory(
    const QString &root,
    const QString &relativeDirectory,
    DirectoryContents &contents,
    const std::atomic_bool *cancellationRequested,
    bool &cancelled,
    QString &error)
{
    if (cancellationWasRequested(cancellationRequested)) {
        cancelled = true;
        return false;
    }

    const QString absoluteDirectory = relativeDirectory.isEmpty()
        ? root
        : QDir(root).filePath(relativeDirectory);

    if (!QFileInfo(absoluteDirectory).isReadable()) {
        error = QStringLiteral("Cannot read directory: %1").arg(absoluteDirectory);
        return false;
    }

    QDirIterator entries(
        absoluteDirectory,
        QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System);
    while (entries.hasNext()) {
        if (cancellationWasRequested(cancellationRequested)) {
            cancelled = true;
            return false;
        }

        entries.next();
        const QFileInfo entry = entries.fileInfo();
        const QString relativePath = relativeDirectory.isEmpty()
            ? entry.fileName()
            : relativeDirectory + QLatin1Char('/') + entry.fileName();

        if (entry.isSymLink()) {
            contents.symbolicLinks.insert(relativePath);
            continue;
        }

        if (entry.isDir()) {
            contents.directories.insert(relativePath);
            if (!scanDirectory(
                    root,
                    relativePath,
                    contents,
                    cancellationRequested,
                    cancelled,
                    error)) {
                return false;
            }
        } else if (entry.isFile()) {
            contents.files.insert(relativePath, entry.absoluteFilePath());
        }
    }

    return true;
}

bool makeSignature(
    const QString &path,
    bool calculateHash,
    DirectoryComparison::FileSignature &signature,
    const std::atomic_bool *cancellationRequested,
    bool &cancelled,
    QString &error,
    const QHash<QString, DirectoryComparison::FileSignature> *knownSignatures = nullptr)
{
    if (cancellationWasRequested(cancellationRequested)) {
        cancelled = true;
        return false;
    }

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

    if (knownSignatures) {
        // Same size and mtime as an earlier scan: reuse its hash instead of rereading the file.
        const auto known = knownSignatures->constFind(path);
        if (known != knownSignatures->cend() && known->hasHash
            && known->size == signature.size && known->modified == signature.modified) {
            signature.sha256 = known->sha256;
            return true;
        }
    }

    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = QStringLiteral("Cannot read file: %1 (%2)").arg(path, file.errorString());
        return false;
    }

    QCryptographicHash hash(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        if (cancellationWasRequested(cancellationRequested)) {
            cancelled = true;
            return false;
        }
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
    const DirectoryContents &destination,
    const QStringList &destinationFilePaths)
{
    if (destination.directories.contains(relativePath)) {
        return true;
    }

    const QString prefix = relativePath + QLatin1Char('/');
    const auto descendant = std::lower_bound(
        destinationFilePaths.cbegin(),
        destinationFilePaths.cend(),
        prefix);
    if (descendant != destinationFilePaths.cend() && descendant->startsWith(prefix)) {
        return true;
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
    return error.isEmpty() && !cancelled;
}

Result compare(
    const QString &sourceRoot,
    const QString &destinationRoot,
    const std::atomic_bool *cancellationRequested,
    const QHash<QString, FileSignature> *knownSignatures)
{
    Result result;
    DirectoryContents source;
    DirectoryContents destination;

    if (!scanDirectory(
            sourceRoot,
            {},
            source,
            cancellationRequested,
            result.cancelled,
            result.error)
        || !scanDirectory(
            destinationRoot,
            {},
            destination,
            cancellationRequested,
            result.cancelled,
            result.error)) {
        return result;
    }

    if (cancellationWasRequested(cancellationRequested)) {
        result.cancelled = true;
        return result;
    }

    QStringList destinationFilePaths = destination.files.keys();
    destinationFilePaths.sort(Qt::CaseSensitive);

    if (cancellationWasRequested(cancellationRequested)) {
        result.cancelled = true;
        return result;
    }

    QStringList paths = source.files.keys();
    paths.sort(Qt::CaseSensitive);

    for (const QString &relativePath : paths) {
        if (cancellationWasRequested(cancellationRequested)) {
            result.cancelled = true;
            return result;
        }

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

        if (hasPathTypeConflict(relativePath, destination, destinationFilePaths)) {
            item.action = Action::ManualReview;
            item.details = QStringLiteral("A destination file or directory conflicts with this path.");
            result.items.append(item);
            continue;
        }

        if (!item.hasDestination) {
            item.action = Action::MoveToDestination;
            item.details = QStringLiteral("No file exists at this relative path in the destination.");
            if (!makeSignature(
                    item.sourcePath,
                    false,
                    item.sourceSignature,
                    cancellationRequested,
                    result.cancelled,
                    result.error)) {
                return result;
            }
            result.items.append(item);
            continue;
        }

        item.destinationPath = destinationFile.value();
        const auto sign = [&](const QString &path, bool calculateHash, FileSignature &signature) {
            return makeSignature(
                path,
                calculateHash,
                signature,
                cancellationRequested,
                result.cancelled,
                result.error,
                knownSignatures);
        };
        if (!sign(item.sourcePath, false, item.sourceSignature)
            || !sign(item.destinationPath, false, item.destinationSignature)) {
            return result;
        }

        // Files of different sizes cannot be identical, so only same-size pairs need hashing.
        const bool sameSize = item.sourceSignature.size == item.destinationSignature.size;
        if (sameSize
            && (!sign(item.sourcePath, true, item.sourceSignature)
                || !sign(item.destinationPath, true, item.destinationSignature))) {
            return result;
        }

        if (sameSize && item.sourceSignature.sha256 == item.destinationSignature.sha256) {
            item.action = Action::MoveToTrash;
            item.details = QStringLiteral("Contents are identical; the source copy will be moved to KDE Trash.");
        } else if (item.sourceSignature.modified > item.destinationSignature.modified) {
            item.action = Action::ReplaceDestination;
            item.details = QStringLiteral("Source is newer; the destination file will be permanently replaced.");
            // Replacement verifies the staged file against the source hash.
            if (!sameSize && !sign(item.sourcePath, true, item.sourceSignature)) {
                return result;
            }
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
