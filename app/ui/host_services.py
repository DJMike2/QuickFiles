"""Qt's side of app.host for this window: the Trash, the standard folders, and Qt's own messages in the log."""
from contextlib import contextmanager

from PySide6.QtCore import QFile, QStandardPaths, qInstallMessageHandler

from app import host
from app.logging_setup import log_qt_message

_LOCATIONS = {'Desktop': 'DesktopLocation', 'Documents': 'DocumentsLocation', 'Downloads': 'DownloadLocation',
              'Pictures': 'PicturesLocation', 'Music': 'MusicLocation', 'Videos': 'MoviesLocation'}


def _standard_folder(name):
    # Qt resolves Windows known-folder redirection and Linux desktop settings.
    return QStandardPaths.writableLocation(getattr(QStandardPaths, _LOCATIONS[name]))


def install_host_services():
    host.provide(trash=QFile.moveToTrash, standard_folder=_standard_folder)


def _handle_qt_message(message_type, context, message):
    log_qt_message(message_type.name, context.category or "qt", message)


@contextmanager
def qt_logging():
    previous = qInstallMessageHandler(_handle_qt_message)
    try:
        yield
    finally:
        qInstallMessageHandler(previous)
