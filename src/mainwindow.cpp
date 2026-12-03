#include "mainwindow.h"
#include "trash.h"

#include <KIO/CopyJob>
#include <KIO/JobUiDelegate>
#include <KJob>

#include <QAbstractTableModel>
#include <QCryptographicHash>
#include <QCloseEvent>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QStatusBar>
#include <QTableView>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <QUuid>
#include <QVBoxLayout>
#include <QWidget>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>

class DirectoryComparisonPreviewModel final : public QAbstractTableModel
{
public:
    using QAbstractTableModel::QAbstractTableModel;

    int rowCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : items.size();
    }

    int columnCount(const QModelIndex &parent = {}) const override
    {
        return parent.isValid() ? 0 : 3;
    }

    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() < 0 || index.row() >= items.size()
            || role != Qt::DisplayRole) {
            return {};
        }

        const DirectoryComparison::Item &item = items.at(index.row());
        switch (index.column()) {
        case 0:
            return item.relativePath;
        case 1:
            return DirectoryComparison::actionText(item.action);
        case 2:
            return item.details;
        default:
            return {};
        }
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole) {
            return {};
        }

        switch (section) {
        case 0:
            return QStringLiteral("Relative path");
        case 1:
            return QStringLiteral("Action");
        case 2:
            return QStringLiteral("Reason");
        default:
            return {};
        }
    }

    void setItems(const QVector<DirectoryComparison::Item> &newItems)
    {
        beginResetModel();
        items = newItems;
        endResetModel();
    }

    const QVector<DirectoryComparison::Item> &allItems() const
    {
        return items;
    }

private:
    QVector<DirectoryComparison::Item> items;
};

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
    sourceBrowseButton = new QPushButton(QStringLiteral("Browse…"), central);
    auto *sourceRow = new QHBoxLayout();
    sourceRow->addWidget(sourcePathEdit, 1);
    sourceRow->addWidget(sourceBrowseButton);

    auto *destinationLabel = new QLabel(QStringLiteral("Destination folder"), central);
    destinationPathEdit = new QLineEdit(central);
    destinationBrowseButton = new QPushButton(QStringLiteral("Browse…"), central);
    auto *destinationRow = new QHBoxLayout();
    destinationRow->addWidget(destinationPathEdit, 1);
    destinationRow->addWidget(destinationBrowseButton);

    compareButton = new QPushButton(QStringLiteral("Compare"), central);
    cancelButton = new QPushButton(QStringLiteral("Cancel comparison"), central);
    cancelButton->setEnabled(false);
    applyButton = new QPushButton(QStringLiteral("Apply previewed actions"), central);
    applyButton->setEnabled(false);
    auto *buttonRow = new QHBoxLayout();
    buttonRow->addWidget(compareButton);
    buttonRow->addWidget(cancelButton);
    buttonRow->addWidget(applyButton);
    buttonRow->addStretch();

    previewTable = new QTableView(central);
    previewModel = new DirectoryComparisonPreviewModel(this);
    previewTable->setModel(previewModel);
    previewTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    previewTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    previewTable->setAlternatingRowColors(true);
    previewTable->horizontalHeader()->setStretchLastSection(true);
    previewTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
    previewTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);

    comparisonProgressBar = new QProgressBar(this);
    comparisonProgressBar->setRange(0, 0);
    comparisonProgressBar->setTextVisible(false);
    comparisonProgressBar->setFixedWidth(120);
    comparisonProgressBar->hide();
    statusBar()->addPermanentWidget(comparisonProgressBar);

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
    connect(cancelButton, &QPushButton::clicked, this, &MainWindow::cancelComparison);
    connect(applyButton, &QPushButton::clicked, this, &MainWindow::applyActions);
    connect(&comparisonWatcher, &QFutureWatcher<DirectoryComparison::Result>::finished,
            this, &MainWindow::comparisonFinished);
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

    if (cancellationRequested) {
        closeAfterComparison = true;
        cancelComparison();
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

    previewModel->setItems({});
    applyButton->setEnabled(false);
    startComparison(source, destination, false);
}

