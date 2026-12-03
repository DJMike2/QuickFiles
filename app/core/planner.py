"""Plan where the loose files of a selected folder belong. Nothing moves until the user applies.

1. Survey (FolderPolicy): each subfolder is judged a person's collection or a unit (an app, a
   project, a dataset, an extracted download...). Only collections are entered, and collections
   that hold files are the existing destinations.
2. Describe: one model call per loose file reads its name, type, size, date, the beginning of its
   text (or a picture of it: an image, or the first page of a PDF without text) and the names next to it, and answers what it is, the named things it is about and its
   general category. Exact duplicates are found first (see duplicates) and offered for the Trash
   instead of being described; answers are cached between scans.
3. Group (Grouping): the labels become folders.
4. Validate: paths, collisions and file and folder snapshots are checked before a preview."""
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
import logging
import os
from pathlib import Path, PurePosixPath
import re

from app.ai import media
from app.ai.llm_server import LLMServerError
from app.ai.prompts import FILE_PROMPT, ORGANIZER_PROMPTS
from app.core.plan import OrganizationPlan, PlanAction
from app.constants import SEARCH_KINDS
from app.core.blocked_paths import checked_path
from app.core.file_kinds import size_text, type_label
from app.core import duplicates
from app.core.file_state import identity
from app.core.folder_policy import FolderPolicy
from app.core import grouping
from app.core.grouping import Grouping, folder_name, label_key, series_of
from app.core.naming import is_valid_filename
from app.core.cache import LocalCache, cache_key
from app.core.preparation import Preparation
from app.core.validator import Validator
from app.logging_setup import log_stage

log = logging.getLogger(__name__)

# Titles, headings and identifying codes come first in a document; the beginning is enough to
# say what a file is and keeps each request small.
DESCRIBE_CHARS = 1500
# How a file without text is shown to the model, and the long side of that picture in pixels.
PICTURE = {'image': media.image_frame, 'scan': media.scanned_page, 'video': media.video_frames}
PICTURE_SIDE = {'image': 1024, 'scan': 1280, 'video': 1024}
# A file can be given a clearer name only when its contents were seen.
NAMEABLE = {'content', 'image', 'scan', 'video'}
# Types whose names are chosen by people. Code, configuration and data files are found by name.
NAMED_BY_PEOPLE = SEARCH_KINDS['image'] | SEARCH_KINDS['document'] | SEARCH_KINDS['spreadsheet'] | SEARCH_KINDS['presentation']
# Names on each side of a file in name order: series and families sit next to each other.
NEIGHBOURS = 2


