// QuickFiles: the window, with the Python backend loaded inside this process.
#include <QApplication>
#include <QTimer>
#include <cstdio>

#include "backend.h"
#include "main_window.h"
#include "startup.h"

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    application.setApplicationName("QuickFiles");
    application.setOrganizationName("DesktopOrganizerAI");
    BackendOptions options;
    const QStringList arguments = application.arguments();
    if (arguments.value(1) == "--app-data")
        options.appDataDir = arguments.value(2);
    options.codebase = findCodebase();
    options.sitePackages = findSitePackages(options.codebase);
    options.pythonHome = findPythonHome();

    Backend backend(options);
    MainWindow window(&backend, earlySettings(options.appDataDir, options.codebase));
    QObject::connect(&backend, &Backend::started, &window, [&window] {
        window.backendReady();
        QTimer::singleShot(200, &window, &MainWindow::showFirstRunIfNeeded);
    });
    QObject::connect(&backend, &Backend::startFailed, &window, [](const QString &message) {
        fprintf(stderr, "%s\n", qPrintable(message));
        QCoreApplication::exit(1);
    });
    QObject::connect(&application, &QApplication::aboutToQuit, &backend, &Backend::shutdown);
    window.show();
    backend.start();
    return application.exec();
}