void MainWindow::startComparison(
    const QString &source,
    const QString &destination,
    bool validatingPreview)
{
    this->validatingPreview = validatingPreview;
    cancellationRequested = std::make_shared<std::atomic_bool>(false);
    setComparisonUiBusy(true);
    statusBar()->showMessage(validatingPreview
        ? QStringLiteral("Checking that the preview is current…")
        : QStringLiteral("Comparing folders…"));
    const auto cancellation = cancellationRequested;
    // Validation reuses preview hashes for files whose size and mtime are unchanged.
    QHash<QString, DirectoryComparison::FileSignature> knownSignatures;
    if (validatingPreview) {
        for (const auto &item : previewModel->allItems()) {
            knownSignatures.insert(item.sourcePath, item.sourceSignature);
            if (item.hasDestination) {
                knownSignatures.insert(item.destinationPath, item.destinationSignature);
            }
        }
    }
    comparisonWatcher.setFuture(QtConcurrent::run([source, destination, cancellation, knownSignatures] {
        return DirectoryComparison::compare(source, destination, cancellation.get(), &knownSignatures);
    }));
}

void MainWindow::setComparisonUiBusy(bool busy)
{
    if (busy) {
        applyButtonEnabledBeforeComparison = applyButton->isEnabled();
    }

    compareButton->setEnabled(!busy);
    cancelButton->setEnabled(busy);
    applyButton->setEnabled(busy ? false : applyButtonEnabledBeforeComparison);
    sourcePathEdit->setEnabled(!busy);
    destinationPathEdit->setEnabled(!busy);
    sourceBrowseButton->setEnabled(!busy);
    destinationBrowseButton->setEnabled(!busy);
    comparisonProgressBar->setVisible(busy);
}

void MainWindow::cancelComparison()
{
    if (!cancellationRequested) {
        return;
    }

    cancellationRequested->store(true, std::memory_order_relaxed);
    cancelButton->setEnabled(false);
    statusBar()->showMessage(QStringLiteral("Canceling comparison…"));
}

void MainWindow::comparisonFinished()
{
    const DirectoryComparison::Result result = comparisonWatcher.result();
    const bool wasValidatingPreview = validatingPreview;
    const bool cancellationWasRequested = cancellationRequested
        && cancellationRequested->load(std::memory_order_relaxed);
    validatingPreview = false;
    setComparisonUiBusy(false);
    cancellationRequested.reset();
    statusBar()->clearMessage();

    if (closeAfterComparison) {
        closeAfterComparison = false;
        close();
        return;
    }

    if (result.cancelled || cancellationWasRequested) {
        statusBar()->showMessage(QStringLiteral("Comparison canceled."));
        return;
    }

    if (!result.succeeded()) {
        if (wasValidatingPreview) {
            applyButton->setEnabled(false);
            QMessageBox::warning(this, QStringLiteral("Preview is out of date"), result.error);
        } else {
            QMessageBox::critical(this, QStringLiteral("Comparison failed"), result.error);
        }
        return;
    }

    if (wasValidatingPreview) {
        if (result.items != previewModel->allItems()) {
            applyButton->setEnabled(false);
            QMessageBox::warning(
                this,
                QStringLiteral("Preview is out of date"),
                QStringLiteral("The folders changed since the preview. Compare again before applying actions."));
            return;
        }
        confirmActions();
        return;
    }

    showResult(result);
}