class Planner:
    def __init__(self, runtime, progress_cb=None, cancelled=None, *, shortcuts_movable=False,
                 executables_movable=False, cache_path=None):
        self.runtime = runtime
        self.progress = progress_cb or (lambda message: None)
        self.cancelled = cancelled or (lambda: False)
        self.shortcuts_movable = shortcuts_movable
        self.executables_movable = executables_movable
        self.cache_path = Path(cache_path) if cache_path else None

    def check(self):
        if self.cancelled():
            raise InterruptedError('Planning stopped')

    def _cache_outside(self, root):
        # A cache inside the selected folder would itself be scanned and organized.
        if self.cache_path and self.cache_path.resolve().is_relative_to(root):
            self.cache_path = None

    def scan(self, root, *, exclude_patterns=None, progress_cb=None, only_files=None, existing_only=False):
        if not self.runtime or not self.runtime.available:
            raise LLMServerError('Local AI is required. Install the AI engine and model using Setup AI.')
        root = Path(root).resolve()
        self._cache_outside(root)
        inventory = FolderPolicy(self.runtime, self.progress, self.cancelled, self.cache_path).scan(
            root, exclude_patterns=exclude_patterns, progress_cb=progress_cb)
        return inventory, self.plan(inventory, only_files=only_files, existing_only=existing_only)

    @staticmethod
    def _existing(inventory):
        """The collections a file may be moved into: their paths, file names and survey description.
        One that only holds subfolders so far (Photos/ with a folder per trip) is a destination too."""
        names = defaultdict(list)
        for entry in inventory.entries:
            if entry.depth:
                names[str(PurePosixPath(entry.rel_path).parent)].append(entry.filename)
        return [{'path': path, 'names': sorted(names[path], key=str.casefold),
                 'about': inventory.folder_notes.get(path, '')}
                for path in inventory.directories
                if os.path.normcase(path).replace('\\', '/') in inventory.authorization and path not in inventory.dumps]

    def _content_hash(self, path, cancelled):
        """duplicates.content_hash, remembered for an unchanged file: two large equal files are
        read once, not on every scan. Apply always compares the contents again."""
        if path.is_dir():
            return duplicates.content_hash(path, cancelled)
        cache = LocalCache(self.cache_path)
        key = cache_key('content-hash-v1', str(path), identity(path.stat()))
        stored = cache.get(key)
        if not isinstance(stored, str):
            stored = duplicates.content_hash(path, cancelled)
            cache.put(key, stored)
        return stored

    def _copies(self, root, files):
        """{file id: id of the identical file kept in its place}, among the files directly inside
        the selected folder: only those can be offered for the Trash."""
        by_path = {checked_path(root, row['rel_path']): row['id'] for row in files if '/' not in row['rel_path']}
        return {by_path[copy]: by_path[kept]
                for copy, kept in duplicates.find(by_path, self.cancelled, self._content_hash).items()}

    def _trash(self, root, inventory, files, copies):
        """Trash actions for the exact duplicates directly inside the selected folder: loose files,
        and whole subfolders whatever they hold. A program or project folder is never opened or
        changed inside; it can only go as a whole when another folder equals it byte for byte."""
        rows = {row['id']: row for row in files}
        actions = [PlanAction('trash', rows[copy]['rel_path'], rows[kept]['rel_path'], category='',
                              source_identity=rows[copy]['source_identity'],
                              reason=f"Exact copy of {rows[kept]['name']}")
                   for copy, kept in copies.items()]
        folders = [root / name for name in inventory.directories + inventory.protected_directories
                   if name != '.' and '/' not in name]
        actions += [PlanAction('trash', copy.name, kept.name, category='', reason=f'Exact copy of the folder {kept.name}')
                    for copy, kept in sorted(duplicates.find(folders, self.cancelled).items())]
        return actions

    @staticmethod
    def _request(row, nearby, series=''):
        modified = datetime.fromtimestamp(row['modified']).strftime('%Y-%m-%d')
        lines = [f"File: {row['name']}", f"Type: {type_label(row['name'])}, {size_text(row['size'])}, modified {modified}"]
        if row.get('facts'):
            lines.append(f"Details: {row['facts']}")
        if row['basis'] == 'content':
            cut = ' (beginning only)' if len(row['evidence']) > DESCRIBE_CHARS else ''
            lines.append(f"Text{cut}:\n{row['evidence'][:DESCRIBE_CHARS]}")
        elif row['basis'] == 'archive_listing':
            lines.append('Archive contents (names only, not opened):\n' + row['evidence'][:DESCRIBE_CHARS])
        elif row['basis'] == 'image':
            lines.append('Contents: the attached picture is this file.')
        elif row['basis'] == 'scan':
            lines.append('Contents: no text layer; the attached picture is its first page.')
        elif row['basis'] == 'video':
            lines.append('Contents: the attached picture shows four moments of this video.')
        else:
            lines.append('Contents: not readable; only the name and type are known.')
        if series:
            lines.append(series)
        elif nearby:
            lines.append('Nearby files: ' + ' | '.join(nearby))
        return '\n'.join(lines)

    @staticmethod
    def _supported(row, answer):
        """The answer with distinct things only, and the proposed name as a file name ('' for none).
        A file known only by its name (and the tags it carries) can be about nothing they do not
        say; a thing from elsewhere (a nearby file's name) is dropped. For the same reason only a file whose text or
        picture was seen can be given a better name, and that name must say something the old one
        does not."""
        things, seen = [], set()
        # The camera that took a picture is a fact about the file, not what the file is about.
        camera = label_key(re.search(r'camera: ([^,]*)', row.get('facts', '') + ',').group(1)) if 'camera: ' in row.get('facts', '') else ''
        for thing in answer['things']:
            key = label_key(thing)
            if camera and (key in camera or camera in key):
                continue
            if key and key not in seen and (row['basis'] != 'filename' or key in label_key(row['name'] + row.get('facts', ''))):
                seen.add(key)
                things.append(thing)
        return {'what': answer['what'], 'things': things, 'category': answer['category'],
                'name_new': Planner._clear_name(row, answer)}

    @staticmethod
    def _clear_name(row, answer):
        """The proposed name as a file name when the file's own name says nothing about it, else ''.

        A name says something when one of its words (three letters or more, or a number of two
        digits or more) occurs in what the file was found to be: "lab3 writeup" names a lab,
        "5038", "IMG_0412" and "t" name nothing. Only a file whose text or picture was seen, and
        whose name is for people rather than programs (a document or a picture), gets a new one."""
        stem, extension = os.path.splitext(row['name'])
        name = folder_name(answer['name'])
        if name.casefold().endswith(extension.casefold()):
            name = name[:len(name) - len(extension)].rstrip(' .')
        if (row['basis'] not in NAMEABLE or extension.lower() not in NAMED_BY_PEOPLE or not name
                or label_key(name) == label_key(stem) or not is_valid_filename(name + extension)):
            return ''
        found = label_key(' '.join([answer['what'], *answer['things'], name]))
        words = re.findall(r'[^\W\d_]{3,}|\d{2,}', stem.casefold())
        return '' if any(word in found for word in words) else name + extension

    @staticmethod
    def _names(root, files, placed):
        """{file id: the name it will have}: its own, or the clearer one proposed for it. Where that
        name is already used in the folder the file ends up in, it is numbered ("Receipt 2.jpg")."""
        # A file that is not moved stays in its own folder (a dump's file is renamed there).
        folder = {row['id']: placed.get(row['id'], (row['rel_path'].rpartition('/')[0],))[0] for row in files}
        names = {row['id']: row['name'] for row in files if not row['name_new']}
        used = {(folder[identifier], name.casefold()) for identifier, name in names.items()}
        for row in files:
            if row['id'] in names:
                continue
            stem, extension = os.path.splitext(row['name_new'])
            name, number = row['name_new'], 1
            while (folder[row['id']], name.casefold()) in used or (root / folder[row['id']] / name).exists():
                number += 1
                name = f'{stem} {number}{extension}'
            used.add((folder[row['id']], name.casefold()))
            names[row['id']] = name
        return names

    def _describe(self, root, files, copies):
        """Adds what, things and category to every file row (empty when the model gave no usable answer)."""
        # Names next to a file in its own folder, in name order.
        beside = defaultdict(list)
        for row in files:
            beside[row['rel_path'].rpartition('/')[0]].append(row['name'])
        for names in beside.values():
            names.sort(key=str.casefold)
        # A numbered series says more about a file than the two names next to it.
        series = {row['id']: f"One of a series of {len(members)} files named {members[0]['name']} to {members[-1]['name']}"
                  for members in series_of(files) for row in members}
        cache = LocalCache(self.cache_path)
        pending = []
        for row in files:
            row.update(what='', things=[], category='', name_new='')
            if row['id'] in copies:
                continue
            order = beside[row['rel_path'].rpartition('/')[0]]
            index = order.index(row['name'])
            nearby = order[max(0, index - NEIGHBOURS):index] + order[index + 1:index + 1 + NEIGHBOURS]
            request = self._request(row, nearby, series.get(row['id'], ''))
            # A picture is not in the request text; the file's identity stands for it in the key.
            shown = [row['source_identity'], PICTURE_SIDE[row['basis']]] if row['basis'] in PICTURE_SIDE else None
            key = cache_key('file-description-v3', FILE_PROMPT, self.runtime.model_cache_key, request, shown)
            stored = cache.get(key)
            if (isinstance(stored, dict) and set(stored) == {'what', 'things', 'category', 'name'} and stored['what']
                    and isinstance(stored['what'], str) and isinstance(stored['category'], str)
                    and isinstance(stored['name'], str)
                    and isinstance(stored['things'], list) and all(isinstance(thing, str) for thing in stored['things'])):
                row.update(self._supported(row, stored))
            else:
                pending.append((row, request, key, nearby))
        if pending:
            self.progress('Reading what each file is…')

        def describe(item):
            row, request, key, nearby = item
            picture = None
            if row['basis'] in PICTURE_SIDE:
                picture = PICTURE[row['basis']](checked_path(root, row['rel_path']), PICTURE_SIDE[row['basis']])
                if picture is None:
                    # It cannot be decoded after all: described from its name, and not kept.
                    row['basis'] = 'filename'
                    request, key = self._request(row, nearby, series.get(row['id'], '')), None
            try:
                value = self.runtime.describe_file(request, self.progress, self.cancelled, picture=picture)
            except LLMServerError:
                log.warning('File description failed; the file stays: %s', row['rel_path'], exc_info=True)
                return
            row.update(self._supported(row, value))
            if key:
                cache.put(key, value)
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            list(pool.map(describe, pending))
        by_id = {row['id']: row for row in files}
        for identifier, original in copies.items():
            by_id[identifier].update({field: by_id[original][field] for field in ('what', 'things', 'category')})  # a copy keeps its own name
        log.info('File descriptions: files=%d described=%d cached=%d copies=%d', len(files), len(pending),
                 len(files) - len(pending) - len(copies), len(copies))

    def _group(self, root, files, existing, existing_only):
        """{file id: (folder, reason)}; an unchanged folder reuses its last grouping.

        Grouping depends only on these inputs, so an exact match of all of them (the folder, every
        file's description, the existing folders, the prompts, the model and the grouping code
        version) gives the same answer the model would give again."""
        cache = LocalCache(self.cache_path)
        facts = sorted([row['rel_path'], row['basis'], row['what'], row['things'], row['category']] for row in files)
        key = cache_key(grouping.VERSION, ORGANIZER_PROMPTS, self.runtime.model_cache_key, str(root), facts,
                        existing, existing_only)
        ids = {row['rel_path']: row['id'] for row in files}
        stored = cache.get(key)
        if isinstance(stored, dict) and all(name in ids and isinstance(value, list) and len(value) == 2
                                            and all(isinstance(text, str) for text in value)
                                            for name, value in stored.items()):
            log.info('Grouping reused for an unchanged folder: files=%d', len(files))
            return {ids[name]: tuple(value) for name, value in stored.items()}
        group = Grouping(self.runtime, root, existing, allow_new=not existing_only,
                         progress_cb=self.progress, cancelled=self.cancelled)
        placed = group.place(files)
        names = {row['id']: row['rel_path'] for row in files}
        # A run in which model calls failed (the engine was busy or still starting) is shown but
        # not remembered: the next scan asks again instead of repeating a thinner result.
        if not group.failures:
            cache.put(key, {names[identifier]: list(value) for identifier, value in placed.items()})
        return placed

    def plan(self, inventory, *, only_files=None, existing_only=False):
        self.check()
        root = Path(inventory.root)
        self._cache_outside(root)
        plan = OrganizationPlan(str(root), authorization=inventory.authorization)
        if not inventory.authorization:
            if inventory.entries:
                raise ValueError('Folder authorization is missing; collect the inventory with Planner.scan')
            plan.excluded_count = inventory.total_files
            return plan
        preparation = Preparation(self.progress, self.cancelled, cache_path=self.cache_path,
                                  shortcuts_movable=self.shortcuts_movable, executables_movable=self.executables_movable)
        with log_stage(log, 'Content preparation'):
            files = preparation.prepare(inventory, only_files)
        existing = self._existing(inventory)
        with log_stage(log, 'Duplicates'):
            copies = self._copies(root, files)
            if not existing_only:
                # A full scan ends in a preview, so the extra copies are offered for the Trash and
                # leave the plan here: the model never sees them. A watched arrival is applied
                # without a preview; there a copy is only described once and filed with its twin.
                plan.actions = self._trash(root, inventory, files, copies)
                gone = {action.src_rel for action in plan.actions}
                files = [row for row in files if row['rel_path'] not in gone]
                existing = [folder for folder in existing if folder['path'].split('/')[0] not in gone]
                copies = {}
                log.info('Duplicates: %d offered for the Trash', len(gone))
        if files and (existing or not existing_only):
            with log_stage(log, 'File descriptions'):
                self._describe(root, files, copies)
            with log_stage(log, 'Grouping'):
                placed = self._group(root, files, existing, existing_only)
            # A watched arrival is applied without a preview, so it keeps its name.
            names = {row['id']: row['name'] for row in files} if existing_only else self._names(root, files, placed)
            for row in files:
                folder, why = placed.get(row['id'], ('', ''))
                log.info('File %s -> %s (things: %s; category: %s)', row['rel_path'], folder or 'stays',
                         ' | '.join(row['things']) or '-', row['category'] or '-')
                name = names[row['id']]
                renamed = f"\nRenamed from {row['name']}: that name said nothing about the file." if name != row['name'] else ''
                if folder:
                    plan.actions.append(PlanAction('move', row['rel_path'], f"{folder}/{name}", category=folder,
                                                   source_identity=row['source_identity'],
                                                   reason=f"{row['what']}\nWhy here: {why}{renamed}"))
                elif renamed:
                    plan.actions.append(PlanAction('rename', row['rel_path'], row['rel_path'].rpartition('/')[0] + '/' + name
                                                   if '/' in row['rel_path'] else name, category='',
                                                   source_identity=row['source_identity'],
                                                   reason=row['what'] + renamed))
        self.check()
        report = Validator(root, shortcuts_movable=self.shortcuts_movable,
                           executables_movable=self.executables_movable).validate_plan(plan)
        # A rejected move can leave a new folder with a single file; that folder is not made.
        counts = Counter(action.category for action in report.valid_actions if action.type == 'move')
        existing_paths = {folder['path'] for folder in existing}
        plan.actions = [action for action in report.valid_actions
                        if action.type != 'move' or action.category in existing_paths or counts[action.category] >= 2]
        plan.warnings = report.warnings
        plan.excluded_count = inventory.total_files - len(plan.actions)
        log.info('Preview ready: moves=%d held=%d warnings=%d', len(plan.actions), plan.excluded_count, len(plan.warnings))
        return plan
