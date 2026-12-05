"""Which folders the organizer may enter, and proof at apply time that they have not changed."""
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from copy import deepcopy
import fnmatch
import logging
import os
from pathlib import Path
import stat
import sys
import time

from app.ai.prompts import FOLDER_ROLE_PROMPT
from app.core.blocked_paths import checked_read_path, resolve_safe, validate_root_selection
from app.core.file_state import identity
from app.core.inventory import ScanInventory
from app.core.location import describe_location, standard_folders
from app.core.naming import is_valid_filename
from app.core.cache import LocalCache, cache_key
from app.core.file_kinds import size_text
from app.core.scanner import Scanner
from app.logging_setup import log_stage

log = logging.getLogger(__name__)


def entry_state(info):
    # Directory contents have their own snapshot; moves change directory timestamps.
    return [info.st_mode, info.st_dev, info.st_ino] if stat.S_ISDIR(info.st_mode) else [info.st_mode, *identity(info)]


def directory_state(path):
    if path.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction()):
        raise ValueError('Folder became a link')
    info = path.stat()
    if not stat.S_ISDIR(info.st_mode):
        raise ValueError('Folder is no longer a directory')
    with os.scandir(path) as entries:
        contents = {entry.name: entry_state(entry.stat(follow_symlinks=False)) for entry in entries}
    return {'identity': entry_state(info), 'entries': contents}


def names_match(path, record):
    """directory_state(path) == record as far as it shows without reading every entry: the folder is
    the same directory and holds exactly the recorded names."""
    if path.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction()):
        raise ValueError('Folder became a link')
    info = path.stat()
    if not stat.S_ISDIR(info.st_mode) or entry_state(info) != record['identity']:
        return False
    names = os.listdir(path)
    return len(names) == len(record['entries']) and record['entries'].keys() >= set(names)


# While moves are applied, every entry of a folder is read again at least this often. In between,
# a move confirms the folder's names: reading every entry around every move made applying slower
# with each file the folder holds.
COMPLETE_CHECK_SECONDS = 2.0


class FolderAuthorization:
    def __init__(self, root, records):
        self.root = resolve_safe(Path(root))
        self.records = deepcopy(records)
        self._journal_current = False
        self._chains = {}
        self._moving = False
        self._read_at = {}

    def journal_state(self):
        """What undo needs from the records: which folders exist and that each is still the same
        directory. None while the journal already holds it (see journal_saved)."""
        if self._journal_current:
            return None
        return {key: {'identity': record['identity']} for key, record in self.records.items()}

    def journal_saved(self):
        """The journal now holds journal_state(); it is saved again once a folder is created or removed."""
        self._journal_current = True

    def begin_moves(self):
        """Apply has checked the whole plan against every folder and starts moving. Each file is
        still checked by itself right before its move; see COMPLETE_CHECK_SECONDS for its folders."""
        self._moving = True

    def _unchanged(self, folder, key, record):
        now = time.monotonic()
        if self._moving and now - self._read_at.get(key, float('-inf')) < COMPLETE_CHECK_SECONDS:
            unchanged = names_match(folder, record)
        else:
            unchanged = directory_state(folder) == record
            self._read_at[key] = now
        if not unchanged:
            # Read completely from here on, so every later move reports the change as well.
            self._moving = False
        return unchanged

    def key(self, path):
        return os.path.normcase(path.relative_to(self.root).as_posix()).replace('\\', '/')

    def _folders_above(self, path):
        """[(folder, key)] from the item's folder up to the selected folder, remembered per folder."""
        chain = self._chains.get(path.parent)
        if chain is None:
            if not path.is_relative_to(self.root):
                raise ValueError('Path leaves the selected folder')
            chain = self._chains[path.parent] = [(parent, self.key(parent)) for parent in path.parents
                                                 if parent.is_relative_to(self.root)]
        return chain

    def check(self, path, *, fresh=True, checked=None):
        for parent, key in self._folders_above(path):
            if not parent.exists():
                continue
            if checked is not None and key in checked:
                continue
            record = self.records.get(key)
            if record is None:
                raise ValueError('Folder was not authorized; scan again')
            if fresh:
                valid = self._unchanged(parent, key, record)
            else:
                valid = entry_state(parent.stat()) == record['identity']
            if not valid:
                raise ValueError('Folder changed since preview; scan again')
            if checked is not None:
                checked.add(key)

    def created(self, path):
        record = directory_state(path)
        if record['entries']:
            raise ValueError('New folder changed while applying')
        self.records[self.key(path)] = record
        self.records[self.key(path.parent)]['entries'][path.name] = record['identity']
        self._journal_current = False
        self.check(path / '__check__')

    def removed(self, source):
        """An item left the selected folder (a duplicate sent to the Trash)."""
        del self.records[self.key(source.parent)]['entries'][source.name]
        inside = self.key(source) + '/'
        self.records = {key: record for key, record in self.records.items()
                        if key != self.key(source) and not key.startswith(inside)}
        self._journal_current = False
        self.check(source)

    def moved(self, source, destination):
        del self.records[self.key(source.parent)]['entries'][source.name]
        self.records[self.key(destination.parent)]['entries'][destination.name] = entry_state(destination.stat())
        checked = set()
        self.check(source, checked=checked)
        self.check(destination, checked=checked)


