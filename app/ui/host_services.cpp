#pragma push_macro("slots")
#undef slots
#include <pybind11/embed.h>
#pragma pop_macro("slots")

#include "host_services.h"

#include <QFile>
#include <QHash>
#include <QStandardPaths>
#include <QString>

namespace py = pybind11;

namespace {
const QHash<QString, QStandardPaths::StandardLocation> LOCATIONS = {
    {"Desktop", QStandardPaths::DesktopLocation}, {"Documents", QStandardPaths::DocumentsLocation},
    {"Downloads", QStandardPaths::DownloadLocation}, {"Pictures", QStandardPaths::PicturesLocation},
    {"Music", QStandardPaths::MusicLocation}, {"Videos", QStandardPaths::MoviesLocation}};

bool moveToTrash(const std::string &path) {
    // Moving a large folder can take a while; other backend threads keep running meanwhile.
    py::gil_scoped_release release;
    return QFile::moveToTrash(QString::fromStdString(path));
}

std::string standardFolder(const std::string &name) {
    // Qt resolves Windows known-folder redirection and Linux desktop settings.
    const auto location = LOCATIONS.constFind(QString::fromStdString(name));
    return location == LOCATIONS.constEnd() ? std::string() : QStandardPaths::writableLocation(*location).toStdString();
}

py::object *logQtMessage = nullptr;

void handleQtMessage(QtMsgType type, const QMessageLogContext &context, const QString &message) {
    static thread_local bool logging = false;
    if (logging || !Py_IsInitialized())
        return;
    logging = true;
    static const char *kinds[] = {"QtDebugMsg", "QtWarningMsg", "QtCriticalMsg", "QtFatalMsg", "QtInfoMsg"};
    try {
        py::gil_scoped_acquire gil;
        (*logQtMessage)(kinds[type], context.category ? context.category : "qt", message.toStdString());
    } catch (const std::exception &) {
        // A message that cannot be logged must not take the window down.
    }
    logging = false;
}
}  // namespace

void provideHostServices() {
    py::module_::import("app.host").attr("provide")(py::arg("trash") = py::cpp_function(moveToTrash),
                                                    py::arg("standard_folder") = py::cpp_function(standardFolder));
    logQtMessage = new py::object(py::module_::import("app.logging_setup").attr("log_qt_message"));
    logQtMessagesToBackend();
}

void logQtMessagesToBackend() { qInstallMessageHandler(handleQtMessage); }
