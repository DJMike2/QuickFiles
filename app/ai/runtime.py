"""One local model server for organization, search and image descriptions."""
import json
import os
from pathlib import Path
import sys

from app.ai.binary_manager import ENGINE_RELEASE
from app.ai.llm_server import ContextTooLargeError, IncompleteResponseError, LLMServer, LLMServerError
from app.ai.model_runtime import ModelRuntime
from app.ai.prompts import (BELONGS_PROMPT, CATEGORY_PROMPT, DISCOVER_PROMPT, FILE_PROMPT, FOLDER_NAME_PROMPT,
                            FITS_PROMPT, FOLDER_ROLE_PROMPT, JOIN_PROMPT, MERGE_PROMPT, NAMED_PROMPT,
                            ORGANIZER_PROMPTS, PARENT_PROMPT, PEERS_PROMPT, PLACE_PROMPT, SAME_PROMPT, SERIES_PROMPT,
                            SIBLING_PROMPT, SUBFOLDER_PROMPT,
                            SEARCH_NAME_REVIEW_PROMPT, SEARCH_REVIEW_PROMPT, SEARCH_SCOPE_PROMPT, SEARCH_SCOPE_ROLES,
                            SEARCH_TERMS_PROMPT)

# Below this much GPU memory the model runs one request at a time.
PARALLEL_VRAM_GB = 7.5
# One path component: separators and characters that are invalid in file names cannot occur.
FOLDER_NAME = {'type': 'string', 'maxLength': 60, 'pattern': '^[^/\\\\:*?"<>|]*$'}


def _schema(**properties):
    return {'type': 'object', 'additionalProperties': False, 'required': list(properties), 'properties': properties}


def _text(limit, minimum=0):
    return {'type': 'string', 'maxLength': limit, **({'minLength': minimum} if minimum else {})}


def _valid(value, schema):
    """The engine enforces the schema; this rejects anything that still does not match it."""
    if not isinstance(value, dict) or set(value) != set(schema['properties']):
        return False
    for name, rule in schema['properties'].items():
        item = value[name]
        if 'enum' in rule:
            if item not in rule['enum']:
                return False
        elif rule['type'] == 'boolean':
            if type(item) is not bool:
                return False
        elif rule['type'] == 'array':
            if not isinstance(item, list) or len(item) > rule['maxItems'] or not all(_string(text, rule['items']) for text in item):
                return False
        elif not _string(item, rule):
            return False
    return True


def _string(item, rule):
    return isinstance(item, str) and rule.get('minLength', 0) <= len(item.strip()) <= rule['maxLength']


# The answer to FILE_PROMPT and its output allowance (also used by tools/benchmark_llama.py).
FILE_SCHEMA = _schema(what=_text(200, 1), things={'type': 'array', 'maxItems': 4, 'items': {**FOLDER_NAME, 'minLength': 1}},
                      category={**FOLDER_NAME, 'maxLength': 40, 'minLength': 1}, name=FOLDER_NAME)
FILE_TOKENS = 220


def _matches_backend(binary, backend):
    # Older builds have no tag. A present tag must agree with the hardware
    # choice, including when the override is a symlink to another build.
    for directory in {binary.parent, binary.resolve(strict=True).parent}:
        tag = directory / "quickfiles-backend.txt"
        try:
            if tag.read_text(encoding="ascii").strip() != backend:
                return False
        except FileNotFoundError:
            if tag.is_symlink():
                return False
    return True


