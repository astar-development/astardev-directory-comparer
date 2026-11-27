#include "mainwindow.h"

#include <KIO/CopyJob>
#include <KIO/JobUiDelegate>
#include <KJob>

#include <QCryptographicHash>
#include <QCloseEvent>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QUuid>
#include <QVBoxLayout>
#include <QWidget>

namespace
{

QString normalizedPath(const QString &path)
{
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return QDir::cleanPath(canonical.isEmpty() ? QFileInfo(path).absoluteFilePath() : canonical);
}

bool isWithin(const QString &candidate, const QString &root)
{
    const QString relative = QDir(root).relativeFilePath(candidate);
    return relative == QStringLiteral(".")
        || (!relative.startsWith(QStringLiteral("../")) && relative != QStringLiteral(".."));
}

bool hashFile(const QString &path, QByteArray &hash, QString &error)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = QStringLiteral("Cannot read %1: %2").arg(path, file.errorString());
        return false;
    }

    QCryptographicHash digest(QCryptographicHash::Sha256);
    while (!file.atEnd()) {
        const QByteArray chunk = file.read(1024 * 1024);
        if (chunk.isEmpty() && file.error() != QFileDevice::NoError) {
            error = QStringLiteral("Error reading %1: %2").arg(path, file.errorString());
            return false;
        }
        digest.addData(chunk);
    }

    hash = digest.result();
    return true;
}

QString temporarySiblingPath(const QString &path, const QString &tag)
{
    const QFileInfo info(path);
    const QString name = QStringLiteral(".%1.directory-comparer-%2-%3")
        .arg(info.fileName(), tag, QUuid::createUuid().toString(QUuid::WithoutBraces));
    return info.dir().filePath(name);
}

bool containsSymbolicLink(const QString &path)
{
    const QString absolutePath = QDir::cleanPath(QFileInfo(path).absoluteFilePath());
    QString current = QDir::rootPath();
    const QStringList components = absolutePath.split(QDir::separator(), Qt::SkipEmptyParts);

    for (const QString &component : components) {
        current = QDir(current).filePath(component);
        if (QFileInfo(current).isSymLink()) {
            return true;
        }
    }

    return false;
}

}

MainWindow::MainWindow(QWidget *parent)
    : QMainWindow(parent)
{
    setWindowTitle(QStringLiteral("Directory Comparer"));
    resize(900, 600);

    auto *central = new QWidget(this);
    auto *layout = new QVBoxLayout(central);

    auto *sourceLabel = new QLabel(QStringLiteral("Source folder"), central);
    sourcePathEdit = new QLineEdit(central);
    auto *sourceBrowseButton = new QPushButton(QStringLiteral("Browse…"), central);
    auto *sourceRow = new QHBoxLayout();
    sourceRow->addWidget(sourcePathEdit, 1);
    sourceRow->addWidget(sourceBrowseButton);

    auto *destinationLabel = new QLabel(QStringLiteral("Destination folder"), central);
    destinationPathEdit = new QLineEdit(central);
    auto *destinationBrowseButton = new QPushButton(QStringLiteral("Browse…"), central);
    auto *destinationRow = new QHBoxLayout();
    destinationRow->addWidget(destinationPathEdit, 1);
    destinationRow->addWidget(destinationBrowseButton);

    compareButton = new QPushButton(QStringLiteral("Compare"), central);
    applyButton = new QPushButton(QStringLiteral("Apply previewed actions"), central);
    applyButton->setEnabled(false);
    auto *buttonRow = new QHBoxLayout();
    buttonRow->addWidget(compareButton);
    buttonRow->addWidget(applyButton);
    buttonRow->addStretch();

    previewTable = new QTableWidget(central);
    previewTable->setColumnCount(3);
    previewTable->setHorizontalHeaderLabels({
        QStringLiteral("Relative path"),
        QStringLiteral("Action"),
        QStringLiteral("Reason")
    });
    previewTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    previewTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    previewTable->setAlternatingRowColors(true);
    previewTable->horizontalHeader()->setStretchLastSection(true);
    previewTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    previewTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);

    layout->addWidget(sourceLabel);
    layout->addLayout(sourceRow);
    layout->addWidget(destinationLabel);
    layout->addLayout(destinationRow);
    layout->addLayout(buttonRow);
    layout->addWidget(previewTable, 1);
    setCentralWidget(central);

    connect(sourceBrowseButton, &QPushButton::clicked, this, [this] {
        chooseDirectory(sourcePathEdit);
    });
    connect(destinationBrowseButton, &QPushButton::clicked, this, [this] {
        chooseDirectory(destinationPathEdit);
    });
    connect(compareButton, &QPushButton::clicked, this, &MainWindow::runComparison);
    connect(applyButton, &QPushButton::clicked, this, &MainWindow::applyActions);
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    if (applyingActions) {
        QMessageBox::information(
            this,
            QStringLiteral("File operations in progress"),
            QStringLiteral("Wait for the current file operations to finish before closing."));
        event->ignore();
        return;
    }

    QMainWindow::closeEvent(event);
}

