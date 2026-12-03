"""Qt's side of app.host for this window: the Trash and the standard folders."""
from PySide6.QtCore import QFile, QStandardPaths

from app import host

_LOCATIONS = {'Desktop': 'DesktopLocation', 'Documents': 'DocumentsLocation', 'Downloads': 'DownloadLocation',
              'Pictures': 'PicturesLocation', 'Music': 'MusicLocation', 'Videos': 'MoviesLocation'}


def _standard_folder(name):
    # Qt resolves Windows known-folder redirection and Linux desktop settings.
    return QStandardPaths.writableLocation(getattr(QStandardPaths, _LOCATIONS[name]))


def install_host_services():
    host.provide(trash=QFile.moveToTrash, standard_folder=_standard_folder)
