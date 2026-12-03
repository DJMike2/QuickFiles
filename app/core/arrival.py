"""Which new files in a watched folder are finished and may be filed."""
import fnmatch

from app.constants import (
    CONSERVATIVE_EXTENSIONS, EXECUTABLE_EXTENSIONS, PARTIAL_DOWNLOAD_EXTENSIONS, SHORTCUT_EXTENSIONS,
)

# A browser's temporary name for a file it is still writing.
_UNFINISHED = (*PARTIAL_DOWNLOAD_EXTENSIONS, ".tmp")


def is_ignored(name, patterns):
    """Skip download leftovers and the scan's own exclusion patterns."""
    lower = name.casefold()
    if lower.endswith(_UNFINISHED):
        return True
    return any(fnmatch.fnmatch(lower, pattern.casefold()) for pattern in patterns)


def can_move(path, *, shortcuts_movable, executables_movable):
    extension = path.suffix.lower()
    try:
        size = path.stat().st_size
    except OSError:
        return False
    if size <= 0:
        return False
    if extension in SHORTCUT_EXTENSIONS:
        return bool(shortcuts_movable)
    if extension in EXECUTABLE_EXTENSIONS:
        return bool(executables_movable)
    return extension not in CONSERVATIVE_EXTENSIONS


class ArrivalWatch:
    """Remembers what a watched folder held, so only files that arrive later are filed."""

    def __init__(self):
        self.seen = set()
        self.pending_sizes = {}

    def reset(self):
        self.pending_sizes.clear()

    def note_present(self, root):
        self.seen = {child.name for child in root.iterdir() if child.is_file()}

    def ready(self, root, patterns, *, shortcuts_movable, executables_movable):
        """(names of new files that may be filed now, whether any file is still being written).
        A file counts as finished once its size is the same on two checks."""
        waiting, ready = False, []
        try:
            children = [child for child in root.iterdir() if child.is_file()]
        except OSError:
            return ready, waiting
        for child in children:
            if child.name in self.seen or is_ignored(child.name, patterns):
                continue
            try:
                size = child.stat().st_size
            except OSError:
                continue
            if self.pending_sizes.get(child.name) != size:
                self.pending_sizes[child.name] = size
                waiting = True
                continue
            self.pending_sizes.pop(child.name, None)
            self.seen.add(child.name)
            if can_move(child, shortcuts_movable=shortcuts_movable, executables_movable=executables_movable):
                ready.append(child.name)
        return ready, waiting