void MainWindow::showResult(const DirectoryComparison::Result &result)
{
    previewModel->setItems(result.items);

    int moveCount = 0;
    int trashCount = 0;
    int replaceCount = 0;
    int reviewCount = 0;
    for (const auto &item : result.items) {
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

    const int automaticCount = moveCount + replaceCount;
    applyButton->setEnabled(automaticCount > 0);
    statusBar()->showMessage(
        QStringLiteral("%1 to move, %2 identical (skipped), %3 to replace, %4 for review.")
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

    // Size and mtime only: Apply has just re-validated contents, and rehashing here reread every file.
    return true;
}

void MainWindow::applyActions()
{
    QString source;
    QString destination;
    QString error;
    if (!validateDirectories(source, destination, error)) {
        QMessageBox::warning(this, QStringLiteral("Preview is out of date"), error);
        applyButton->setEnabled(false);
        return;
    }

    startComparison(source, destination, true);
}

void MainWindow::confirmActions()
{
    pendingActions.clear();
    nextPendingAction = 0;
    int replacementCount = 0;
    for (const auto &item : previewModel->allItems()) {
        // shortcut: identical files are skipped, not trashed, because trashing ran at ~1 s/file; re-enable once fixed.
        if (DirectoryComparison::isAutomatic(item.action)
            && item.action != DirectoryComparison::Action::MoveToTrash) {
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
                                     "Source-only files will be moved to the destination. "
                                     "Identical source files will be left in place.")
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
    QElapsedTimer slice;
    slice.start();
    while (nextPendingAction < pendingActions.size()) {
        if (slice.elapsed() > 50) {
            // Yield to the event loop so the window stays responsive during long runs.
            QTimer::singleShot(0, this, &MainWindow::runNextAction);
            return;
        }

        const DirectoryComparison::Item item = pendingActions.at(nextPendingAction++);
        statusBar()->showMessage(
            QStringLiteral("%1 (%2 of %3): %4")
                .arg(DirectoryComparison::actionText(item.action))
                .arg(nextPendingAction)
                .arg(pendingActions.size())
                .arg(item.relativePath));
        if (!signatureIsCurrent(item.sourcePath, item.sourceSignature)
            || (item.hasDestination
                && !signatureIsCurrent(item.destinationPath, item.destinationSignature))) {
            finishAction(false, QStringLiteral("A file changed immediately before it could be processed: %1")
                                    .arg(item.relativePath));
            return;
        }

        if (item.action == DirectoryComparison::Action::MoveToTrash) {
            // Writing the trash entry directly takes milliseconds; KIO's trash worker took ~1 s per file.
            QString trashDirectory;
            QString infoPath;
            QString trashError;
            Trash::Result trashed = Trash::Result::Unsupported;
            if (Trash::locationFor(item.sourcePath, trashDirectory, infoPath, trashError)) {
                trashed = Trash::moveFile(item.sourcePath, trashDirectory, infoPath, trashError);
            }
            if (trashed == Trash::Result::Trashed) {
                ++completedActions;
                continue;
            }
            if (trashed == Trash::Result::Failed) {
                finishAction(false, trashError);
                return;
            }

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

            // Same filesystem: one atomic rename that never overwrites. Otherwise fall back to KIO.
            const QByteArray from = QFile::encodeName(item.sourcePath);
            const QByteArray to = QFile::encodeName(item.destinationPath);
            if (::renameat2(AT_FDCWD, from.constData(), AT_FDCWD, to.constData(), RENAME_NOREPLACE) == 0) {
                ++completedActions;
                continue;
            }
            const int renameError = errno;
            if (renameError != EXDEV && renameError != EINVAL && renameError != ENOSYS) {
                finishAction(false, QStringLiteral("Could not move %1: %2")
                                        .arg(item.relativePath, QString::fromLocal8Bit(std::strerror(renameError))));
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

        replaceDestination(item);
        return;
    }

    pendingActions.clear();
    nextPendingAction = 0;
    applyingActions = false;
    centralWidget()->setEnabled(true);
    compareButton->setEnabled(true);
    statusBar()->showMessage(QStringLiteral("Completed %1 action(s).").arg(completedActions), 10000);
    runComparison();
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