def _local_server(binaries, models):
    """Opt in to the matching file-draft build without replacing Setup AI's engine."""
    # The hardware probe selects Metal only on Apple silicon. Vulkan stays on
    # the installed engine, even when a shared override is set.
    supported = {"linux": ("cuda", "cpu"), "win32": ("cuda", "cpu"), "darwin": ("metal", "cpu")}
    hardware = getattr(binaries, "hardware", None)
    backend = getattr(hardware, "backend", None)
    if backend not in supported.get(sys.platform, ()):
        return None
    path = os.environ.get("QUICKFILES_LLAMA_SERVER")
    if not path and backend == "cuda":
        path = os.environ.get("QUICKFILES_CUDA_SERVER")
    if not path or ENGINE_RELEASE != "b12911":
        return None
    settings = models.runtime_settings
    if (models.model_info.get("label") != "Qwen3.5-4B Q6_K" or settings.get("speculative") != "draft-mtp"
            or (backend != "cpu" and not settings.get("n_gpu_layers"))):
        return None
    binary = Path(path)
    if not binary.is_absolute() or (sys.platform == "win32" and binary.suffix.lower() != ".exe"):
        return None
    try:
        if not binary.is_file() or not os.access(binary, os.X_OK) or not _matches_backend(binary, backend):
            return None
        # Never pass custom draft settings to an alias of an installed server.
        for installed in (binaries.cpu_binary_path, binaries.gpu_binary_path):
            if installed and installed.is_file() and binary.samefile(installed):
                return None
    except (OSError, UnicodeError):
        # Inaccessible builds and malformed tags leave normal startup available.
        return None
    return binary


