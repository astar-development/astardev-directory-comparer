#pragma once

#include <QByteArray>
#include <QDateTime>
#include <QHash>
#include <QSet>
#include <QString>
#include <QVector>

#include <atomic>

namespace DirectoryComparison
{

enum class Action {
    MoveToDestination,
    MoveToTrash,
    ReplaceDestination,
    ManualReview,
    BlockedBySymbolicLink
};

struct FileSignature {
    qint64 size = 0;
    QDateTime modified;
    QByteArray sha256;
    bool hasHash = false;

    bool operator==(const FileSignature &other) const;
};

struct Item {
    QString relativePath;
    QString sourcePath;
    QString destinationPath;
    QString details;
    Action action = Action::ManualReview;
    FileSignature sourceSignature;
    FileSignature destinationSignature;
    bool hasDestination = false;

    bool operator==(const Item &other) const;
};

struct Result {
    QVector<Item> items;
    QString error;
    bool cancelled = false;

    bool succeeded() const;
};

Result compare(
    const QString &sourceRoot,
    const QString &destinationRoot,
    const std::atomic_bool *cancellationRequested = nullptr,
    const QHash<QString, FileSignature> *knownSignatures = nullptr);
QString actionText(Action action);
bool isAutomatic(Action action);

}