void MainWindow::chooseDirectory(QLineEdit *target)
{
    const QString startDirectory = target->text().isEmpty()
        ? QDir::homePath()
        : target->text();
    const QString selected = QFileDialog::getExistingDirectory(
        this,
        QStringLiteral("Select folder"),
        startDirectory,
        QFileDialog::ShowDirsOnly);
    if (!selected.isEmpty()) {
        target->setText(selected);
    }
}

bool MainWindow::validateDirectories(QString &source, QString &destination, QString &error) const
{
    const QFileInfo sourceInfo(sourcePathEdit->text());
    const QFileInfo destinationInfo(destinationPathEdit->text());
    if (!sourceInfo.exists() || !sourceInfo.isDir() || sourceInfo.isSymLink()) {
        error = QStringLiteral("Select an existing source directory that is not a symbolic link.");
        return false;
    }
    if (!destinationInfo.exists() || !destinationInfo.isDir() || destinationInfo.isSymLink()) {
        error = QStringLiteral("Select an existing destination directory that is not a symbolic link.");
        return false;
    }

    source = normalizedPath(sourcePathEdit->text());
    destination = normalizedPath(destinationPathEdit->text());
    if (source == destination || isWithin(source, destination) || isWithin(destination, source)) {
        error = QStringLiteral("Source and destination must be separate, non-nested directories.");
        return false;
    }

    if (!sourceInfo.isReadable() || !destinationInfo.isReadable()) {
        error = QStringLiteral("Both directories must be readable.");
        return false;
    }

    return true;
}

void MainWindow::runComparison()
{
    QString source;
    QString destination;
    QString error;
    if (!validateDirectories(source, destination, error)) {
        QMessageBox::warning(this, QStringLiteral("Cannot compare folders"), error);
        return;
    }

    const DirectoryComparison::Result result = DirectoryComparison::compare(source, destination);
    if (!result.succeeded()) {
        QMessageBox::critical(this, QStringLiteral("Comparison failed"), result.error);
        return;
    }

    showResult(result);
}

void MainWindow::showResult(const DirectoryComparison::Result &result)
{
    previewItems = result.items;
    previewTable->setRowCount(previewItems.size());

    int moveCount = 0;
    int trashCount = 0;
    int replaceCount = 0;
    int reviewCount = 0;
    for (int row = 0; row < previewItems.size(); ++row) {
        const auto &item = previewItems.at(row);
        previewTable->setItem(row, 0, new QTableWidgetItem(item.relativePath));
        previewTable->setItem(row, 1, new QTableWidgetItem(DirectoryComparison::actionText(item.action)));
        previewTable->setItem(row, 2, new QTableWidgetItem(item.details));

        switch (item.action) {
        case DirectoryComparison::Action::MoveToDestination:
            ++moveCount;
            break;
        case DirectoryComparison::Action::MoveToTrash:
            ++trashCount;
            break;
        case DirectoryComparison::Action::ReplaceDestination:
            ++replaceCount;
            break;
        case DirectoryComparison::Action::ManualReview:
        case DirectoryComparison::Action::BlockedBySymbolicLink:
            ++reviewCount;
            break;
        }
    }

    const int automaticCount = moveCount + trashCount + replaceCount;
    applyButton->setEnabled(automaticCount > 0);
    statusBar()->showMessage(
        QStringLiteral("%1 to move, %2 to Trash, %3 to replace, %4 for review.")
            .arg(moveCount)
            .arg(trashCount)
            .arg(replaceCount)
            .arg(reviewCount));
}

bool MainWindow::signatureIsCurrent(
    const QString &path,
    const DirectoryComparison::FileSignature &signature) const
{
    const QFileInfo info(path);
    if (!info.exists() || !info.isFile() || info.isSymLink()
        || containsSymbolicLink(path)
        || info.size() != signature.size || info.lastModified() != signature.modified) {
        return false;
    }

    if (!signature.hasHash) {
        return true;
    }

    QByteArray currentHash;
    QString error;
    return hashFile(path, currentHash, error) && currentHash == signature.sha256;
}

