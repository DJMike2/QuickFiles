"""What the backend asks of the program it runs in: the Trash and the user's standard folders.

Both are operating-system services the window already has through Qt, so the window supplies them
(see provide) and the backend never loads a UI toolkit. Without a host, as in a plain script, the
Trash is unavailable and no standard folders are known."""
from pathlib import Path

# The standard folders the backend knows by name.
STANDARD_FOLDERS = ('Desktop', 'Documents', 'Downloads', 'Pictures', 'Music', 'Videos')

_trash = None
_standard_folder = None


def provide(*, trash, standard_folder):
    """trash(path) sends one file or folder to the system Trash and returns whether it did.
    standard_folder(name) returns the path of one of STANDARD_FOLDERS as text, '' when unknown."""
    global _trash, _standard_folder
    _trash, _standard_folder = trash, standard_folder


def move_to_trash(path):
    """True when the file or folder went to the system Trash / Recycle Bin."""
    return bool(_trash and _trash(str(path)))


def standard_folder(name):
    """The user's standard folder of that name as the operating system reports it, or None."""
    path = _standard_folder(name) if _standard_folder else ''
    return Path(path) if path else None
