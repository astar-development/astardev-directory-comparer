#include "mainwindow.h"

#include <QApplication>

int main(int argc, char *argv[])
{
    QApplication application(argc, argv);
    application.setApplicationName(QStringLiteral("Directory Comparer"));
    application.setOrganizationName(QStringLiteral("AstarDev"));

    MainWindow window;
    window.show();
    return application.exec();
}
