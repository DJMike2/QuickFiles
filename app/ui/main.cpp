// QuickFiles: the window, with the Python backend loaded inside this process.
#include <QApplication>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>

#include "backend.h"
#include "main_window.h"
#include "startup.h"

// A check that could not reach release/check.py still leaves a report saying why.
static int checkFailed(const QString &report, const QString &error) {
    fprintf(stderr, "Package check failed: %s\n", qPrintable(error));
    QFile file(report);
    if (file.open(QIODevice::WriteOnly))
        file.write(QJsonDocument(QJsonObject{{"passed", false}, {"error", error}}).toJson());
    return 1;
}

// QuickFiles --check REPORT [ENGINE]: verifies a packaged program with disposable files and no model
// downloads (release/check.py), then opens and closes the window. The exit code is 0 when all passed.
static int checkPackage(BackendOptions options, const QString &report, const QString &engine) {
    QTemporaryDir appData;
    options.appDataDir = appData.path();
    // Python reads the environment once, when it starts.
    qputenv("QUICKFILES_CHECK_REPORT", report.toUtf8());
    qputenv("QUICKFILES_CHECK_ENGINE", engine.toUtf8());
    Backend backend(options);
    QEventLoop loading;
    QString failure;
    QObject::connect(&backend, &Backend::started, &loading, &QEventLoop::quit);
    QObject::connect(&backend, &Backend::startFailed, &loading, [&](const QString &message) {
        failure = message;
        loading.quit();
    });
    backend.start();
    loading.exec();
    if (!failure.isEmpty())
        return checkFailed(report, failure);
    const QString result = backend.text("__import__('release.check', fromlist=['check_package']).check_package("
                                        "__import__('os').environ['QUICKFILES_CHECK_REPORT'], __import__('os').environ['QUICKFILES_CHECK_ENGINE'] or None)");
    if (result != "0")  // "1": the check wrote its own report
        return result == "1" ? 1 : checkFailed(report, result);
    MainWindow window(&backend, earlySettings(options.appDataDir, options.codebase));
    window.backendReady();
    window.show();
    QCoreApplication::processEvents();
    window.close();
    QCoreApplication::processEvents();
    return window.isVisible() ? 1 : 0;
}

int main(int argc, char **argv) {
    QApplication application(argc, argv);
    application.setApplicationName("QuickFiles");
    application.setOrganizationName("DesktopOrganizerAI");
    BackendOptions options;
    const QStringList arguments = application.arguments();
    if (arguments.value(1) == "--app-data")
        options.appDataDir = arguments.value(2);
    options.codebase = findCodebase();
    options.pythonHome = findPythonHome();
    options.sitePackages = findSitePackages(options.codebase, options.pythonHome);
    if (arguments.value(1) == "--check")
        return checkPackage(options, arguments.value(2), arguments.value(3));

    Backend backend(options);
    const auto settings = earlySettings(options.appDataDir, options.codebase);
    bool failed = false;
    QObject::connect(&backend, &Backend::startFailed, &application, [&](const QString &message) {
        fprintf(stderr, "%s\n", qPrintable(message));
        failed = true;
        QCoreApplication::exit(1);
    });
    QObject::connect(&application, &QApplication::aboutToQuit, &backend, &Backend::shutdown);

    // Load the services while Qt builds the window. Startup can finish before the window connects.
    backend.start();
    MainWindow window(&backend, settings);
    bool initialized = false;
    const auto activate = [&] {
        if (initialized || !backend.isReady())
            return;
        initialized = true;
        window.backendReady();
        QTimer::singleShot(200, &window, &MainWindow::showFirstRunIfNeeded);
    };
    QObject::connect(&backend, &Backend::started, &window, activate);
    window.show();
    if (failed)
        return 1;
    activate();
    return application.exec();
}
