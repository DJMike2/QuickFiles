"""Exact duplicates among the items directly inside the selected folder.

Two files are duplicates when their bytes are equal (SHA-256); two folders when they hold the same
relative paths with equal bytes. Versions that differ by one byte are different items. Sizes and
folder layouts are compared first, so contents are only read for items that could be equal."""
from collections import defaultdict
import hashlib
import logging
import os
from pathlib import Path
import shutil

from app.core.file_state import file_hash

log = logging.getLogger(__name__)

# A folder with more entries than this is not compared: the first phase of a scan stays bounded
# however large a software tree or dataset is.
FOLDER_ENTRIES = 20000


def _walk(folder):
    """Sorted [(relative path, size or None for a folder)] below a folder, or None when it cannot be
    compared: too many entries, a link, a special file or an unreadable folder."""
    entries, pending = [], [folder]
    while pending:
        current = pending.pop()
        try:
            with os.scandir(current) as listing:
                for entry in listing:
                    relative = Path(entry.path).relative_to(folder).as_posix()
                    if entry.is_symlink() or len(entries) >= FOLDER_ENTRIES:
                        return None
                    if entry.is_dir(follow_symlinks=False):
                        entries.append((relative, None))
                        pending.append(entry.path)
                    elif entry.is_file(follow_symlinks=False):
                        entries.append((relative, entry.stat(follow_symlinks=False).st_size))
                    else:
                        return None
        except OSError:
            return None
    return sorted(entries, key=lambda entry: entry[0])


def shape(path):
    """What must match before contents are read: a file's size, a folder's paths and sizes.
    None for an item that is never a duplicate (empty, a link, not comparable)."""
    if path.is_symlink():
        return None
    if path.is_dir():
        entries = _walk(path)
        return ('folder', tuple(entries)) if entries else None
    size = path.stat().st_size
    return ('file', size) if size else None


def content_hash(path, cancelled=None):
    """SHA-256 of a file, or of a folder's relative paths and file hashes."""
    if not path.is_dir():
        return file_hash(path, cancelled)
    entries = _walk(path)
    if entries is None:
        raise ValueError(f'Folder cannot be compared: {path.name}')
    digest = hashlib.sha256()
    for relative, size in entries:
        digest.update(relative.encode('utf-8', 'surrogatepass') + b'\0')
        digest.update(b'folder\0' if size is None else file_hash(path / relative, cancelled).encode() + b'\0')
    return digest.hexdigest()


def find(paths, cancelled=None, hashed=content_hash):
    """{duplicate path: the path kept in its place} among the given files and folders. Of equal
    items the one with the shortest name is kept ("report.pdf" over "report (1).pdf").
    hashed: content_hash, or a caller's version of it that remembers unchanged files."""
    by_shape = defaultdict(list)
    for path in paths:
        try:
            found = shape(path)
        except OSError:
            continue
        if found:
            by_shape[found].append(path)
    duplicates = {}
    for alike in by_shape.values():
        if len(alike) < 2:
            continue
        by_content = defaultdict(list)
        for path in alike:
            try:
                by_content[hashed(path, cancelled)].append(path)
            except (OSError, ValueError):
                log.debug('Item could not be compared: %s', path, exc_info=True)
        for same in by_content.values():
            kept = min(same, key=lambda path: (len(path.name), path.name))
            duplicates.update({path: kept for path in same if path != kept})
    return duplicates


def move_to_trash(path):
    """Send a file or folder to the system Trash / Recycle Bin, where the user can restore it."""
    from PySide6.QtCore import QFile
    if not QFile.moveToTrash(str(path)) or path.exists():
        raise OSError(f'Could not move to the Trash: {path.name}')


def restore_copy(kept, original):
    """Undo of a trashed duplicate: its bytes are those of the kept item, so it is copied back."""
    if kept.is_dir():
        shutil.copytree(kept, original)
    else:
        shutil.copy2(kept, original)
