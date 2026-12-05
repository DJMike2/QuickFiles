"""Folders from per-file facts, decided by short, focused model judgments.

Each file arrives with three short model facts (see Planner): what it is, the named things it is
about (most specific first) and its general category. Grouping turns them into folders:
0. Where folders are already kept, each loose file is first offered to them with all of them in
   view, and an isolated check confirms the pick: the location's own arrangement comes before any
   new folder. An existing folder that holds one kind of media and is named for the kind a loose
   file is (Screenshots, Wallpapers, Music) is then offered that file too.
1. Each file's first named thing is its label. A label is judged on its own against the whole
   label list, so spellings, codes and titles of one thing get one folder, while owners, dates and
   bare file names get none. Labels that share a word are then compared in pairs (another
   spelling, a short form, a part): a "same" answer joins them unless another pair across the two
   groups was judged different. A label filed under another label's folder must pass the same
   isolated same-thing check.
2. A file whose first thing made no folder joins the folder of another thing it names, when it
   names the things of exactly one folder and an isolated check confirms it.
   Then the numbered series (a camera's pictures, a recorder's clips, a scanner's pages) are kept
   together: when most of a series already has one folder the rest joins it, and otherwise the
   members without a folder get one for the series, named from its facts and a few of its files.
3. Readable files still without a folder: the model proposes sets that serve one purpose (a trip,
   an apartment, a job), with all of them in view; each member is confirmed on its own.
4. The categories of the files still without a folder are judged and paired like the named labels.
5. Duplicate planned folders become one. Candidates are the pairs the model proposes with every
   folder in view (each naming the other) and the pairs whose names share a word; two folders for
   named things join only when an isolated check finds them to be the same thing, two category
   folders only when it finds the same kind of file. A planned folder proposed for an existing
   one joins it file by file, as a new subfolder when that folder keeps its files in subfolders.
   A named thing's folder never dissolves into a general category.
6. Each remaining file may join a listed folder. A file whose own category is the one most of a
   folder's files have goes there; otherwise the model proposes a folder with all of them in view
   and an isolated check confirms it. A readable file may join a planned folder for the same
   course or project even when it does not name it; a move into an existing folder, or of a file
   known only by its name, gets the strict check.
7. A category folder that ended up holding several kinds of file gets a name that fits them all.
8. The planned folders are arranged the way the location already works. Files bound for a folder
   that keeps its files in subfolders get a new subfolder when they are one more thing of that
   kind (a new unit beside the units); a new folder for a named thing that is one more of an
   existing folder's subfolders goes inside it (a new client inside Clients); and batches of one
   kind of media whose names share a word get one parent (two years of photos inside Photos).
   The first two are proposed with everything in view and confirmed on their own.
A new folder needs at least two files. Every move into an existing folder is confirmed per file,
because existing folders are the user's own and a wrong addition there is the costliest mistake;
a file confirmed for an existing folder goes into the subfolder of it that fits, when one does."""
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
import logging
import os
import re

from app.constants import SEARCH_KINDS
from app.core.file_reading import compact
from app.ai.llm_server import LLMServerError
from app.core.naming import is_valid_filename

log = logging.getLogger(__name__)

# A listing is the shared prefix of every judgment request in its batch. This bound keeps it near
# 3,000 tokens, so several concurrent requests still fit the shared model context together.
LISTING_CHARS = 9000
# The share of a listing that the existing folders may take.
EXISTING_CHARS = LISTING_CHARS // 3
EXAMPLE_WHAT = 70
# A word shared by more labels than this says little about any two of them (a year, "the"), so it
# does not make them candidates for a same-thing comparison.
COMMON_WORD_LABELS = 8
# Part of the cache key of a finished grouping (Planner): change it whenever this module's decisions
# change, so an unchanged folder never reuses a result the current code would not produce.
VERSION = 'grouping-v13'
# Files that one device or program numbered: this many names that differ only in their digits.
SERIES_MIN = 4
SERIES_SHOWN = 6


def label_key(text):
    """Spelling-insensitive key: case, spacing and punctuation never distinguish two labels."""
    return re.sub(r'[\W_]+', '', compact(text).casefold())


def folder_name(text):
    """A model's folder answer as one valid folder name, or '' when it cannot be one."""
    name = ' '.join(text.split()).strip(' .')
    return name if name and is_valid_filename(name) else ''


def series_key(row):
    """What the files of one numbered series share: their folder, their type and their name with
    every number left out (DSC_0412.JPG and DSC_0413.JPG; two clips named by date and time)."""
    stem, extension = os.path.splitext(row['name'])
    pattern = re.sub(r'\d+', '#', stem).casefold()
    return (row['rel_path'].rpartition('/')[0], extension.casefold(), pattern) if '#' in pattern else None


def series_of(rows):
    """[member rows in name order] for every series among the rows."""
    groups = defaultdict(list)
    for row in rows:
        if series_key(row):
            groups[series_key(row)].append(row)
    return [sorted(members, key=lambda row: row['name'].casefold()) for members in groups.values() if len(members) >= SERIES_MIN]


def series_facts(members):
    """One line of facts about a series: how many files, their names' range, when and with what."""
    lines = [f"Series: {len(members)} files named {members[0]['name']} to {members[-1]['name']}"]
    taken = sorted(match.group(1) for row in members for match in [re.search(r'taken (\d{4}-\d{2}-\d{2})', row.get('facts', ''))] if match)
    cameras = Counter(match.group(1) for row in members for match in [re.search(r'camera: ([^,]+)', row.get('facts', ''))] if match)
    if len(taken) * 2 > len(members):
        lines.append(f'Taken {taken[0]} to {taken[-1]}' if taken[0] != taken[-1] else f'Taken {taken[0]}')
    if cameras and cameras.most_common(1)[0][1] * 2 > len(members):
        lines.append(f'Camera: {cameras.most_common(1)[0][0]}')
    return '\n'.join(lines)


MEDIA = ('image', 'video', 'audio')


def media_kind(name):
    """'image', 'video' or 'audio' for a picture, a video or a sound file; '' for any other file."""
    extension = os.path.splitext(name)[1].lower()
    return next((kind for kind in MEDIA if extension in SEARCH_KINDS[kind]), '')


def file_kinds(names):
    """'4 .mp4, 1 .png': what kinds of file a folder holds, the most common first."""
    kinds = Counter(os.path.splitext(name)[1].lower() or 'no extension' for name in names)
    return ', '.join(f'{count} {kind}' for kind, count in kinds.most_common(4))


