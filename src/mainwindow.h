#pragma once

#include "directorycomparison.h"

#include <QFutureWatcher>
#include <QMainWindow>
#include <QVector>

#include <atomic>
#include <memory>

class QLineEdit;
class QPushButton;
class QProgressBar;
class QTableView;
class QCloseEvent;
class DirectoryComparisonPreviewModel;

class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);

protected:
    void closeEvent(QCloseEvent *event) override;

private:
    void chooseDirectory(QLineEdit *target);
    void runComparison();
    void startComparison(
        const QString &source,
        const QString &destination,
        bool validatingPreview);
    void setComparisonUiBusy(bool busy);
    void cancelComparison();
    void comparisonFinished();
    void showResult(const DirectoryComparison::Result &result);
    void confirmActions();
    void applyActions();
    void runNextAction();
    void replaceDestination(const DirectoryComparison::Item &item);
    void finishAction(bool succeeded, const QString &error = {});
    bool validateDirectories(QString &source, QString &destination, QString &error) const;
    bool signatureIsCurrent(const QString &path, const DirectoryComparison::FileSignature &signature) const;

    QLineEdit *sourcePathEdit = nullptr;
    QLineEdit *destinationPathEdit = nullptr;
    QPushButton *sourceBrowseButton = nullptr;
    QPushButton *destinationBrowseButton = nullptr;
    QPushButton *compareButton = nullptr;
    QPushButton *cancelButton = nullptr;
    QPushButton *applyButton = nullptr;
    QProgressBar *comparisonProgressBar = nullptr;
    QTableView *previewTable = nullptr;
    DirectoryComparisonPreviewModel *previewModel = nullptr;
    QFutureWatcher<DirectoryComparison::Result> comparisonWatcher;
    std::shared_ptr<std::atomic_bool> cancellationRequested;
    QVector<DirectoryComparison::Item> pendingActions;
    int nextPendingAction = 0;
    int completedActions = 0;
    bool applyButtonEnabledBeforeComparison = false;
    bool applyingActions = false;
    bool validatingPreview = false;
    bool closeAfterComparison = false;
};