def _extension(name):
    stem, dot, suffix = name.rpartition('.')
    return '.' + suffix.lower() if dot and stem and len(suffix) <= 10 else '(no extension)'


class _Totals:
    """Recursive counts within a bounded number of entries; truncated totals are shown with '+'."""
    def __init__(self):
        self.files = self.folders = self.size = self.depth = self.seen = 0
        self.types = Counter()
        self.truncated = False

    def add(self, other):
        self.files += other.files
        self.folders += other.folders
        self.size += other.size
        self.depth = max(self.depth, other.depth)
        self.types.update(other.types)
        self.truncated |= other.truncated

    def amount(self):
        more = '+' if self.truncated else ''
        text = f'{self.files:,}{more} file{"" if self.files == 1 else "s"}'
        if self.folders:
            text += f' in {self.folders:,}{more} folder{"" if self.folders == 1 else "s"}'
        return text


def _walk(path, budget, cancelled):
    totals = _Totals()
    stack = [(path, 1)]
    while stack:
        current, level = stack.pop()
        try:
            listing = os.scandir(current)
        except OSError:
            continue
        with listing:
            for entry in listing:
                if totals.seen >= budget:
                    totals.truncated = True
                    return totals
                totals.seen += 1
                if totals.seen % 2048 == 0 and cancelled():
                    raise InterruptedError('Folder inspection stopped')
                try:
                    if entry.is_symlink():
                        continue
                    if entry.is_dir(follow_symlinks=False):
                        totals.folders += 1
                        totals.depth = max(totals.depth, level)
                        stack.append((entry.path, level + 1))
                    elif entry.is_file(follow_symlinks=False):
                        totals.files += 1
                        totals.size += entry.stat(follow_symlinks=False).st_size
                        totals.types[_extension(entry.name)] += 1
                except OSError:
                    continue
    return totals


