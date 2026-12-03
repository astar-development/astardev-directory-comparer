#include "trash.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <QStorageInfo>
#include <QUrl>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace Trash
{

namespace
{

QString systemError(int error)
{
    return QString::fromLocal8Bit(std::strerror(error));
}

bool ensureTrashDirectories(const QString &trashDirectory, QString &error)
{
    if (!QDir().mkpath(trashDirectory + QStringLiteral("/files"))
        || !QDir().mkpath(trashDirectory + QStringLiteral("/info"))) {
        error = QStringLiteral("Cannot create trash directory: %1").arg(trashDirectory);
        return false;
    }
    return true;
}

}

bool locationFor(const QString &filePath, QString &trashDirectory, QString &infoPath, QString &error)
{
    const QString absolutePath = QFileInfo(filePath).absoluteFilePath();
    const QString homeTrash =
        QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Trash");
    const QStorageInfo fileStorage(absolutePath);
    const QStorageInfo homeStorage(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation));
    if (!fileStorage.isValid()) {
        error = QStringLiteral("Cannot find the mount point of %1").arg(absolutePath);
        return false;
    }

    if (homeStorage.isValid() && fileStorage.rootPath() == homeStorage.rootPath()) {
        trashDirectory = homeTrash;
        infoPath = absolutePath;
        return ensureTrashDirectories(trashDirectory, error);
    }

    const QString topDirectory = fileStorage.rootPath();
    trashDirectory = QDir(topDirectory).filePath(QStringLiteral(".Trash-%1").arg(::getuid()));
    const QByteArray encodedTrash = QFile::encodeName(trashDirectory);
    if (::mkdir(encodedTrash.constData(), 0700) != 0 && errno != EEXIST) {
        error = QStringLiteral("Cannot create %1: %2").arg(trashDirectory, systemError(errno));
        return false;
    }
    // The spec requires refusing a trash that is a symlink or belongs to someone else.
    struct stat status {};
    if (::lstat(encodedTrash.constData(), &status) != 0 || !S_ISDIR(status.st_mode)
        || status.st_uid != ::getuid()) {
        error = QStringLiteral("Refusing unsafe trash directory: %1").arg(trashDirectory);
        return false;
    }

    infoPath = QDir(topDirectory).relativeFilePath(absolutePath);
    return ensureTrashDirectories(trashDirectory, error);
}

Result moveFile(const QString &filePath, const QString &trashDirectory, const QString &infoPath, QString &error)
{
    const QByteArray contents = QByteArrayLiteral("[Trash Info]\nPath=")
        + QUrl::toPercentEncoding(infoPath, "/")
        + QByteArrayLiteral("\nDeletionDate=")
        + QDateTime::currentDateTime().toString(Qt::ISODate).toUtf8()
        + '\n';
    const QByteArray source = QFile::encodeName(filePath);
    const QString fileName = QFileInfo(filePath).fileName();

    constexpr int maxAttempts = 10000;
    for (int attempt = 0; attempt < maxAttempts; ++attempt) {
        const QString name = attempt == 0 ? fileName : QStringLiteral("%1 (%2)").arg(fileName).arg(attempt);
        const QByteArray info = QFile::encodeName(trashDirectory + QStringLiteral("/info/") + name
                                                  + QStringLiteral(".trashinfo"));
        const QByteArray target = QFile::encodeName(trashDirectory + QStringLiteral("/files/") + name);

        // Creating the info file with O_EXCL reserves the name, as the spec requires.
        const int fd = ::open(info.constData(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd < 0) {
            if (errno == EEXIST) {
                continue;
            }
            error = QStringLiteral("Cannot write trash info for %1: %2").arg(filePath, systemError(errno));
            return Result::Failed;
        }
        const bool written = ::write(fd, contents.constData(), contents.size()) == contents.size();
        const int writeError = errno;
        if (::close(fd) != 0 || !written) {
            ::unlink(info.constData());
            error = QStringLiteral("Cannot write trash info for %1: %2").arg(filePath, systemError(writeError));
            return Result::Failed;
        }

        if (::renameat2(AT_FDCWD, source.constData(), AT_FDCWD, target.constData(), RENAME_NOREPLACE) == 0) {
            return Result::Trashed;
        }
        const int renameError = errno;
        ::unlink(info.constData());
        if (renameError == EEXIST) {
            continue;
        }
        if (renameError == EXDEV || renameError == EINVAL || renameError == ENOSYS) {
            return Result::Unsupported;
        }
        error = QStringLiteral("Cannot move %1 to the trash: %2").arg(filePath, systemError(renameError));
        return Result::Failed;
    }

    error = QStringLiteral("No free trash name for %1").arg(filePath);
    return Result::Failed;
}

}
