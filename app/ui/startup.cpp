#include "startup.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

namespace {
const char *APP_DATA_DIR_NAME = "DesktopOrganizerAI";
}

QString findCodebase() {
    QDir folder(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    const QString resources = folder.absoluteFilePath("../Resources");
    if (QFileInfo(resources + "/app/bootstrap.py").isFile())
        return QDir::cleanPath(resources);
#endif
    do {
        if (QFileInfo(folder.filePath("app/bootstrap.py")).isFile())
            return folder.absolutePath();
    } while (folder.cdUp());
    return {};
}

QString findPythonHome() {
#ifdef Q_OS_MACOS
    const QString home = findCodebase() + "/python";
#else
    const QString home = QCoreApplication::applicationDirPath() + "/python";
#endif
    return QFileInfo(home).isDir() ? home : QString();
}

QString findSitePackages(const QString &codebase, const QString &pythonHome) {
    const QString shipped = pythonHome + "/site-packages";
    if (!pythonHome.isEmpty() && QFileInfo(shipped).isDir())
        return shipped;
    const QDir environment(codebase + "/.venv");
    if (environment.exists("Lib/site-packages"))
        return environment.filePath("Lib/site-packages");
    for (const QString &version : QDir(environment.filePath("lib")).entryList({"python3*"}, QDir::Dirs))
        if (QFileInfo(environment.filePath("lib/" + version + "/site-packages")).isDir())
            return environment.filePath("lib/" + version + "/site-packages");
    return {};
}

EarlySettings earlySettings(const QString &appDataDir, const QString &codebase) {
    EarlySettings settings;
    settings.themesDir = codebase + "/app/ui/themes";
    QString desktop = QStandardPaths::writableLocation(QStandardPaths::DesktopLocation);
    if (desktop.isEmpty())
        desktop = QDir::homePath() + "/Desktop";
    settings.allowedRoot = settings.searchRoot = desktop;
    QString folder = appDataDir;
    if (folder.isEmpty()) {
#ifdef Q_OS_WIN
        folder = qEnvironmentVariable("APPDATA", QDir::homePath() + "/AppData/Roaming") + "/" + APP_DATA_DIR_NAME;
#elif defined(Q_OS_MACOS)
        folder = QDir::homePath() + "/Library/Application Support/" + APP_DATA_DIR_NAME;
#else
        folder = QDir::homePath() + "/.local/share/" + APP_DATA_DIR_NAME;
#endif
    }
    QFile file(folder + "/config.json");
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonObject stored = QJsonDocument::fromJson(file.readAll()).object();
        if (stored["theme"].isString())
            settings.theme = stored["theme"].toString();
        if (stored["allowed_root"].isString())
            settings.allowedRoot = stored["allowed_root"].toString();
        if (stored["search_root"].isString())
            settings.searchRoot = stored["search_root"].toString();
        settings.windowGeometry = stored["window_geometry"].toString().toLatin1();
    }
    return settings;
}
