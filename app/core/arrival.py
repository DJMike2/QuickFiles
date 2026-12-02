"""Exclude unfinished downloads from the new-file watcher."""
import fnmatch

from app.constants import PARTIAL_DOWNLOAD_EXTENSIONS

# A browser's temporary name for a file it is still writing.
_UNFINISHED = (*PARTIAL_DOWNLOAD_EXTENSIONS, ".tmp")


def is_ignored(name, patterns):
    """Skip download leftovers and the scan's own exclusion patterns."""
    lower = name.casefold()
    if lower.endswith(_UNFINISHED):
        return True
    return any(fnmatch.fnmatch(lower, pattern.casefold()) for pattern in patterns)
