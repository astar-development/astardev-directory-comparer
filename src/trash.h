#pragma once

#include <QString>

namespace Trash
{

enum class Result {
    Trashed,
    // This trash directory cannot take the file (e.g. a different filesystem); use KIO instead.
    Unsupported,
    Failed
};

// Picks the FreeDesktop trash for a local file: the home trash when the file shares its mount,
// otherwise $topdir/.Trash-$uid. infoPath is the Path= value to record (absolute or topdir-relative).
bool locationFor(const QString &filePath, QString &trashDirectory, QString &infoPath, QString &error);

// Moves a file into trashDirectory/files and writes trashDirectory/info/<name>.trashinfo,
// following the FreeDesktop Trash specification. Never overwrites an existing entry.
Result moveFile(const QString &filePath, const QString &trashDirectory, const QString &infoPath, QString &error);

}
