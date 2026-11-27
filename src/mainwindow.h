#pragma once

#include "directorycomparison.h"

#include <QMainWindow>
#include <QVector>

class QLineEdit;
class QPushButton;
class QTableWidget;
class QCloseEvent;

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
    void showResult(const DirectoryComparison::Result &result);
    void applyActions();
    void runNextAction();
    void replaceDestination(const DirectoryComparison::Item &item);
    void finishAction(bool succeeded, const QString &error = {});
    bool validateDirectories(QString &source, QString &destination, QString &error) const;
    bool previewIsCurrent(QString &error) const;
    bool signatureIsCurrent(const QString &path, const DirectoryComparison::FileSignature &signature) const;

    QLineEdit *sourcePathEdit = nullptr;
    QLineEdit *destinationPathEdit = nullptr;
    QPushButton *compareButton = nullptr;
    QPushButton *applyButton = nullptr;
    QTableWidget *previewTable = nullptr;
    QVector<DirectoryComparison::Item> previewItems;
    QVector<DirectoryComparison::Item> pendingActions;
    int completedActions = 0;
    bool applyingActions = false;
};