def _listing(path, cancelled, include=None, limit=24, budget=40000):
    """Direct entries (folders first, each with its recursive totals) and the folder's own totals."""
    with os.scandir(path) as listing:
        entries = sorted(listing, key=lambda entry: (not entry.is_dir(follow_symlinks=False), entry.name.casefold()))
    entries = [entry for entry in entries if include is None or include(Path(entry.path))]
    folders = [entry for entry in entries if entry.is_dir(follow_symlinks=False) and not entry.is_symlink()]
    # Each subfolder gets a fair share of one overall budget; folders past it count as '+'.
    share = max(2000, budget // max(1, len(folders)))
    remaining = budget
    totals, lines, metadata = _Totals(), [], []
    for index, entry in enumerate(entries):
        if cancelled():
            raise InterruptedError('Folder inspection stopped')
        info = entry.stat(follow_symlinks=False)
        metadata.append((entry.name, *identity(info), info.st_mode))
        if entry.is_symlink():
            line = f'{entry.name} (link)'
        elif entry in folders:
            inner = _walk(entry.path, min(share, remaining), cancelled) if remaining > 0 else _Totals()
            inner.truncated |= remaining <= 0
            remaining -= inner.seen
            totals.add(inner)
            totals.folders += 1
            totals.depth = max(totals.depth, inner.depth + 1)
            if inner.files or inner.folders:
                line = f'{entry.name}/ ({inner.amount()}, {size_text(inner.size)})'
            else:
                line = f'{entry.name}/ (not counted)' if inner.truncated else f'{entry.name}/ (empty)'
        else:
            totals.files += 1
            totals.size += info.st_size
            totals.types[_extension(entry.name)] += 1
            executable = ' executable' if sys.platform != 'win32' and info.st_mode & 0o111 else ''
            line = f'{entry.name} ({size_text(info.st_size)}{executable})'
        if index < limit:
            lines.append(line)
    if len(entries) > limit:
        lines.append(f'... and {len(entries) - limit} more')
    return entries, folders, totals, lines, metadata


def folder_evidence(path, cancelled, include=None, *, heading=None, location=''):
    """Plain-text layout facts for one folder and a signature of its direct entries.

    Recursive totals and file types show what a folder is as a whole (a dataset, an app, a
    person's documents) without reading any file contents."""
    if path.is_symlink() or (hasattr(path, 'is_junction') and path.is_junction()):
        raise ValueError('Folder became a link')
    entries, folders, totals, lines, metadata = _listing(path, cancelled, include)
    text = [heading or f'Folder: {path.name}']
    if location:
        text.append(f'Located in: {location}')
    if not entries:
        text.append('Total: empty')
    else:
        text.append(f'Total: {totals.amount()}, {size_text(totals.size)}'
                    + (f', up to {totals.depth} level{"" if totals.depth == 1 else "s"} deep' if totals.depth else ''))
        count = sum(totals.types.values())
        if count:
            text.append('File types: ' + ', '.join(
                f'{name} {number:,}' + (f' ({number * 100 // count}%)' if number * 10 >= count else '')
                for name, number in totals.types.most_common(6)))
        text.append(f'Contents ({len(entries)}):')
        text += ['  ' + line for line in lines]
        # A wrapper folder (one subfolder, little else) is judged by what it wraps.
        if len(folders) == 1 and len(entries) <= 3:
            try:
                inner_entries, _, _, inner_lines, inner_metadata = _listing(Path(folders[0].path), cancelled, include, limit=16)
            except OSError:
                # A subfolder that cannot be opened says nothing more; the folder is still judged.
                text.append(f'Contents of {folders[0].name}/: cannot be read')
            else:
                text.append(f'Contents of {folders[0].name}/ ({len(inner_entries)}):')
                text += ['  ' + line for line in inner_lines]
                metadata.append((folders[0].name, inner_metadata))
    evidence = '\n'.join(text)
    return evidence, cache_key(evidence, [('folder', *identity(path.stat()))] + metadata)


# One model judgment per folder, level by level from the top. A collection of thousands of
# subfolders (a photo library by day) must not turn a scan into hours, and the grouping step cannot
# show the model more destinations than this anyway; deeper folders past the limit stay unentered.
SURVEY_FOLDERS = 200


class FolderPolicy:
    """Decides which folders the organizer may enter: only collections a person keeps.

    Units (apps, projects, datasets, extracted downloads, backups, device folders) and
    uncertain folders are recorded as protected and never entered or offered as destinations.
    A collection is also judged for how it is kept: one that is a dump of unrelated files is
    recorded, so its files can be filed with the loose ones instead of staying put aside."""
    def __init__(self, runtime, progress_cb=None, cancelled=None, cache_path=None):
        self.runtime = runtime
        self.progress = progress_cb or (lambda message: None)
        self.cancelled = cancelled or (lambda: False)
        self.cache = LocalCache(cache_path)
        self.version = cache_key('folder-role-v4', FOLDER_ROLE_PROMPT, runtime.model_cache_key)

    def classify(self, path, include=None, *, heading=None, location=''):
        """(role, directory snapshot, short description, dump); role is unit, collection or
        uncertain, and dump says a collection holds unrelated files that were only put aside."""
        if self.cancelled():
            raise InterruptedError('Folder classification stopped')
        try:
            evidence, signature = folder_evidence(path, self.cancelled, include, heading=heading, location=location)
            before = directory_state(path)
            key = cache_key(self.version, signature)
            value = self.cache.get(key)
            cached = (isinstance(value, dict) and value.get('role') in {'unit', 'collection'}
                      and isinstance(value.get('what'), str) and value.get('kept') in {'sorted', 'dump'})
            if not cached:
                value = self.runtime.describe_folder(evidence, self.progress, self.cancelled)
                if folder_evidence(path, self.cancelled, include, heading=heading, location=location)[1] != signature:
                    raise ValueError('Folder changed during classification')
            if directory_state(path) != before:
                raise ValueError('Folder changed during classification')
            if not cached and value['role'] != 'uncertain':
                self.cache.put(key, value)
            dump = value['role'] == 'collection' and value['kept'] == 'dump'
            log.info('Folder role: %s -> %s%s (%s)', path.name, value['role'], ', a dump' if dump else '', value['what'])
            return value['role'], before, value['what'], dump
        except InterruptedError:
            raise
        except (OSError, ValueError, TypeError, KeyError, RuntimeError):
            log.warning('Folder could not be classified: %s', path, exc_info=True)
            return 'uncertain', None, '', False

    def scan(self, root, *, exclude_patterns=None, progress_cb=None):
        root = resolve_safe(Path(root))
        valid, reason = validate_root_selection(root)
        if not valid:
            raise ValueError(reason)
        patterns = exclude_patterns or []
        records, protected, allowed, notes, dumps = {}, [], [], {}, []
        standard = standard_folders()
        where = describe_location(root, standard)
        # The home folder and the standard folders are where a person keeps files by definition (an
        # operating system fact), whatever they hold; the model judges every other folder.
        personal = {Path.home().resolve(), *standard}

        def include(path):
            relative = path.relative_to(root).as_posix()
            # Hidden entries of the selected folder are never organized (see children), so they
            # are not evidence of what it holds: a home folder is not its .cache and .config.
            if path.parent == root and path.name.startswith('.'):
                return False
            if any(fnmatch.fnmatch(path.name, pattern) or fnmatch.fnmatch(relative, pattern) for pattern in patterns):
                return False
            try:
                checked_read_path(root, relative)
                return True
            except (OSError, ValueError):
                return False

        def children(parent):
            return [path for path in sorted(parent.iterdir()) if not path.name.startswith('.')
                    and is_valid_filename(path.name) and include(path) and path.is_dir()]

        def classify(path):
            if path in personal:
                return 'collection', directory_state(path), f"The user's {standard[path]} folder.", False
            relative = path.relative_to(root).as_posix()
            inside = where + ', which is being organized' if path.parent == root else \
                f'{path.parent.relative_to(root).as_posix()}/ in {where}'
            return self.classify(path, include, heading=f'Folder: {relative}', location=inside)

        self.progress('Checking folder structure…')
        with log_stage(log, 'Folder classification'):
            log.info('Location: %s', where)
            if root in personal:
                role, state = 'collection', directory_state(root)
            else:
                role, state, _, _ = self.classify(root, include, heading=f'Folder: {where}, selected for organizing')
            if role != 'collection':
                return ScanInventory(str(root), protected_directories=['.'])
            records['.'] = state
            pending = list(children(root))
            budget = SURVEY_FOLDERS
            with ThreadPoolExecutor(max_workers=self.runtime.slots) as pool:
                while pending:
                    if len(pending) > budget:
                        log.warning('Folder survey limit reached: %d folders left unentered', len(pending) - budget)
                        protected.extend(path.relative_to(root).as_posix() for path in pending[budget:])
                        pending = pending[:budget]
                    budget -= len(pending)
                    following = []
                    for path, (role, state, what, dump) in zip(pending, pool.map(classify, pending)):
                        relative = path.relative_to(root).as_posix()
                        notes[relative] = what
                        if role == 'collection':
                            records[os.path.normcase(relative).replace('\\', '/')] = state
                            allowed.append(relative)
                            if dump:
                                dumps.append(relative)
                            following.extend(children(path))
                        else:
                            protected.append(relative)
                    pending = following
        with log_stage(log, 'Native inventory'):
            inventory = Scanner(root, exclude_patterns=patterns, progress_cb=progress_cb,
                                cancelled=self.cancelled, filing_folders=allowed).scan()
        inventory.authorization = records
        inventory.folder_notes = notes
        inventory.dumps = dumps
        inventory.protected_directories = sorted(set(inventory.protected_directories + protected))
        log.info('Inventory: files=%d folders=%d protected=%d skipped=%d errors=%d', inventory.total_files,
                 len(inventory.directories), len(inventory.protected_directories), inventory.skipped_count, inventory.error_count)
        return inventory
