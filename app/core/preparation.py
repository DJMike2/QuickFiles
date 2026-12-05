from dataclasses import asdict
import logging
from pathlib import Path
import shutil
import sys

from app.core.file_reading import ContentEvidence, extract_evidence
from app.constants import EXECUTABLE_EXTENSIONS, SEARCH_KINDS, SHORTCUT_EXTENSIONS
from app.core.blocked_paths import checked_path
from app.core.file_state import identity
from app.core.media_facts import media_facts
from app.core.cache import LocalCache, cache_key

log = logging.getLogger(__name__)
# Results that stay true while a file and the available readers are unchanged. A scanned PDF can
# take seconds to show that it has no text, so that answer is kept too; failed reads are not.
CACHED = {'content', 'archive_listing', 'no_text'}


class Preparation:
    def __init__(self, progress_cb=None, cancelled=None, *, cache_path=None, shortcuts_movable=False, executables_movable=False):
        self.progress = progress_cb or (lambda message: None)
        self.cancelled = cancelled or (lambda: False)
        self.cache = LocalCache(cache_path)
        self.shortcuts_movable = shortcuts_movable
        self.executables_movable = executables_movable
        self.held = {}
        # An installed PDF text tool can read what the bundled readers could not; it is part of the key.
        self.readers = bool(shutil.which('pdftotext'))
        self.cache_hits = 0

    def check(self):
        if self.cancelled():
            raise InterruptedError('Content preparation stopped')

    def read(self, root, entry):
        self.check()
        path = checked_path(root, entry.rel_path)
        before = identity(path.stat())
        if (not path.is_file() or Path(entry.abs_path).resolve() != path
                or before[2] != entry.size_bytes or abs(path.stat().st_mtime - entry.modified_ts) > .001):
            raise ValueError('File changed since inventory; scan again')
        key = cache_key('content-evidence-v4', str(root), entry.rel_path, before, self.readers)
        stored = self.cache.get(key)
        cached = isinstance(stored, dict) and stored.get('status') in CACHED and set(stored) == {'status', 'text'} and all(
            isinstance(value, str) for value in stored.values())
        if cached:
            evidence = ContentEvidence(**stored)
            self.cache_hits += 1
        else:
            evidence = extract_evidence(entry, cancelled=self.cancelled)
        self.check()
        checked_path(root, entry.rel_path)
        if identity(path.stat()) != before:
            raise ValueError('File changed during reading; scan again')
        if not cached and evidence.status in CACHED:
            self.cache.put(key, asdict(evidence))
        return evidence, before

    def prepare(self, inventory, only_files=None):
        root = Path(inventory.root)
        rows = []
        dumps = set(inventory.dumps)
        for entry in sorted(inventory.entries, key=lambda entry: entry.rel_path):
            self.check()
            # The loose files, and the files put aside in a dump; a kept folder's files stay.
            if ((entry.depth and entry.rel_path.rpartition('/')[0] not in dumps)
                    or (only_files is not None and entry.rel_path not in only_files)):
                continue
            try:
                path = checked_path(root, entry.rel_path)
                state = path.stat()
                permitted = ((self.shortcuts_movable and entry.extension in SHORTCUT_EXTENSIONS)
                             or (self.executables_movable and entry.extension in EXECUTABLE_EXTENSIONS))
                if (not state.st_size or entry.extension == '.desktop' or (entry.is_conservative and not permitted)
                        or (sys.platform != 'win32' and state.st_mode & 0o111 and not self.executables_movable)):
                    self.held[entry.rel_path] = 'File eligibility policy'
                    continue
                # A file that cannot be opened cannot be compared, verified or safely moved.
                try:
                    with path.open('rb'):
                        pass
                except OSError:
                    self.held[entry.rel_path] = 'File cannot be opened'
                    continue
                self.progress(f'Reading files… {len(rows)+1:,}')
                evidence, snapshot = self.read(root, entry)
                basis = evidence.status if evidence.status in {'content', 'archive_listing'} else 'filename'
                # A file without text that can be looked at is shown to the model as a picture.
                if basis == 'filename' and entry.extension in SEARCH_KINDS['image']:
                    basis = 'image'
                elif basis == 'filename' and entry.extension in SEARCH_KINDS['video']:
                    basis = 'video'
                elif entry.extension == '.pdf' and evidence.status == 'no_text':
                    basis = 'scan'
                rows.append({'id': len(rows) + 1, 'name': entry.filename, 'rel_path': entry.rel_path,
                             'size': state.st_size, 'modified': state.st_mtime, 'basis': basis,
                             'facts': media_facts(path, entry.extension),
                             'evidence': evidence.text if basis in {'content', 'archive_listing'} else '', 'source_identity': snapshot})
            except InterruptedError:
                raise
            except (OSError, ValueError) as error:
                log.warning('File could not be prepared: %s', entry.rel_path, exc_info=True)
                self.held[entry.rel_path] = str(error)
        log.info('Prepared files: eligible=%d held=%d evidence_cache_hits=%d', len(rows), len(self.held), self.cache_hits)
        return rows
