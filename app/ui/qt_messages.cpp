#pragma push_macro("slots")
#undef slots
#include <pybind11/embed.h>
#pragma pop_macro("slots")

#include "qt_messages.h"

#include <QString>

namespace py = pybind11;

namespace {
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

void logQtMessagesToBackend() {
    if (!logQtMessage)
        logQtMessage = new py::object(py::module_::import("app.logging_setup").attr("log_qt_message"));
    qInstallMessageHandler(handleQtMessage);
}