def file_text(row):
    """One file as a judgment sees it: its name, what it is and the named things found in it."""
    names = f"\nNames in it: {'; '.join(row['things'])}" if row['things'] else ''
    return f"File: {row['name']}\nWhat it is: {row['what']}{names}"


class Grouping:
    def __init__(self, runtime, root, existing, *, allow_new=True, progress_cb=None, cancelled=None):
        """existing: [{'path', 'names', 'about'}] for the collections that already hold files."""
        self.runtime = runtime
        self.progress = progress_cb or (lambda message: None)
        self.cancelled = cancelled or (lambda: False)
        self.allow_new = allow_new
        self.root_key = label_key(root.name)
        self.existing = {folder['path']: folder for folder in sorted(existing, key=lambda folder: folder['path'].casefold())}
        self.brief = False  # existing folders are listed by path only
        self._bound_existing()
        # An existing folder is named by its path, or by its own name when no other folder shares it.
        leaves = Counter(label_key(path.rsplit('/', 1)[-1]) for path in self.existing)
        self.existing_keys = {label_key(path.rsplit('/', 1)[-1]): path for path in self.existing
                              if leaves[label_key(path.rsplit('/', 1)[-1])] == 1}
        self.existing_keys.update({label_key(path): path for path in self.existing})
        # Root names a new folder cannot take: files, and folders that are not collections to file into.
        self.taken = {os.path.normcase(name) for name in os.listdir(root)} - {
            os.path.normcase(path) for path in self.existing}
        self.placed = {}  # file id -> (folder path, reason)
        self.new = {}  # label key -> planned new folder name
        self.categories = set()  # planned new folders that hold a general kind of file
        self.purposes = set()  # planned new folders found by purpose, without the existing folders in view
        self.things = {}  # label key -> the folder its named thing got
        self.failures = 0  # model calls without a usable answer
        self.different = set()  # {folder key, folder key} of labels compared and found different
        self.series_folders = set()  # planned new folders that hold one numbered series
        self._media = {}  # existing folder -> the one kind of media it holds, or ''

    def _failed(self, message, *args, **kwargs):
        """A model call that gave no usable answer: the step goes on without it, and the planner
        does not keep the result of a run that had any (see Planner._group)."""
        self.failures += 1
        log.warning(message, *args, **kwargs)

    def _bound_existing(self):
        """Every judgment lists the existing folders, so their lines must leave room for the rest:
        paths only when the full lines are too long, and only the shallowest folders when even the
        paths are. A folder that is not listed is not a destination."""
        def size():
            return sum(len(self._existing_line(path)) + 1 for path in self.existing)
        if size() <= EXISTING_CHARS:
            return
        self.brief = True
        if size() <= EXISTING_CHARS:
            return
        kept, used = [], 0
        for path in sorted(self.existing, key=lambda path: (path.count('/'), path.casefold())):
            used += len(path) + 3
            if used > EXISTING_CHARS:
                break
            kept.append(path)
        log.warning('Existing folders offered as destinations: %d of %d', len(kept), len(self.existing))
        self.existing = {path: self.existing[path] for path in sorted(kept, key=str.casefold)}

    def place(self, rows):
        """{file id: (folder path, reason)} for the files that have a supported folder."""
        rows = [row for row in rows if row.get('what')]
        if not rows or not (self.allow_new or self.existing):
            return {}
        self.progress('Grouping related files…')
        self._existing_first(rows)
        self._claim_kinds([row for row in rows if row['id'] not in self.placed])
        rows_named = [row for row in rows if row['id'] not in self.placed]
        named = self._labels(lambda row: row['things'][0] if row['things'] else '', rows_named)
        verdicts = self._judge(self.runtime.judge_named, 'Labels (id. label - files; examples):', named)
        verdicts = self._unify(named, self._confirm_cross(named, verdicts), 'thing', self.runtime.same_thing)
        self._assign(named, verdicts, 'thing', 'It belongs to {}')
        self._join_named(rows)
        self._series(rows)
        self._discover([row for row in rows if row['id'] not in self.placed and row['basis'] != 'filename'])
        categories = self._labels(lambda row: row['category'], [row for row in rows if row['id'] not in self.placed])
        verdicts = self._judge(self.runtime.judge_category, 'Categories (id. category - files; examples):', categories,
                               describe=False)
        verdicts = self._unify(categories, verdicts, 'useful', self.runtime.check_join)
        self._assign(categories, verdicts, 'useful', 'Same kind of file: {}')
        self._merge_folders(rows)
        self._place_leftovers(rows)
        # With most files filed, the few that are left are looked at together once more: a shared
        # purpose is easier to see among ten files than among a hundred.
        self._discover([row for row in rows if row['id'] not in self.placed and row['basis'] != 'filename'])
        self._name_mixed(rows)
        if self.allow_new:
            self._arrange(rows)
        return self.placed

    @staticmethod
    def _labels(label, rows):
        """[(most common spelling, member rows)] per distinct label, in alphabetical order."""
        groups = defaultdict(list)
        for row in rows:
            if label_key(label(row)):
                groups[label_key(label(row))].append(row)
        labels = [(Counter(map(label, members)).most_common(1)[0][0], members) for members in groups.values()]
        return sorted(labels, key=lambda item: item[0].casefold())

    def _existing_line(self, path):
        if self.brief:
            return f'- {path}'
        folder = self.existing[path]
        about = f": {folder['about']}" if folder['about'] else ''
        if not folder['names']:
            # The survey's note on a folder that only keeps subfolders describes what is in them
            # (Photos: "photos of a trip to Japan"); its subfolders say what it is for.
            inner = self._inner(path)
            return f"- {path} (no files of its own; subfolders: {', '.join(inner[:6])})" if inner else f'- {path} (no files of its own){about}'
        return f"- {path} ({len(folder['names'])} files; e.g. {', '.join(folder['names'][:3])}){about}"

    def _chunks(self, heading, labels, describe):
        """[(listing, label indices)]: label lines split so each listing stays within LISTING_CHARS.
        describe: the first example carries what the file is. A named thing is judged by it; a kind
        of file is judged by the file names, which a description of one file would only blur."""
        lead = ['Existing folders:', *map(self._existing_line, self.existing)] if self.existing else ['Existing folders: none']
        lead.append(heading)
        entries = []
        for label, members in labels:
            examples = '; '.join(f"{row['name']} ({row['what'][:EXAMPLE_WHAT]})" if describe and n == 0 else row['name']
                                 for n, row in enumerate(members[:3]))
            entries.append(f'{label} - {len(members)} file{"" if len(members) == 1 else "s"}; e.g. {examples}')
        base = len('\n'.join(lead))
        chunks, current, size = [], [], base
        for index, entry in enumerate(entries):
            if current and size + len(entry) + 6 > LISTING_CHARS:
                chunks.append(current)
                current, size = [], base
            current.append(index)
            size += len(entry) + 6
        if current:
            chunks.append(current)
        return [('\n'.join(lead + [f'{n}. {entries[i]}' for n, i in enumerate(chunk, 1)]), chunk) for chunk in chunks]

    def _judge(self, method, heading, labels, *, describe=True):
        """One verdict per label, or None. A label of a single file is judged only when a word of
        it occurs in another label or an existing folder (or the reverse): alone it makes no
        folder, and with nothing in common it is not another form of anything listed."""
        names = [label for label, _ in labels] + list(self.existing)
        keys, words = [label_key(name) for name in names], [self._words(name) for name in names]

        def related(index):
            return any(other != index and (any(word in keys[other] for word in words[index])
                                           or any(word in keys[index] for word in words[other]))
                       for other in range(len(names)))
        verdicts = [None] * len(labels)
        for listing, indices in self._chunks(heading, labels, describe):
            def ask(position):
                label, members = labels[indices[position]]
                if len(members) < 2 and not related(indices[position]):
                    return None
                try:
                    return method(listing, position + 1, label, self.progress, self.cancelled)
                except LLMServerError:
                    self._failed('Label judgment failed; its files go to the next step: %s', label, exc_info=True)
                    return None
            with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
                for position, verdict in enumerate(pool.map(ask, range(len(indices)))):
                    verdicts[indices[position]] = verdict
        return verdicts

    @staticmethod
    def _words(text):
        return set(re.findall(r'[^\W_]{3,}', compact(text).casefold()))

    @staticmethod
    def _label_text(label, members):
        examples = '\n'.join(f"  - {row['name']}: {row['what']}" for row in members[:2])
        return f'"{label}" ({len(members)} file{"" if len(members) == 1 else "s"}), for example:\n{examples}'

    def _unify(self, labels, verdicts, wanted, same):
        """Verdicts whose folder is shared by every label judged the same: two names of one thing
        (same: same_thing) or two words for one kind of file (same: check_join)."""
        things = [index for index, verdict in enumerate(verdicts) if verdict and verdict['kind'] == wanted
                  and label_key(verdict['folder'])]
        words = {index: self._words(labels[index][0] + ' ' + verdicts[index]['folder']) for index in things}
        spread = Counter(word for index in things for word in words[index])
        pairs = sorted({(first, second) for first in things for second in things if first < second and any(
            spread[word] <= COMMON_WORD_LABELS for word in words[first] & words[second])
            and label_key(verdicts[first]['folder']) != label_key(verdicts[second]['folder'])})
        if not pairs:
            return verdicts

        def ask(pair):
            first, second = pair
            try:
                return same(self._label_text(*labels[first]), self._label_text(*labels[second]), self.progress, self.cancelled)
            except LLMServerError:
                self._failed('Label comparison failed: %s / %s', labels[first][0], labels[second][0], exc_info=True)
                return None
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            answers = dict(zip(pairs, pool.map(ask, pairs)))
        self.different.update(frozenset(label_key(verdicts[index]['folder']) for index in pair)
                              for pair, answer in answers.items() if answer is False)
        group = {index: {index} for index in things}
        for (first, second), answer in answers.items():
            if not answer or group[first] is group[second]:
                continue
            # A pair judged different across the two groups vetoes joining them.
            if any(answers.get((min(left, right), max(left, right))) is False
                   for left in group[first] for right in group[second]):
                continue
            joined = group[first] | group[second]
            for index in joined:
                group[index] = joined
        verdicts = list(verdicts)
        for members in {id(joined): joined for joined in group.values()}.values():
            if len(members) < 2:
                continue
            # The folder answer most files share; the shortest form when tied.
            weight = Counter()
            for index in members:
                weight[verdicts[index]['folder']] += len(labels[index][1])
            folder = min(weight, key=lambda name: (-weight[name], len(name), name))
            log.info('Same thing: %s -> %s', ', '.join(sorted(labels[index][0] for index in members)), folder)
            for index in members:
                verdicts[index] = {**verdicts[index], 'folder': folder}
        return verdicts

    def _confirm_cross(self, labels, verdicts):
        """A label the judge filed under another label's folder (not a short form of its own words)
        claims to be that thing; an isolated same-thing check must confirm the claim."""
        owners = defaultdict(list)  # folder key -> labels whose answer names their own words
        cross = []
        for index, verdict in enumerate(verdicts):
            if not verdict or verdict['kind'] != 'thing' or not label_key(verdict['folder']):
                continue
            own = set(re.findall(r'[^\W_]+', compact(labels[index][0]).casefold()))
            # Its own words in any order, or its own letters with other spacing ("CMPSC497_x" -> "CMPSC 497").
            if (set(re.findall(r'[^\W_]+', compact(verdict['folder']).casefold())) <= own
                    or label_key(verdict['folder']) in label_key(labels[index][0])):
                owners[label_key(verdict['folder'])].append(index)
            else:
                cross.append(index)
        checks = [(index, max(owners[label_key(verdicts[index]['folder'])], key=lambda other: len(labels[other][1])))
                  for index in cross if owners.get(label_key(verdicts[index]['folder']))]

        def ask(check):
            index, other = check
            try:
                return self.runtime.same_thing(self._label_text(*labels[index]), self._label_text(*labels[other]),
                                               self.progress, self.cancelled)
            except LLMServerError:
                self._failed('Label check failed: %s', labels[index][0], exc_info=True)
                return False
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            answers = list(pool.map(ask, checks))
        verdicts = list(verdicts)
        for (index, other), same in zip(checks, answers):
            if not same:
                log.info('Label not confirmed as %s: %s', verdicts[index]['folder'], labels[index][0])
                verdicts[index] = {**verdicts[index], 'kind': 'none', 'folder': ''}
        return verdicts

    def _discover(self, rows):
        """New folders for readable files that serve one purpose but share no named thing."""
        if len(rows) < 2 or not self.allow_new:
            return
        for chunk in self._discovery_chunks(rows):
            listing = 'Files:\n' + '\n'.join(f"{n}. {row['name']}: {row['what']}" for n, row in enumerate(chunk, 1))
            try:
                groups = self.runtime.discover_groups(listing, len(chunk), self.progress, self.cancelled)
            except LLMServerError:
                self._failed('Purpose grouping failed for %d files', len(chunk), exc_info=True)
                continue
            for group in groups:
                members = [chunk[number - 1] for number in group['members'] if chunk[number - 1]['id'] not in self.placed]
                # The model coins this name and tends to copy the file names' style; a folder name is plain words.
                path = self._resolve(group['folder'].replace('_', ' '))
                if len(members) < 2 or not path:
                    continue
                if path in self.existing:
                    self._confirm(path, [(row, 'Same purpose as the folder') for row in members])
                    continue
                # Each member must fit the set formed by the others, judged on its own. With two or
                # more other files to compare against, the proposed name is left out: it is the
                # claim being checked, and a broad name ("household bills") would make any file
                # look like it fits. A pair keeps it; one other file alone does not show a purpose.
                shown = path if len(members) == 2 else None
                with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
                    fits = list(pool.map(lambda row: self._check(shown, [other for other in members if other is not row], row), members))
                kept = [row for row, ok in zip(members, fits) if ok]
                key = label_key(path)
                if len(kept) >= 2 or (kept and key in self.new):
                    if key not in self.new:
                        self.purposes.add(path)
                    self.new.setdefault(key, path)
                    log.info('Purpose folder: %s (%d of %d files)', path, len(kept), len(members))
                    self.placed.update({row['id']: (self.new[key], f'Same purpose: {group["folder"]}') for row in kept})

    @staticmethod
    def _discovery_chunks(rows):
        chunks, current, size = [], [], 0
        for row in sorted(rows, key=lambda row: row['name'].casefold()):
            line = len(row['name']) + len(row['what']) + 8
            if current and size + line > LISTING_CHARS:
                chunks.append(current)
                current, size = [], 0
            current.append(row)
            size += line
        return chunks + ([current] if current else [])

    def _resolve(self, answer, *, new=True):
        """The existing folder path or planned folder name an answer refers to, a new folder name
        when new folders may be made, or None."""
        key = label_key(answer)
        if not key or key == self.root_key:
            return None  # empty, or the selected folder itself: the files are already there
        if key in self.existing_keys:
            return self.existing_keys[key]
        if key in self.new:
            return self.new[key]
        name = folder_name(answer)
        if not new or not self.allow_new or not name or os.path.normcase(name) in self.taken:
            return None
        return name

    def _assign(self, labels, verdicts, wanted, reason):
        groups, spelling, labels_of = defaultdict(list), defaultdict(Counter), defaultdict(list)
        for (label, members), verdict in zip(labels, verdicts):
            if not verdict or verdict['kind'] != wanted:
                continue
            path = self._resolve(verdict['folder'])
            if path:
                key = path if path in self.existing else label_key(path)
                spelling[key][path] += len(members)
                labels_of[key].append(label)
                groups[key] += [(row, reason.format(label)) for row in members]
        for key, members in groups.items():
            path = spelling[key].most_common(1)[0][0]
            if path in self.existing:
                self._confirm(path, members)
            elif len(members) >= 2 or key in self.new:
                if key not in self.new and wanted != 'thing':
                    self.categories.add(path)
                self.new.setdefault(key, path)
                self.placed.update({row['id']: (self.new[key], why) for row, why in members})
            else:
                continue
            if wanted == 'thing':
                folder = self.new.get(key, path)
                self.things.update({label_key(label): folder for label in [*labels_of[key], folder.rsplit('/', 1)[-1]]})

    def _join_named(self, rows):
        """A file's first named thing may be its own (an invoice's vendor) while a later one is the
        thing other files are filed under. Each folder for a named thing is known by the labels
        filed under it and by every thing at least two of its files name. A file that names the
        things of exactly one folder joins it when an isolated check confirms it; a file that
        names several folders' things (a timesheet listing two jobs) is about none of them."""
        planned = self._planned(rows)
        folders = defaultdict(set)  # thing key -> folders known by it
        for key, path in self.things.items():
            folders[key].add(path)
        for path in set(self.things.values()) & set(planned):
            shared = Counter(key for row in planned[path] for key in {label_key(thing) for thing in row['things']})
            for key, count in shared.items():
                if count >= 2:
                    folders[key].add(path)
        candidates = []
        for row in rows:
            # The first thing was the file's own label: where that led was decided in step 1.
            named = [thing for position, thing in enumerate(row['things']) if label_key(thing) in folders
                     and (position or label_key(thing) not in self.things)]
            found = set().union(*(folders[label_key(thing)] for thing in named))
            if row['id'] not in self.placed and len(found) == 1:
                candidates.append((row, named[0], found.pop()))

        def confirmed(candidate):
            row, _, path = candidate
            return self._check(path, planned.get(path, []), row, strict=path in self.existing or row['basis'] == 'filename')
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            for (row, thing, path), ok in zip(candidates, pool.map(confirmed, candidates)):
                if ok:
                    self.placed[row['id']] = (self._narrow(path, row), f'It belongs to {thing}')

    def _existing_first(self, rows):
        """Where folders are already kept, each loose file is first offered to them with all of
        them in view, and an isolated check confirms the pick. A file's own subject can otherwise
        pull it past the folder a person keeps for exactly that kind of file (a class's grade
        export goes to the class, not to the folder of grade exports)."""
        if not self.existing:
            return
        folders = sorted(self.existing, key=str.casefold)
        listing = '\n'.join(['Folders:', *(self._existing_line(path) for path in folders)])
        if len(listing) > LISTING_CHARS:
            listing = '\n'.join(['Folders:', *(f'- {path}' for path in folders)])

        def place(row):
            try:
                path = self._resolve(self.runtime.place_file(listing, file_text(row), self.progress, self.cancelled), new=False)
            except LLMServerError:
                self._failed('Placement proposal failed: %s', row['rel_path'], exc_info=True)
                return None
            return self._narrow(path, row) if path in self.existing and self._check(path, [], row) else None
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            homes = list(pool.map(place, rows))
        for row, path in zip(rows, homes):
            if path:
                self.placed[row['id']] = (path, f'Fits the folder {path}')
        log.info('Existing folders first: %d of %d files joined one', sum(bool(path) for path in homes), len(rows))

    @staticmethod
    def _kind_words(text):
        """The words of a kind of file, singular or plural alike: 'Game screenshots' -> {game, screenshot}."""
        return {word[:-1] if word.endswith('s') and len(word) > 3 else word for word in re.findall(r'[^\W_]{3,}', compact(text).casefold())}

    def _claim_kinds(self, rows):
        """Existing folders that hold one kind of media take the loose files whose own category is
        what the folder is named for, each confirmed on its own: a game's screenshot goes to
        Screenshots, where screenshots are kept, before its game's name can pull it elsewhere."""
        homes = [(path, self._only_media(path), self._kind_words(path.rpartition('/')[2])) for path in self.existing if self._only_media(path)]
        offers = []
        for row in rows:
            kind, words = media_kind(row['name']), self._kind_words(row['category'])
            found = [path for path, media, name in homes if media == kind and name and name <= words]
            if len(found) == 1:
                offers.append((row, found[0]))
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            fits = list(pool.map(lambda offer: self._check(offer[1], [], offer[0]), offers))
        for (row, path), ok in zip(offers, fits):
            if ok:
                self.placed[row['id']] = (self._narrow(path, row), f'Same kind of file as the folder {path}')
        if offers:
            log.info('Kind folders: %d of %d offered files joined', sum(fits), len(offers))

    def _series(self, rows):
        """Keeps each numbered series together. A camera's pictures or a recorder's clips are one
        batch whatever each of them shows, so they are not spread over folders by subject: the
        members without a folder join the one most of the series has, or get one for the series."""
        batches = series_of(rows)
        # A new folder made only of series members, with less than most of every series it draws
        # from, splits batches by what single pictures show (the sunflowers of two cameras): its
        # files count as not filed, and each returns to its own batch below.
        batch_of = {row['id']: index for index, members in enumerate(batches) for row in members}
        holds = defaultdict(list)
        for identifier, (folder, _) in self.placed.items():
            holds[folder].append(identifier)
        for folder, identifiers in holds.items():
            if folder in self.existing or not all(identifier in batch_of for identifier in identifiers):
                continue
            share = Counter(batch_of[identifier] for identifier in identifiers)
            if all(count * 2 <= len(batches[index]) for index, count in share.items()):
                for identifier in identifiers:
                    del self.placed[identifier]
                self.new = {key: name for key, name in self.new.items() if name != folder}
                self.things = {key: name for key, name in self.things.items() if name != folder}
                log.info('Series kept whole: %d files are not split off into %s', len(identifiers), folder)
        for members in batches:
            rest = [row for row in members if row['id'] not in self.placed]
            if not rest:
                continue
            homes = Counter(self.placed[row['id']][0] for row in members if row['id'] in self.placed)
            home, count = homes.most_common(1)[0] if homes else ('', 0)
            if count * 2 > len(members):
                why = f'Part of the same series as the {count} files in {home}'
                if home in self.existing:
                    self._confirm(home, [(row, why) for row in rest])
                else:
                    self.placed.update({row['id']: (home, why) for row in rest})
                log.info('Series joined: %s (%d of %d files) -> %s', members[0]['name'], len(rest), len(members), home)
                continue
            if len(rest) < SERIES_MIN or not self.allow_new:
                continue
            step = max(1, len(rest) // SERIES_SHOWN)
            shown = '\n'.join(f"- {row['name']}: {row['what']}" for row in rest[::step][:SERIES_SHOWN])
            try:
                name = self.runtime.name_series(f'{series_facts(members)}\nSome of them:\n{shown}', self.progress, self.cancelled)
            except LLMServerError:
                self._failed('Series naming failed: %s', members[0]['name'], exc_info=True)
                continue
            path = self._resolve(name.replace('_', ' '))
            if not path:
                continue
            why = f'One series of {len(members)} files: {name}'
            if path in self.existing:
                self._confirm(path, [(row, why) for row in rest])
            else:
                key = label_key(path)
                if key not in self.new:
                    self.series_folders.add(path)
                self.new.setdefault(key, path)
                self.placed.update({row['id']: (self.new[key], why) for row in rest})
            log.info('Series folder: %s (%d of %d files) -> %s', members[0]['name'], len(rest), len(members), path)

    def _inner(self, path):
        """The names of the existing folders directly inside an existing folder."""
        return sorted((folder.rpartition('/')[2] for folder in self.existing if folder.rpartition('/')[0] == path), key=str.casefold)

    def _folder_text(self, path, members, kinds=False):
        """A folder as a judgment sees it. kinds: also say which kinds of file a planned folder
        holds, for the judgments about where the folder itself goes; a check of one file against
        a planned folder is not told, so a resume is not kept from two cover letters by its type."""
        if path in self.existing:
            folder = self.existing[path]
            inner = self._inner(path)
            if not folder['names'] and inner:
                return f'Existing folder "{path}" (no files of its own; it keeps the subfolders: {", ".join(inner[:8])})'
            about = f"\nAbout: {folder['about']}" if folder['about'] else ''
            examples = f"\nFor example: {', '.join(folder['names'][:3])}" if folder['names'] else ''
            # What kinds of file it holds: three names cannot show that a folder is all videos.
            types = f"\nIts files: {file_kinds(folder['names'])}" if folder['names'] else ''
            return f'Existing folder "{path}" ({len(folder["names"])} files){about}{types}{examples}'
        examples = '\n'.join(f"  - {row['name']}: {row['what']}" for row in members[:3])
        title = f'Folder "{path}"' if path else 'A folder not named yet'
        count = f'{len(members)} file{"" if len(members) == 1 else "s"}'
        lines = [f'{title} ({count}: {file_kinds(row["name"] for row in members)})' if kinds else f'{title} ({count})']
        # A set proposed for a shared purpose has no name yet and shares no named thing: a name two
        # of its files happen to share (one employer among several applications) would mislead.
        known = self._known_by(members) if path else ''
        if known:
            lines.append(f'Names in its files: {known}')
        # What most of its files are, in their own category words: three examples cannot show it.
        kind, count = Counter(row['category'] for row in members).most_common(1)[0] if members else ('', 0)
        if kind and count * 2 > len(members) and count > 1:
            lines.append(f'Most of its files are: {kind}')
        return '\n'.join([*lines, 'For example:', examples])

    def _only_media(self, path):
        """The one kind of media ('image', 'video', 'audio') that an existing folder holds, with
        everything inside it, when it holds at least two files and nothing else: Clips with its
        folders of clips, Screenshots, Music. '' for every other folder."""
        if path not in self._media:
            names = [name for folder, facts in self.existing.items() if folder == path or folder.startswith(path + '/')
                     for name in facts['names']]
            kinds = {media_kind(name) for name in names}
            self._media[path] = kinds.pop() if len(names) >= 2 and len(kinds) == 1 else ''
        return self._media[path]

    def _check(self, path, members, row, *, strict=True):
        # A fact, not a judgment: a folder of videos is not where a picture or a document goes,
        # whatever they are about (a game's screenshot does not join that game's clips).
        # A new folder planned inside an existing one follows what that one holds.
        home = path if path in self.existing else (path or '').rpartition('/')[0]
        if home in self.existing and self._only_media(home) and media_kind(row['name']) != self._only_media(home):
            return False
        try:
            return self.runtime.check_fit(self._folder_text(path, members), file_text(row), self.progress,
                                          self.cancelled, strict=strict)
        except LLMServerError:
            self._failed('Folder check failed; the file stays: %s', row['rel_path'], exc_info=True)
            return False

    def _confirm(self, path, members):
        """Moves [(row, reason)] into an existing folder where an isolated check confirms each file;
        returns the rest."""
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            fits = list(pool.map(lambda item: self._check(path, [], item[0]), members))
        for (row, why), ok in zip(members, fits):
            if ok:
                self.placed[row['id']] = (self._narrow(path, row), why)
        return [(row, why) for (row, why), ok in zip(members, fits) if not ok]

    def _narrow(self, path, row):
        """The existing folder inside `path` that the file belongs in, when there is one: a 2025
        tax form goes to Taxes/2025, not next to it in Taxes. The model picks among the subfolders
        with all of them in view, so a file is not put in the first one that seems close (a
        genetics worksheet in the cells unit), and an isolated check confirms the pick."""
        inner = [folder for folder in self.existing if folder.startswith(path + '/') and '/' not in folder[len(path) + 1:]]
        if path not in self.existing or not inner:
            return path
        choice = inner[0]
        if len(inner) > 1:
            listing = 'Folders:\n' + '\n'.join(self._existing_line(folder) for folder in inner)
            try:
                choice = self._resolve(self.runtime.place_file(listing, file_text(row), self.progress, self.cancelled), new=False)
            except LLMServerError:
                self._failed('Subfolder choice failed; the file goes to %s: %s', path, row['rel_path'], exc_info=True)
                return path
        if choice in inner and self._check(choice, [], row):
            return self._narrow(choice, row)
        return path

    def _planned(self, rows):
        planned = defaultdict(list)
        for row in rows:
            if row['id'] in self.placed and self.placed[row['id']][0] not in self.existing:
                planned[self.placed[row['id']][0]].append(row)
        return planned

    def _folder_listing(self, planned):
        """Every existing and planned folder with examples; names alone when that is too long."""
        folders = sorted(set(self.existing) | set(planned), key=str.casefold)
        lines = [self._existing_line(path) if path in self.existing else
                 f'- {path} ({len(planned[path])} files): ' + '; '.join(
                     f"{row['name']} ({row['what'][:60]})" for row in planned[path][:2])
                 + (f'; names in its files: {self._known_by(planned[path])}' if self._known_by(planned[path]) else '')
                 for path in folders]
        listing = '\n'.join(['Folders:', *lines])
        if len(listing) > LISTING_CHARS:
            listing = '\n'.join(['Folders:', *(f'- {path}' for path in folders)])
        return folders, listing

    def _merge_folders(self, rows):
        planned = self._planned(rows)
        folders, listing = self._folder_listing(planned)
        if len(folders) < 2 or not planned:
            return

        def propose(name):
            try:
                target = self._resolve(self.runtime.propose_merge(listing, name, self.progress, self.cancelled), new=False)
            except LLMServerError:
                self._failed('Folder merge proposal failed: %s', name, exc_info=True)
                return None
            return target if target in folders and target != name else None
        names = sorted(planned, key=str.casefold)
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            targets = dict(zip(names, pool.map(propose, names)))
        # The model proposes a target for each planned folder with every folder in view. Two
        # planned folders are a candidate pair only when each names the other (Photos, Images): a
        # one-sided proposal is the model's habit of always picking something. Existing folders
        # cannot propose, so a proposal to join one is enough; its files are confirmed one by one
        # (Specifications next to Specs, Kyoto next to Photos/Japan 2025).
        pairs = set()
        for name, target in targets.items():
            if target in self.existing:
                pairs.add((name, target))
            elif target and targets.get(target) == name:
                pairs.add(tuple(sorted((name, target), key=lambda folder: (len(planned[folder]), folder))))
        # Two planned folders whose names share a word may also be one thing under two names
        # (Chelan Lake, Lake Chelan Trip): a candidate pair unless their labels were already
        # compared and found different. Every pair gets one isolated check below.
        words = {name: self._words(name) for name in names}
        spread = Counter(word for found in words.values() for word in found)
        for first in names:
            for second in names:
                shared = words[first] & words[second]
                if first < second and any(spread[word] <= COMMON_WORD_LABELS for word in shared) \
                        and frozenset((label_key(first), label_key(second))) not in self.different:
                    pairs.add(tuple(sorted((first, second), key=lambda folder: (len(planned[folder]), folder))))
        pairs = sorted(pairs)

        def joins(pair):
            # Merging unifies duplicates; it never lets one folder absorb another. Two category
            # folders must hold the same kind of file, two folders for things must name the same
            # thing, and folders of different kinds stay apart.
            source, target = pair
            if target in self.existing:
                return True  # its files are confirmed one by one below
            if source in self.series_folders or target in self.series_folders:
                return False  # one device's batch stays its own folder (see _batch_parents)
            categories = (source in self.categories, target in self.categories)
            if categories[0] != categories[1]:
                return False
            check = self.runtime.same_thing if source in set(self.things.values()) else self.runtime.check_join
            try:
                return check(self._folder_text(source, planned[source]), self._folder_text(target, planned[target]),
                             self.progress, self.cancelled)
            except LLMServerError:
                self._failed('Folder merge check failed: %s -> %s', source, target, exc_info=True)
                return False
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            accepted = [pair for pair, ok in zip(pairs, pool.map(joins, pairs)) if ok]
        moved = set()
        for source, target in sorted(accepted, key=lambda pair: len(planned[pair[0]])):
            if source in moved or target in moved or source not in planned:
                continue
            members = [(row, self.placed.pop(row['id'])[1]) for row in planned.pop(source)]
            if target in self.existing:
                rest = self._confirm(target, members)
                # An existing folder that keeps its files in subfolders (School/PHYS 211) gets
                # this one as a new subfolder; otherwise the files join it directly.
                if any(path.startswith(target + '/') for path in self.existing) and len(members) - len(rest) >= 2:
                    inside = f'{target}/{source}'
                    self.placed.update({row['id']: (inside, why) for row, why in members
                                        if self.placed.get(row['id'], ('',))[0] == target})
                    self.new.update({key: inside for key, name in self.new.items() if name == source})
                    self.new[label_key(inside)] = inside
                    target = inside
            else:
                rest = []
                self.placed.update({row['id']: (target, why) for row, why in members})
            kept = len(members) - len(rest)
            planned[target] = planned.get(target, []) + [row for row, _ in members if self.placed.get(row['id'], ('',))[0] == target]
            if len(rest) >= 2:
                self.placed.update({row['id']: (source, why) for row, why in rest})
                planned[source] = [row for row, _ in rest]
            else:
                moved.add(source)
                self.new = {key: target if name == source else name for key, name in self.new.items()}
            log.info('Folder merge: %s -> %s (%d of %d files)', source, target, kept, len(members))

    @staticmethod
    def _known_by(members):
        """The things at least two of a planned folder's files name, most common first: what the
        folder is about beyond its name (a course code's title, a project's client)."""
        spelling = defaultdict(Counter)
        for row in members:
            for thing in row['things']:
                spelling[label_key(thing)][thing] += 1
        shared = sorted((-sum(count.values()), key) for key, count in spelling.items() if sum(count.values()) >= 2)
        return ', '.join(spelling[key].most_common(1)[0][0] for _, key in shared[:4])

    def _name_mixed(self, rows):
        """A folder named after one kind of file may have gained other kinds since (two cover
        letters, then a resume and a tracker): it gets a name that fits all of its files."""
        planned = self._planned(rows)
        def mixed_kinds(members):
            # No single category covers most of the files, so the name of one of them misleads.
            return Counter(label_key(row['category']) for row in members).most_common(1)[0][1] * 2 <= len(members)
        mixed = [path for path in sorted(self.categories & set(planned)) if mixed_kinds(planned[path])]

        def ask(path):
            files = '\n'.join(f"- {row['name']}: {row['what']}" for row in planned[path][:8])
            try:
                name = self.runtime.name_folder(f'Folder "{path}" ({len(planned[path])} files):\n{files}',
                                                self.progress, self.cancelled)
                return self._resolve(name.replace('_', ' '))  # plain words, as for a purpose folder
            except LLMServerError:
                self._failed('Folder naming failed: %s', path, exc_info=True)
                return None
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            names = dict(zip(mixed, pool.map(ask, mixed)))
        for path, name in names.items():
            # Only a name that is new here: not another folder's, planned or existing.
            if name and name not in planned and name not in self.existing and label_key(name) != label_key(path):
                log.info('Folder renamed: %s -> %s', path, name)
                planned[name] = planned[path]
                self.placed.update({row['id']: (name, self.placed[row['id']][1]) for row in planned[path]})

    def _subfolders(self):
        """{existing folder: its existing subfolders' names} for the folders that keep subfolders."""
        inside = defaultdict(list)
        for path in self.existing:
            if '/' in path:
                inside[path.rpartition('/')[0]].append(path.rpartition('/')[2])
        return {parent: sorted(names, key=str.casefold) for parent, names in inside.items() if parent in self.existing}

    def _subfolder_line(self, parent, names, limit):
        """'Valorant (4 .mp4); Apex Legends (3 .mp4)': the subfolders with the kinds of file each holds."""
        return '; '.join(f"{name} ({file_kinds(self.existing[f'{parent}/{name}']['names']) or 'only folders'})" for name in names[:limit])

    def _parent_text(self, parent, names):
        folder = self.existing.get(parent, {})
        about = f"\nAbout: {folder['about']}" if folder.get('about') else ''
        own = f" and {len(folder['names'])} files of its own" if folder.get('names') else ''
        return f'Folder "{parent}" keeps these subfolders{own}: {self._subfolder_line(parent, names, 12)}{about}'

    def _rename_folder(self, old, new, rows):
        """Every file planned for the new folder `old` goes to `new` instead."""
        for row in rows:
            if self.placed.get(row['id'], ('',))[0] == old:
                self.placed[row['id']] = (new, self.placed[row['id']][1])
        self.new = {key: new if name == old else name for key, name in self.new.items()}
        self.new[label_key(new)] = new
        for kinds in (self.categories, self.purposes):
            if old in kinds:
                kinds.discard(old)
                kinds.add(new)
        self.things = {key: new if name == old else name for key, name in self.things.items()}

    def _arrange(self, rows):
        self._into_subfolders(rows)
        self._beside_siblings(rows)
        self._batch_parents(rows)

    def _into_subfolders(self, rows):
        """Files bound directly for an existing folder that keeps subfolders: when they are one
        more thing of the subfolders' kind (the next unit, year, client) they get a new subfolder
        named like those, instead of lying loose beside them."""
        kept = self._subfolders()
        direct = defaultdict(list)
        for row in rows:
            folder = self.placed.get(row['id'], ('',))[0]
            if folder in kept:
                direct[folder].append(row)
        for parent, members in sorted(direct.items()):
            if len(members) < 2:
                continue
            files = '\n'.join(f"- {row['name']}: {row['what']}" for row in members[:12])
            try:
                name = folder_name(self.runtime.name_subfolder(self._parent_text(parent, kept[parent]), files, self.progress, self.cancelled))
            except LLMServerError:
                self._failed('Subfolder proposal failed: %s', parent, exc_info=True)
                continue
            path = f'{parent}/{name}'
            if not name or path in self.existing or label_key(name) in {label_key(other) for other in kept[parent]}:
                continue
            # Each file must fit the new subfolder formed by the others, judged on its own.
            with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
                fits = list(pool.map(lambda row: self._check(path, [other for other in members if other is not row], row, strict=False), members))
            chosen = [row for row, ok in zip(members, fits) if ok]
            if len(chosen) >= 2:
                self.new[label_key(path)] = path
                self.placed.update({row['id']: (path, self.placed[row['id']][1]) for row in chosen})
                log.info('New subfolder: %s (%d of %d files)', path, len(chosen), len(members))

    def _beside_siblings(self, rows):
        """A new top-level folder that is one more of an existing folder's subfolders goes inside
        it, named the way they are."""
        kept = self._subfolders()
        planned = self._planned(rows)
        # Only a folder for a named thing can be one more client, course or game; a folder for a
        # kind of file, a purpose or a series is not one of a folder's named subfolders.
        named = set(self.things.values())
        top = sorted((path for path in planned if '/' not in path and path in named), key=str.casefold)
        if not kept or not top:
            return

        def peers(parent):
            # One folder may keep the parts of one thing (a shop's orders and its product photos);
            # only a folder whose subfolders are each one of a kind can take one more of that kind.
            if len(kept[parent]) < 2:
                return None
            try:
                alike, kind = self.runtime.subfolder_kind(self._parent_text(parent, kept[parent]), self.progress, self.cancelled)
            except LLMServerError:
                self._failed('Subfolder kind judgment failed: %s', parent, exc_info=True)
                return None
            return kind if alike and kind else None
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            kinds = {parent: kind for parent, kind in zip(sorted(kept), pool.map(peers, sorted(kept))) if kind}
        if not kinds:
            return
        log.info('Folders that keep one kind of subfolder: %s', '; '.join(f'{parent} ({kind})' for parent, kind in kinds.items()))
        kept = {parent: kept[parent] for parent in kinds}
        listing = 'Folders that keep subfolders:\n' + '\n'.join(
            f'- {parent} (each subfolder is a {kinds[parent]}): {self._subfolder_line(parent, names, 8)}' for parent, names in sorted(kept.items()))

        def arrange(path):
            text = self._folder_text(path, planned[path], kinds=True)
            try:
                parent = self._resolve(self.runtime.propose_parent(listing, text, self.progress, self.cancelled), new=False)
                if parent not in kept:
                    return None
                # A fact: the new folder must hold a kind of file its would-be siblings hold.
                beside = {os.path.splitext(name)[1].lower() for folder, facts in self.existing.items()
                          if folder.startswith(parent + '/') for name in facts['names']}
                if beside and not beside & {os.path.splitext(row['name'])[1].lower() for row in planned[path]}:
                    return None
                sibling, name = self.runtime.check_sibling(f'{self._parent_text(parent, kept[parent])}\nEach subfolder is a: {kinds[parent]}',
                                                           text, self.progress, self.cancelled)
            except LLMServerError:
                self._failed('Folder arrangement failed: %s', path, exc_info=True)
                return None
            # The name in the siblings' style must still be this folder's own: one that shares no word
            # with it (a sibling's name copied by mistake) is not used.
            name = folder_name(name)
            if not name or not self._words(name) & self._words(path):
                name = path
            return f'{parent}/{name}' if sibling else None
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            moves = dict(zip(top, pool.map(arrange, top)))
        left = False
        for path, inside in moves.items():
            if not inside or inside in self.existing or inside in self._planned(rows):
                continue
            kind = self._only_media(inside.rpartition('/')[0])
            others = [row for row in planned[path] if kind and media_kind(row['name']) != kind]
            if len(others) == len(planned[path]):
                continue
            log.info('Folder goes beside its kind: %s -> %s (%d of %d files)', path, inside, len(planned[path]) - len(others), len(planned[path]))
            if len(others) == 1:
                # One file of another kind cannot keep the old folder by itself.
                del self.placed[others[0]['id']]
                left = True
            keep = {row['id']: self.placed[row['id']] for row in others if row['id'] in self.placed}
            self._rename_folder(path, inside, rows)
            if keep:
                self.placed.update(keep)
                self.new[label_key(path)] = path
        if left:
            self._place_leftovers(rows)

    def _batch_parents(self, rows):
        """Series folders of one kind of media whose names share a word for what they hold (the
        photos of two cameras or two years) go inside one parent named with that word, each keeping
        its name. Batches that share no such word (photos and screenshots) stay apart."""
        planned = self._planned(rows)
        by_word = defaultdict(list)
        for path in sorted(self.series_folders & set(planned)):
            kinds = Counter(media_kind(row['name']) for row in planned[path])
            kind, count = kinds.most_common(1)[0]
            if '/' not in path and kind and count == len(planned[path]):
                for word in self._kind_words(path):
                    if not word.isdigit():
                        by_word[kind, word].append(path)
        used = set()
        for (kind, word), folders in sorted(by_word.items(), key=lambda item: (-len(item[1]), -len(item[0][1]), item[0])):
            folders = [path for path in folders if path not in used]
            parent = self._resolve(word.capitalize() + 's')
            if len(folders) < 2 or not parent or parent in folders or '/' in parent:
                continue
            log.info('Batches under one parent: %s for %s', parent, ', '.join(folders))
            for path in folders:
                used.add(path)
                self._rename_folder(path, f'{parent}/{path}', rows)

    def _place_leftovers(self, rows):
        planned = self._planned(rows)
        leftovers = [row for row in rows if row['id'] not in self.placed]
        if not leftovers or not (planned or self.existing):
            return
        folders, listing = self._folder_listing(planned)
        # A planned folder most of whose files share one category is the home of that category,
        # and of its narrower forms: "Food photos" are Photos.
        kinds = {}
        for path, members in planned.items():
            if path in self.series_folders:
                continue  # one batch from one device: not the home of every other file of that kind
            kind, count = Counter(member['category'] for member in members).most_common(1)[0]
            if label_key(kind) and count * 2 > len(members):
                kinds[path] = self._words(kind) or {label_key(kind)}

        def place(row):
            own = self._words(row['category']) or {label_key(row['category'])}
            homes = [path for path, words in kinds.items() if words <= own]
            if len(homes) == 1:
                # Its own category is the one most of that folder's files have: the same judgment
                # that put them there, so nothing more is asked.
                return homes[0]
            try:
                proposal = self.runtime.place_file(listing, file_text(row), self.progress, self.cancelled)
            except LLMServerError:
                self._failed('Placement proposal failed; the file stays: %s', row['rel_path'], exc_info=True)
                return None
            path = self._resolve(proposal, new=False)
            # Belonging "without naming it" needs contents to judge from; a file known only by its
            # name, or a move into an existing folder, gets the strict check.
            strict = path in self.existing or row['basis'] == 'filename'
            fits = path in folders and self._check(path, planned.get(path, []), row, strict=strict)
            return self._narrow(path, row) if fits else None
        with ThreadPoolExecutor(max_workers=max(1, self.runtime.slots)) as pool:
            for row, path in zip(leftovers, pool.map(place, leftovers)):
                if path:
                    self.placed[row['id']] = (path, f'Fits the folder {path}')
