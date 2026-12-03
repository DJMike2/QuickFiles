"""Decide which folders a search enters: generated trees (builds, caches, packages) are skipped."""
from concurrent.futures import ThreadPoolExecutor
from contextvars import copy_context
import logging
from itertools import islice
import os
from pathlib import Path
import threading

from app.ai.llm_server import ContextTooLargeError
from app.ai.prompts import SEARCH_SCOPE_PROMPT, SEARCH_SCOPE_ROLES
from app.core.blocked_paths import checked_read_path
from app.core.file_kinds import kind_of
from app.core.file_state import identity
from app.core.cache import LocalCache, cache_key

log = logging.getLogger(__name__)


# How much of one folder the scope prompt sees.
ENTRY_LIMIT = 32
CHILD_LIMIT = 8
PREVIEWS = 3


def folder_evidence(path, cancelled, include=None):
    """(evidence, signature): the bounded layout of one folder for the search-scope prompt, with
    the first bytes of a few small text files, and a signature that changes when the folder does."""
    if path.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction()):
        raise ValueError('Folder became a link')

    def entries(directory, limit):
        with os.scandir(directory) as listing:
            return sorted(Path(entry.path) for entry in islice(listing, limit))

    names = entries(path, ENTRY_LIMIT + 1)
    truncated = len(names) > ENTRY_LIMIT
    names = names[:ENTRY_LIMIT]
    metadata = [('folder', *identity(path.stat()))]
    count = f'{len(names)} or more (sampled)' if truncated else str(len(names))
    lines = [f'Folder: {path.name}', f'Direct entries: {count}']
    previews = 0
    for entry in names:
        if cancelled():
            raise InterruptedError('Folder inspection stopped')
        info = entry.lstat()
        metadata.append((entry.name, *identity(info), info.st_mode))
        if entry.is_symlink() or (include is not None and not include(entry)):
            continue
        try:
            checked_read_path(path, entry.name)
        except ValueError:
            continue
        if entry.is_dir():
            children = [child for child in entries(entry, CHILD_LIMIT + 1) if include is None or include(child)]
            metadata.append((entry.name, [(child.name, *identity(child.lstat())) for child in children]))
            sampled = ' or more (sampled)' if len(children) > CHILD_LIMIT else ''
            lines.append(f'Directory {entry.name}/ ({len(children)}{sampled} children): ' + ', '.join(
                child.name + ('/' if child.is_dir() else '') for child in children[:CHILD_LIMIT]))
        elif entry.is_file():
            lines.append(f'File {entry.name} ({info.st_size} bytes); kind: {kind_of(entry.suffix.lower())}')
        else:
            continue
        if entry.is_file() and previews < PREVIEWS and 0 < info.st_size <= 4096:
            descriptor = os.open(entry, os.O_RDONLY | getattr(os, 'O_NOFOLLOW', 0) | getattr(os, 'O_BINARY', 0))
            with os.fdopen(descriptor, 'rb') as stream:
                data = stream.read(512)
            try:
                text = data.decode('utf-8')
            except UnicodeDecodeError:
                text = ''
            if text and all(char.isprintable() or char.isspace() for char in text):
                lines.append('Preview: ' + text)
                previews += 1
    evidence = '\n'.join(lines)[:3500]
    return evidence, cache_key(evidence, metadata)


class SearchScope:
    batch_size = 4
    max_calls = 8

    def __init__(self, runtime, cache_path, status, cancelled):
        self.runtime = runtime
        self.cache = LocalCache(cache_path)
        self.status = status
        self.cancelled = cancelled
        self.version = cache_key('search-scope-v1', SEARCH_SCOPE_PROMPT, runtime.model_cache_key)
        self.calls = self.cached = self.deferred = 0
        self._budget_lock = threading.Lock()

    def _check(self):
        if self.cancelled():
            raise InterruptedError('Search stopped')

    def allowed(self, paths, include):
        # The selected root is entered by the caller; only its descendants are classified.
        keep = dict.fromkeys(paths, True)
        pending = []
        for path in paths:
            self._check()
            try:
                evidence, signature = folder_evidence(path, self.cancelled, include)
                key = cache_key(self.version, str(path), signature)
                role = self.cache.get(key)
                if role in SEARCH_SCOPE_ROLES:
                    self.cached += 1
                    if role == 'generated' and folder_evidence(path, self.cancelled, include)[1] == signature:
                        keep[path] = False
                else:
                    pending.append((path, evidence, signature, key))
            except InterruptedError:
                raise
            except (OSError, ValueError, RuntimeError):
                log.warning('Search scope could not inspect %s; retaining folder', path, exc_info=True)
        # Do not queue model work beyond the remaining request budget.
        available = (self.max_calls - self.calls) * self.batch_size
        self.deferred += max(0, len(pending) - available)
        pending = pending[:available]
        slots = min(self.runtime.slots, 4)
        batches = [pending[offset:offset + self.batch_size] for offset in range(0, len(pending), self.batch_size)]
        if slots == 1 or len(batches) <= 1:
            for batch in batches:
                self._classify(batch, keep, include)
        else:
            with ThreadPoolExecutor(max_workers=min(slots, len(batches)), thread_name_prefix='search-scope') as pool:
                jobs = [pool.submit(copy_context().run, self._classify, batch, keep, include) for batch in batches]
                for job in jobs:
                    job.result()
        return [path for path in paths if keep[path]]

    def _classify(self, batch, keep, include):
        self._check()
        with self._budget_lock:
            if self.calls >= self.max_calls:
                self.deferred += len(batch)
                return  # An unclassified folder remains searchable.
            self.calls += 1
        self.status('Checking folder contents for search…')
        try:
            judgments = self.runtime.describe_search_folders([item[1] for item in batch],
                                                             self.status, self.cancelled)
        except InterruptedError:
            raise
        except ContextTooLargeError:
            if len(batch) > 1:
                middle = len(batch) // 2
                self._classify(batch[:middle], keep, include)
                self._classify(batch[middle:], keep, include)
            else:
                log.warning('Folder evidence exceeded search context; retaining %s', batch[0][0])
            return
        except (ValueError, RuntimeError):
            log.warning('Search scope classification failed; retaining folders', exc_info=True)
            return
        self._check()
        for (path, _, signature, key), value in zip(batch, judgments):
            try:
                if folder_evidence(path, self.cancelled, include)[1] != signature:
                    continue
                role = value['role']
                self.cache.put(key, role)
                keep[path] = role != 'generated'
            except InterruptedError:
                raise
            except (OSError, ValueError, RuntimeError):
                log.warning('Search folder changed during classification: %s', path, exc_info=True)
