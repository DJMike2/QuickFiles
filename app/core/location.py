"""Plain facts about where a selected folder is, so the model judges folders and files in context.

Only facts the operating system reports are used: the user's standard folders (Windows known
folders, Linux XDG user directories, both through Qt) and the kind of drive that holds the folder."""
import logging
import os
import sys
from pathlib import Path

log = logging.getLogger(__name__)

_STANDARD = (('Desktop', 'DesktopLocation'), ('Documents', 'DocumentsLocation'), ('Downloads', 'DownloadLocation'),
             ('Pictures', 'PicturesLocation'), ('Music', 'MusicLocation'), ('Videos', 'MoviesLocation'))


def standard_folders():
    """{resolved path: label} for the user's standard folders, as the OS reports them."""
    try:
        from PySide6.QtCore import QStandardPaths
    except ImportError:
        return {}
    home = Path.home().resolve()
    found = {}
    for label, attribute in _STANDARD:
        try:
            path = QStandardPaths.writableLocation(getattr(QStandardPaths, attribute))
            resolved = Path(path).resolve() if path else None
        except (OSError, RuntimeError, ValueError):
            continue
        if resolved and resolved != home:
            found[resolved] = label
    return found


def _windows_drive(path):
    import ctypes
    drive = path.drive
    if not drive:
        return ''
    kind = ctypes.windll.kernel32.GetDriveTypeW(drive + '\\')
    system = os.environ.get('SystemDrive', 'C:').rstrip('\\/').casefold() == drive.casefold()
    names = {2: 'a removable drive', 3: 'the system drive' if system else 'a separate internal drive',
             4: 'a network drive', 5: 'an optical disc'}
    return f'{names.get(kind, "a drive")} {drive}'


def _linux_drive(path):
    mount = path
    while not os.path.ismount(mount) and mount.parent != mount:
        mount = mount.parent
    if mount == Path('/'):
        return ''
    device = ''
    with open('/proc/self/mounts', encoding='utf-8', errors='replace') as mounts:
        for line in mounts:
            fields = line.split()
            if len(fields) > 1 and Path(fields[1].replace('\\040', ' ')) == mount:
                device = fields[0]
    removable = False
    if device.startswith('/dev/'):
        block = Path('/sys/class/block') / Path(os.path.realpath(device)).name
        for candidate in (block / 'removable', block.resolve().parent / 'removable'):
            try:
                removable = candidate.read_text().strip() == '1'
                break
            except OSError:
                continue
    if removable:
        return f'a removable drive mounted at {mount}'
    if mount.is_relative_to(Path.home()) or str(mount).startswith(('/home', '/root')):
        return ''
    return f'a separate drive mounted at {mount}'


def drive_note(path):
    try:
        return _windows_drive(path) if sys.platform == 'win32' else _linux_drive(path)
    except (OSError, ValueError, AttributeError):
        log.debug('Drive facts unavailable for %s', path, exc_info=True)
        return ''


def shown(path):
    """The path as a person reads it: inside the home folder it starts with ~."""
    home = Path.home().resolve()
    if path == home:
        return '~'
    if path.is_relative_to(home):
        return '~/' + path.relative_to(home).as_posix()
    return str(path)


def describe_location(root, standard=None):
    """'~/Downloads (the user's Downloads folder)' or 'E:\\ (the top folder of a removable drive E:)'."""
    root = Path(root).resolve()
    standard = standard_folders() if standard is None else standard
    notes = []
    if root == Path.home().resolve():
        notes.append("the user's home folder")
    elif root in standard:
        notes.append(f"the user's {standard[root]} folder")
    drive = drive_note(root)
    if drive:
        top = root.parent == root or (sys.platform != 'win32' and os.path.ismount(root))
        notes.append(('the top folder of ' if top else 'on ') + drive)
    return shown(root) + (f' ({", ".join(notes)})' if notes else '')