bool MainWindow::previewIsCurrent(QString &error) const
{
    QString source;
    QString destination;
    if (!validateDirectories(source, destination, error)) {
        return false;
    }

    const DirectoryComparison::Result current = DirectoryComparison::compare(source, destination);
    if (!current.succeeded()) {
        error = current.error;
        return false;
    }

    if (current.items != previewItems) {
        error = QStringLiteral("The folders changed since the preview. Compare again before applying actions.");
        return false;
    }

    return true;
}

void MainWindow::applyActions()
{
    QString error;
    if (!previewIsCurrent(error)) {
        QMessageBox::warning(this, QStringLiteral("Preview is out of date"), error);
        applyButton->setEnabled(false);
        return;
    }

    pendingActions.clear();
    int replacementCount = 0;
    for (const auto &item : previewItems) {
        if (DirectoryComparison::isAutomatic(item.action)) {
            pendingActions.append(item);
            if (item.action == DirectoryComparison::Action::ReplaceDestination) {
                ++replacementCount;
            }
        }
    }

    if (pendingActions.isEmpty()) {
        return;
    }

    QString message = QStringLiteral("Apply %1 file action(s)?\n\n"
                                     "Identical source files will be moved to KDE Trash. "
                                     "Source-only files will be moved to the destination.")
                          .arg(pendingActions.size());
    if (replacementCount > 0) {
        message += QStringLiteral("\n\n%1 older destination file(s) will be permanently replaced.")
                       .arg(replacementCount);
    }
    message += QStringLiteral("\n\nFiles marked for manual review will be left untouched.");

    if (QMessageBox::question(
            this,
            QStringLiteral("Confirm file operations"),
            message,
            QMessageBox::Apply | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Apply) {
        return;
    }

    compareButton->setEnabled(false);
    applyButton->setEnabled(false);
    centralWidget()->setEnabled(false);
    applyingActions = true;
    completedActions = 0;
    runNextAction();
}

void MainWindow::runNextAction()
{
    if (pendingActions.isEmpty()) {
        applyingActions = false;
        centralWidget()->setEnabled(true);
        compareButton->setEnabled(true);
        statusBar()->showMessage(QStringLiteral("Completed %1 action(s).").arg(completedActions), 10000);
        runComparison();
        return;
    }

    const DirectoryComparison::Item item = pendingActions.takeFirst();
    statusBar()->showMessage(
        QStringLiteral("%1: %2")
            .arg(DirectoryComparison::actionText(item.action), item.relativePath));
    if (!signatureIsCurrent(item.sourcePath, item.sourceSignature)
        || (item.hasDestination
            && !signatureIsCurrent(item.destinationPath, item.destinationSignature))) {
        finishAction(false, QStringLiteral("A file changed immediately before it could be processed: %1")
                                .arg(item.relativePath));
        return;
    }

    if (item.action == DirectoryComparison::Action::MoveToDestination) {
        if (QFileInfo(item.destinationPath).exists() || QFileInfo(item.destinationPath).isSymLink()) {
            finishAction(false, QStringLiteral("The destination path is no longer available: %1")
                                    .arg(item.destinationPath));
            return;
        }

        const QString parentDirectory = QFileInfo(item.destinationPath).absolutePath();
        if (containsSymbolicLink(parentDirectory)) {
            finishAction(false, QStringLiteral("A symbolic link appeared in the destination path: %1")
                                    .arg(parentDirectory));
            return;
        }
        if (!QDir().mkpath(parentDirectory)) {
            finishAction(false, QStringLiteral("Cannot create destination directory: %1").arg(parentDirectory));
            return;
        }
        if (containsSymbolicLink(parentDirectory)
            || QFileInfo(item.destinationPath).exists()
            || QFileInfo(item.destinationPath).isSymLink()) {
            finishAction(false, QStringLiteral("The destination path changed during the operation: %1")
                                    .arg(item.destinationPath));
            return;
        }

        auto *job = KIO::moveAs(
            QUrl::fromLocalFile(item.sourcePath),
            QUrl::fromLocalFile(item.destinationPath),
            KIO::HideProgressInfo);
        job->uiDelegate()->setAutoErrorHandlingEnabled(false);
        connect(job, &KJob::result, this, [this, item](KJob *finishedJob) {
            if (finishedJob->error() != 0) {
                finishAction(false, QStringLiteral("Could not move %1: %2")
                                        .arg(item.relativePath, finishedJob->errorString()));
                return;
            }
            finishAction(true);
        });
        return;
    }

    if (item.action == DirectoryComparison::Action::MoveToTrash) {
        auto *job = KIO::trash(QUrl::fromLocalFile(item.sourcePath), KIO::HideProgressInfo);
        job->uiDelegate()->setAutoErrorHandlingEnabled(false);
        connect(job, &KJob::result, this, [this, item](KJob *finishedJob) {
            if (finishedJob->error() != 0) {
                finishAction(false, QStringLiteral("Could not move %1 to KDE Trash: %2")
                                        .arg(item.relativePath, finishedJob->errorString()));
                return;
            }
            finishAction(true);
        });
        return;
    }

    replaceDestination(item);
}

void MainWindow::replaceDestination(const DirectoryComparison::Item &item)
{
    const QString temporaryPath = temporarySiblingPath(item.destinationPath, QStringLiteral("new"));
    const QString backupPath = temporarySiblingPath(item.destinationPath, QStringLiteral("old"));
    const QUrl temporaryUrl = QUrl::fromLocalFile(temporaryPath);
    auto *job = KIO::moveAs(
        QUrl::fromLocalFile(item.sourcePath),
        temporaryUrl,
        KIO::HideProgressInfo);
    job->uiDelegate()->setAutoErrorHandlingEnabled(false);

    connect(job, &KJob::result, this, [this, item, temporaryPath, backupPath](KJob *finishedJob) {
        if (finishedJob->error() != 0) {
            finishAction(false, QStringLiteral("Could not stage %1 for replacement: %2")
                                    .arg(item.relativePath, finishedJob->errorString()));
            return;
        }

        auto restoreSource = [this, item, temporaryPath](const QString &reason) {
            auto *restoreJob = KIO::moveAs(
                QUrl::fromLocalFile(temporaryPath),
                QUrl::fromLocalFile(item.sourcePath),
                KIO::HideProgressInfo);
            restoreJob->uiDelegate()->setAutoErrorHandlingEnabled(false);
            connect(restoreJob, &KJob::result, this, [this, item, reason, temporaryPath](KJob *restoreResult) {
                QString message = reason;
                if (restoreResult->error() != 0) {
                    message += QStringLiteral("\nThe source could not be restored; it remains at %1.")
                                   .arg(temporaryPath);
                }
                finishAction(false, message);
            });
        };

        QByteArray stagedHash;
        QString hashError;
        if (!hashFile(temporaryPath, stagedHash, hashError)
            || stagedHash != item.sourceSignature.sha256) {
            const QString reason = hashError.isEmpty()
                ? QStringLiteral("The source changed while it was being staged; the destination was left untouched.")
                : hashError;
            restoreSource(reason);
            return;
        }

        if (!signatureIsCurrent(item.destinationPath, item.destinationSignature)) {
            restoreSource(QStringLiteral("The destination changed after comparison; replacement was cancelled."));
            return;
        }

        QFile stagedFile(temporaryPath);
        if (!stagedFile.open(QIODevice::ReadOnly)
            || !stagedFile.setFileTime(item.sourceSignature.modified, QFileDevice::FileModificationTime)) {
            const QString reason = QStringLiteral("Could not preserve the source modification time on the staged file.");
            restoreSource(reason);
            return;
        }
        stagedFile.close();

        if (!QFile::rename(item.destinationPath, backupPath)) {
            restoreSource(QStringLiteral("Could not safely move the older destination aside; it was not replaced."));
            return;
        }

        if (!signatureIsCurrent(backupPath, item.destinationSignature)) {
            const bool destinationRestored = QFile::rename(backupPath, item.destinationPath);
            const QString reason = destinationRestored
                ? QStringLiteral("The destination changed during replacement; its current version was restored.")
                : QStringLiteral("The destination changed during replacement and could not be restored. "
                                 "Its current version remains at %1.")
                      .arg(backupPath);
            restoreSource(reason);
            return;
        }

        if (!QFile::rename(temporaryPath, item.destinationPath)) {
            const bool destinationRestored = QFile::rename(backupPath, item.destinationPath);
            const QString reason = destinationRestored
                ? QStringLiteral("Could not install the newer source; the original destination was restored.")
                : QStringLiteral("Could not install the newer source or restore the original destination. "
                                 "The original remains at %1.")
                      .arg(backupPath);
            restoreSource(reason);
            return;
        }

        if (!QFile::remove(backupPath)) {
            finishAction(
                false,
                QStringLiteral("The newer source was installed, but the old destination could not be permanently removed. "
                               "It remains at %1.")
                    .arg(backupPath));
            return;
        }

        finishAction(true);
    });
}

void MainWindow::finishAction(bool succeeded, const QString &error)
{
    if (!succeeded) {
        pendingActions.clear();
        applyingActions = false;
        centralWidget()->setEnabled(true);
        compareButton->setEnabled(true);
        QMessageBox::critical(
            this,
            QStringLiteral("File operation stopped"),
            error + QStringLiteral("\n\n%1 action(s) completed before the failure.")
                        .arg(completedActions));
        runComparison();
        return;
    }

    ++completedActions;
    runNextAction();
}
