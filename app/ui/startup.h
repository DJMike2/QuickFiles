// What the program works out before the backend has loaded: where the backend is, and the few saved
// preferences the window shows straight away.
#pragma once
#include <QByteArray>
#include <QString>

struct EarlySettings {
    QString theme = QStringLiteral("light");
    QString allowedRoot, searchRoot;
    QByteArray windowGeometry;
    QString themesDir;
};

// The folder that holds the `app` package: beside the program, or above it in a source checkout.
QString findCodebase();
// The Python runtime shipped beside the program; empty in a source checkout, which uses the system's.
QString findPythonHome();
// The backend's Python packages: shipped with that runtime, or the project's virtual environment.
QString findSitePackages(const QString &codebase, const QString &pythonHome = findPythonHome());
// Read from the preferences file, which the backend owns. appDataDir is empty for the user's own.
EarlySettings earlySettings(const QString &appDataDir, const QString &codebase);