class AIRuntime(ModelRuntime):
    def __init__(self, binary_manager, model_manager):
        super().__init__()
        self.binary_manager = binary_manager
        self.model_manager = model_manager

    @property
    def local_server(self):
        # Recheck the executable and tag on each new launch, including after idle shutdown.
        return _local_server(self.binary_manager, self.model_manager)

    def _new_server(self):
        return LLMServer(self.binary_manager, self.model_manager.model_path,
                         {**self.model_manager.runtime_settings, 'parallel': self.slots},
                         mmproj=self.model_manager.mmproj_path, local_server=self.local_server)

    @property
    def slots(self):
        if not getattr(self.binary_manager, 'hardware', None) or self.binary_manager.hardware.vram_gb < PARALLEL_VRAM_GB:
            return 1
        return self.model_manager.runtime_settings['parallel']

    def prestart(self, cancelled=None):
        if self.available:
            return self._load_async(cancelled=cancelled)

    @property
    def available(self):
        return self.binary_manager.is_available and self.model_manager.is_downloaded

    @property
    def backend_label(self):
        server = self._server
        if server and server.is_running and server.binary is not None:
            return f"Local AI ({server.backend.upper()})"
        return "Local AI ready" if self.available else "Local AI setup required"

    def _generate(self, system, user, status_cb=None, cancelled=None, *, max_tokens=None,
                  temperature=None, schema=None, grammar=None, images=()):
        if cancelled and cancelled():
            raise InterruptedError("Planning stopped")
        settings = self.model_manager.runtime_settings
        server = self._ensure_started(status_cb, cancelled)
        # Organizer requests run concurrently on slots that share one context pool, so each
        # reserves its share before it starts.
        raw = server.chat(system, user, max_tokens or settings["max_tokens"],
                          settings["temperature"] if temperature is None else temperature,
                          schema=schema, grammar=grammar, images=images,
                          check_context=system in ORGANIZER_PROMPTS or system == SEARCH_SCOPE_PROMPT)
        if cancelled and cancelled():
            raise InterruptedError("Planning stopped")
        return raw

    @property
    def local_server_identity(self):
        server = self._server
        local = getattr(server, "local_server", None) if server is not None else self.local_server
        if local is None:
            return None
        # Scan and search workers take their cache keys before the first request.
        # If an opt-in launch is in progress, use its outcome, including fallback.
        startup = self._startup
        if startup is not None and startup.result().binary != local:
            return None
        return {"backend": self.binary_manager.hardware.backend, "path": str(local)}

    @property
    def model_cache_key(self):
        key = {'model': self.model_manager.model_info, 'settings': self.model_manager.runtime_settings}
        if identity := self.local_server_identity:
            key['local_server'] = identity
        return json.dumps(key, sort_keys=True)

    def _answer(self, system, user, schema, max_tokens, status_cb, cancelled, images=()):
        raw = self._generate(system, user, status_cb, cancelled, schema=schema, max_tokens=max_tokens, temperature=0,
                             images=images)
        try:
            value = json.loads(raw)
        except ValueError as error:
            raise LLMServerError('The local model returned invalid JSON') from error
        if not _valid(value, schema):
            raise LLMServerError('The local model returned an answer outside the requested form')
        return value

    def describe_folder(self, evidence, status_cb=None, cancelled=None):
        """{'what', 'role', 'kept'} for one folder: unit, collection or uncertain; a collection is
        kept sorted, or is a dump of unrelated files."""
        # What the name says comes first, so the verdict about how the folder is kept follows from it.
        schema = _schema(what=_text(100, 1), role={'enum': ['unit', 'collection', 'uncertain']}, name_says=_text(60, 1),
                         kept={'enum': ['dump', 'sorted']})
        value = self._answer(FOLDER_ROLE_PROMPT, evidence, schema, 110, status_cb, cancelled)
        # A folder is a dump only when the model's own reading of its name was "nothing": the two
        # answers must agree, so a named folder (Photos) is never emptied for what it happens to hold.
        nameless = value['name_says'].strip().casefold().rstrip('.') == 'nothing'
        return {'what': value['what'].strip(), 'role': value['role'], 'kept': 'dump' if value['kept'] == 'dump' and nameless else 'sorted'}

    def describe_file(self, text, status_cb=None, cancelled=None, *, picture=None):
        """{'what', 'things', 'category', 'name'}: what one file is, the named things it is about, its
        kind, and a clear name for it (the planner decides whether its own name needs one).
        picture: JPEG bytes that show a file without text (a photo, a scanned page)."""
        value = self._answer(FILE_PROMPT, text, FILE_SCHEMA, FILE_TOKENS, status_cb, cancelled, [picture] if picture else ())
        return {'what': ' '.join(value['what'].split()), 'things': [' '.join(thing.split()) for thing in value['things']],
                'category': ' '.join(value['category'].split()), 'name': ' '.join(value['name'].split())}

    def judge_named(self, listing, index, label, status_cb=None, cancelled=None):
        """{'kind', 'folder'} for one named label, judged against the whole label listing."""
        schema = _schema(kind={'enum': ['thing', 'owner', 'date', 'none']}, folder=FOLDER_NAME)
        return self._answer(NAMED_PROMPT, f'{listing}\n\nJudge {index}: {label}', schema, 60, status_cb, cancelled)

    def same_thing(self, first_text, second_text, status_cb=None, cancelled=None):
        """An isolated yes/no judgment: do two labels or folders name the same thing (or one a part of the other)?"""
        schema = _schema(same={'type': 'boolean'})
        return self._answer(SAME_PROMPT, f'First: {first_text}\n\nSecond: {second_text}', schema, 12,
                            status_cb, cancelled)['same']

    def discover_groups(self, listing, count, status_cb=None, cancelled=None):
        """[{'folder', 'members'}] proposed among `count` numbered files; members are 1-based numbers; unverified."""
        group = _schema(folder={**FOLDER_NAME, 'minLength': 1},
                        members={'type': 'array', 'minItems': 2, 'items': {'enum': list(range(1, count + 1))}})
        schema = _schema(groups={'type': 'array', 'maxItems': max(1, count // 2), 'items': group})
        raw = self._generate(DISCOVER_PROMPT, listing, status_cb, cancelled, schema=schema,
                             max_tokens=40 * max(1, count // 2) + 32, temperature=0)
        try:
            groups = json.loads(raw)['groups']
            if not isinstance(groups, list) or not all(
                    isinstance(group, dict) and set(group) == {'folder', 'members'} and isinstance(group['folder'], str)
                    and isinstance(group['members'], list)
                    and all(type(member) is int and 1 <= member <= count for member in group['members'])
                    for group in groups):
                raise ValueError('groups outside the requested form')
        except (ValueError, TypeError, KeyError) as error:
            raise LLMServerError('The local model returned invalid file groups') from error
        return [{'folder': ' '.join(group['folder'].split()), 'members': sorted(set(group['members']))} for group in groups]

    def judge_category(self, listing, index, label, status_cb=None, cancelled=None):
        """{'kind', 'folder'} for one category label, judged against the whole category listing."""
        schema = _schema(kind={'enum': ['useful', 'vague']}, folder=FOLDER_NAME)
        return self._answer(CATEGORY_PROMPT, f'{listing}\n\nJudge {index}: {label}', schema, 60, status_cb, cancelled)

    def propose_merge(self, listing, folder, status_cb=None, cancelled=None):
        """Another listed folder a model proposes for one planned folder's files ("" for none); unverified."""
        schema = _schema(target=_text(160))
        return self._answer(MERGE_PROMPT, f'{listing}\n\nCheck folder: {folder}', schema, 60, status_cb, cancelled)['target']

    def check_join(self, first_text, second_text, status_cb=None, cancelled=None):
        """An isolated yes/no judgment: do the first folder's files belong in the second folder?"""
        schema = _schema(join={'type': 'boolean'})
        return self._answer(JOIN_PROMPT, f'First folder: {first_text}\n\nSecond folder: {second_text}', schema, 12,
                            status_cb, cancelled)['join']

    def name_folder(self, folder_text, status_cb=None, cancelled=None):
        """A folder name that fits all of a planned folder's files (possibly its current one)."""
        schema = _schema(purpose=_text(80), name={**FOLDER_NAME, 'minLength': 1})
        return ' '.join(self._answer(FOLDER_NAME_PROMPT, folder_text, schema, 50, status_cb, cancelled)['name'].split())

    def name_series(self, series_text, status_cb=None, cancelled=None):
        """A folder name for a numbered series of files as a whole."""
        schema = _schema(kind=_text(60), name={**FOLDER_NAME, 'minLength': 1})
        return ' '.join(self._answer(SERIES_PROMPT, series_text, schema, 50, status_cb, cancelled)['name'].split())

    def propose_parent(self, listing, folder_text, status_cb=None, cancelled=None):
        """The listed existing folder a new folder is proposed to go inside ("" for none); unverified."""
        schema = _schema(parent=_text(160))
        return self._answer(PARENT_PROMPT, f'{listing}\n\nNew folder: {folder_text}', schema, 60, status_cb, cancelled)['parent']

    def check_sibling(self, parent_text, folder_text, status_cb=None, cancelled=None):
        """(is the new folder one more of the parent's subfolders?, its name in their style); isolated."""
        schema = _schema(what=_text(80), sibling={'type': 'boolean'}, name=FOLDER_NAME)
        value = self._answer(SIBLING_PROMPT, f'{parent_text}\n\nNew folder: {folder_text}', schema, 70, status_cb, cancelled)
        return value['sibling'], ' '.join(value['name'].split())

    def subfolder_kind(self, parent_text, status_cb=None, cancelled=None):
        """(are a folder's subfolders each one of the same kind?, that kind in a few words)."""
        schema = _schema(kind=_text(40), alike={'type': 'boolean'})
        value = self._answer(PEERS_PROMPT, parent_text, schema, 40, status_cb, cancelled)
        return value['alike'], ' '.join(value['kind'].split())

    def name_subfolder(self, parent_text, files_text, status_cb=None, cancelled=None):
        """A name for a new subfolder that would hold these files inside the parent ("" for none); unverified."""
        schema = _schema(name=FOLDER_NAME)
        return ' '.join(self._answer(SUBFOLDER_PROMPT, f'{parent_text}\n\nFiles:\n{files_text}', schema, 40, status_cb, cancelled)['name'].split())

    def place_file(self, listing, file_text, status_cb=None, cancelled=None):
        """The listed folder a model proposes for one file, as written ("" for none); unverified."""
        schema = _schema(**{'for': _text(80), 'folder': _text(160)})
        return self._answer(PLACE_PROMPT, f'{listing}\n\n{file_text}', schema, 80, status_cb, cancelled)['folder']

    def check_fit(self, folder_text, file_text, status_cb=None, cancelled=None, *, strict=True):
        """An isolated yes/no judgment: does this one file belong in this one folder? The strict form
        guards existing folders and purpose groups; the other lets a leftover join a planned folder
        for the same course or project even when the file does not name it."""
        # Naming what the two have in common first makes the verdict follow from it.
        schema = _schema(common=_text(80), fits={'type': 'boolean'})
        prompt = FITS_PROMPT if strict else BELONGS_PROMPT
        return self._answer(prompt, f'{folder_text}\n\n{file_text}', schema, 40, status_cb, cancelled)['fits']

    def describe_search_folders(self, evidence, status_cb=None, cancelled=None):
        if not evidence:
            return []
        properties = {'id': {'enum': list(range(1, len(evidence) + 1))},
            'observation': {'type': 'string', 'maxLength': 120},
            'role': {'enum': list(SEARCH_SCOPE_ROLES)}}
        schema = {'type': 'object', 'additionalProperties': False, 'required': ['folders'],
            'properties': {'folders': {'type': 'array', 'minItems': len(evidence), 'maxItems': len(evidence),
                'items': {'type': 'object', 'additionalProperties': False,
                          'required': list(properties), 'properties': properties}}}}
        user = json.dumps({'folders': [{'id': index, 'evidence': text}
                                      for index, text in enumerate(evidence, 1)]})
        raw = self._generate(SEARCH_SCOPE_PROMPT, user, status_cb, cancelled, schema=schema,
                             max_tokens=96 * len(evidence), temperature=0)
        try:
            values = json.loads(raw)['folders']
            if (not isinstance(values, list) or len(values) != len(evidence)
                    or any(not isinstance(row, dict) or type(row.get('id')) is not int for row in values)
                    or {row['id'] for row in values} != set(range(1, len(evidence) + 1))):
                raise ValueError('Incomplete search folder classification')
            for row in values:
                if (row.get('role') not in properties['role']['enum']
                        or not isinstance(row.get('observation'), str) or not row['observation'].strip()
                        or len(row['observation']) > 120):
                    raise ValueError('Invalid search folder classification')
            return sorted(values, key=lambda row: row['id'])
        except (ValueError, TypeError, KeyError) as error:
            raise LLMServerError('The local model returned an invalid search folder classification') from error

    def rewrite_query(self, query, status_cb=None, cancelled=None, today=None):
        # Only the search planner needs the native file kind catalog.
        from app.ai.search_query import rewrite_search

        settings = self.model_manager.search_settings

        def generate(system, user, **kwargs):
            return self._generate(system, user, status_cb, cancelled, **kwargs)

        try:
            return rewrite_search(generate, query, today=today, workers=self.slots,
                                  max_tokens=settings['max_tokens'], temperature=settings['temperature'])
        except (ValueError, KeyError, TypeError) as exc:
            self.shutdown()
            raise LLMServerError('The local model returned an invalid search request') from exc
        except (LLMServerError, InterruptedError):
            self.shutdown()
            raise

    def review_search_terms(self, subject, terms, status_cb=None, cancelled=None):
        if not terms:
            return []
        ids = ' | '.join(json.dumps(str(index)) for index in range(1, len(terms) + 1))
        grammar = 'root ::= "[" ( id ( "," id )* )? "]"\nid ::= ' + ids
        user = json.dumps({'subject': subject, 'terms': [
            {'id': index, 'term': term} for index, term in enumerate(terms, 1)]}, ensure_ascii=False)
        try:
            raw = self._generate(SEARCH_TERMS_PROMPT, user, status_cb, cancelled, grammar=grammar,
                                 max_tokens=3 * len(terms) + 8, temperature=0)
            listed = json.loads(raw)
            if not isinstance(listed, list):
                raise ValueError('Expected subject term ids')
            selected = {int(index) for index in listed}
            if not selected <= set(range(1, len(terms) + 1)):
                raise ValueError('Unknown subject term')
            return [term for index, term in enumerate(terms, 1) if index in selected]
        except (ValueError, TypeError) as exc:
            raise LLMServerError('The local model returned invalid subject terms') from exc
        except (LLMServerError, InterruptedError):
            self.shutdown()
            raise

    def review_results(self, query, files, status_cb=None, cancelled=None):
        # Check retrieved subjects against the resolved request; return the keys to show.
        if not files:
            return set()
        try:
            return self._review_results(query, files, status_cb, cancelled)
        except (LLMServerError, InterruptedError):
            self.shutdown()
            raise

    def _review_results(self, query, files, status_cb, cancelled):
        ids = list(range(1, len(files) + 1))
        names_only = not any(file.get('excerpt', '').strip() for file in files)
        match_schema = {'type': 'integer', 'enum': ids}
        if names_only:
            match_schema = {'type': 'object', 'additionalProperties': False,
                'required': ['id', 'field', 'quote'], 'properties': {
                    'id': {'type': 'integer', 'enum': ids},
                    'field': {'type': 'string', 'enum': ['name', 'folder']},
                    'quote': {'type': 'string', 'minLength': 1, 'maxLength': 160}}}
        schema = {'type': 'object', 'additionalProperties': False,
            'required': ['criterion', 'matches'], 'properties': {
                'criterion': {'type': 'string', 'minLength': 1, 'maxLength': 160},
                'matches': {'type': 'array', 'items': match_schema}}}
        rows = [{'id': index, **{name: value for name, value in file.items() if name != 'key'}}
                for index, file in enumerate(files, 1)]
        user = json.dumps({'request': query[:2000], 'candidates': rows}, ensure_ascii=False, separators=(',', ':'))
        try:
            prompt = SEARCH_NAME_REVIEW_PROMPT if names_only else SEARCH_REVIEW_PROMPT
            raw = self._generate(prompt, user, status_cb, cancelled, schema=schema,
                                 max_tokens=80 + (60 if names_only else 3) * len(files),
                                 temperature=self.model_manager.search_settings['temperature'])
        except (ContextTooLargeError, IncompleteResponseError):
            if len(files) <= 1:
                raise
            middle = len(files) // 2
            return (self._review_results(query, files[:middle], status_cb, cancelled)
                    | self._review_results(query, files[middle:], status_cb, cancelled))
        try:
            value = json.loads(raw)
            if (not isinstance(value, dict) or set(value) != {'criterion', 'matches'}
                    or not isinstance(value['criterion'], str) or not value['criterion'].strip()
                    or len(value['criterion']) > 160 or not isinstance(value['matches'], list)):
                raise ValueError('Invalid search judgment')
            if not names_only:
                if any(type(index) is not int or index not in ids for index in value['matches']):
                    raise ValueError('Invalid candidate id')
                return {file['key'] for index, file in enumerate(files, 1) if index in value['matches']}
            if any(not isinstance(match, dict) or set(match) != {'id', 'field', 'quote'}
                           or type(match['id']) is not int or match['id'] not in ids
                           or match['field'] not in ('name', 'folder')
                           or not isinstance(match['quote'], str) or not match['quote'].strip()
                           or len(match['quote']) > 160 for match in value['matches']):
                raise ValueError('Invalid search judgment')
        except (ValueError, TypeError) as exc:
            raise LLMServerError('The local model returned an invalid search review') from exc
        kept = set()
        for match in value['matches']:
            file = files[match['id'] - 1]
            evidence = ' '.join(match['quote'].split())
            if evidence in ' '.join(file.get(match['field'], '').split()):
                kept.add(file['key'])
        return kept
