# Planner: input → decisions → preview

This map follows `app/core/planner.py` and `app/core/grouping.py`. The run viewer records which
paths an actual run took; this map includes branches a particular run may never visit.

Generate a trace with the installed local model:

```bash
.venv/bin/python tools/trace_planner.py --root ~/Downloads
```

| File | Use |
| --- | --- |
| `metrics/planner-trace/trace.html` | Open in a browser. Expand calls to follow the pipeline; click a function for its inputs, return, exceptions and local-variable changes. |
| `trace.jsonl` | The chronological event stream. |
| `plan.json` | The resulting preview. |

Refresh the HTML from a saved event stream with `.venv/bin/python tools/trace_planner.py --render`.
The trace uses the app's `AppContext`, cache and `Planner.scan`; it changes nothing on disk.

## Pipeline graph

```mermaid
flowchart TD
    input["root, runtime, cache; optional only_files / existing_only"] --> survey["FolderPolicy.scan"]
    survey --> roleRoot{"Selected folder: home or a standard folder (collection by OS fact), else judged: collection?"}
    roleRoot -->|unit or uncertain| empty["Protected inventory, empty preview"]
    roleRoot -->|collection| children["Judge each subfolder: collection, unit or uncertain"]
    children -->|collection| children
    children --> native["Scanner.scan: files in the root and in collections only"]
    native --> prepare["Preparation.prepare: loose files, eligibility, bounded evidence"]
    prepare --> existing["Existing destinations: collections that hold files"]
    existing --> dupes["duplicates.find: exact copies among loose files and top-level folders become trash actions and leave the plan (a watched arrival is only described once with its twin)"]
    dupes --> describe["Planner._describe: one describe_file per file (with a picture for images and text-less PDFs); cached; _clear_name keeps the proposed name only for a vague one"]
    describe --> named["Grouping: judge_named per label (each file's first thing) against the whole label list; one-file labels with nothing in common are skipped"]
    named --> unify["same_thing for cross-label answers and for label pairs sharing a word; veto on any 'different'"]
    unify --> assign1["Folders for named things (new: 2+ files; existing: check_fit per file)"]
    assign1 --> join["_join_named: a file naming the things of exactly one folder joins it after check_fit"]
    join --> discover["discover_groups on readable leftovers; check_fit per member"]
    discover --> categories["judge_category per category; check_join for categories sharing a word; folders for useful kinds"]
    categories --> merge["propose_merge per planned folder (mutual pairs) plus pairs whose names share a word; same_thing or check_join per pair; existing: check_fit per file, nested when the folder has subfolders"]
    merge --> place["leftovers: the folder of the file's own category, else place_file then check_fit (strict for existing folders and name-only files); name_folder for mixed category folders"]
    place --> actions["PlanAction per placed file"]
    actions --> validate["Validator: paths, collisions, snapshots; drop one-file new folders"]
    validate --> preview["OrganizationPlan"]
```

Every model answer is a small JSON object with fixed fields. An answer outside its form raises
`LLMServerError`; the planner then leaves that file (or that label's files) for later steps or in
place. Cancellation checks can interrupt any stage.

## What the variables mean

| Variable | Created by | Meaning / next consumer |
| --- | --- | --- |
| `inventory` | `FolderPolicy.scan` | File metadata, authorized collection snapshots, `location` and the survey's `folder_notes`. |
| `files` | `Preparation.prepare` | Per-file rows: `id`, `name`, `rel_path`, `size`, `modified`, `basis`, `evidence`, `source_identity`; `_describe` adds `what`, `things`, `category`, `name_new`. |
| `basis` | `Preparation.prepare` | `content`, `archive_listing`, `image`, `scan` or `filename`. Selects the describe text block; only readable rows enter purpose discovery. |
| `existing` | `Planner._existing` | `{'path', 'names', 'about'}` for each collection that holds files; every move into one is checked per file. |
| `copies` | `Planner._copies` | File id → id of the byte-identical file kept in its place. In a previewed scan each becomes a `trash` action (`src_rel` the copy, `dst_rel` the item that stays). |
| `Grouping.placed` | each grouping step | File id → (folder path, reason). |
| `Grouping.new` | `_assign`, `_discover` | Label key → planned new folder name, so later answers resolve to the same folder. |
| `Grouping.things` | `_assign` | Label key → the folder its named thing got; `_join_named` adds the things two or more of a folder's files name. |
| `Grouping.categories` | `_assign` | Planned folders that hold a general kind of file; they decide how merges are confirmed. |
| `plan.review` | Finalization | `proposed` moves before validation and `retained` after. |

## What happens inside a model call

```mermaid
flowchart LR
    caller["Planner / Grouping / FolderPolicy"] --> method["AIRuntime organizer method"]
    method --> request["System prompt + plain-text user message + JSON schema"]
    request --> generate["_generate: reserve shared context"]
    generate --> chat["LLMServer.chat → local llama server"]
    chat --> raw["JSON text"]
    raw --> check["Parse; fields, enums, types and lengths must match the schema"]
    check --> result["Python value"]
    check -->|anything else| error["LLMServerError"]
```

Bounds: the model sees the first 1,500 characters of a file's text; a label or folder listing is
kept within 9,000 characters (longer label lists are split); folder evidence lists 24 direct
entries with bounded recursive totals.

## Trace coverage and reading tips

- Function calls, returns and exceptions are recorded for every Python module under `app`.
  Comprehension frames, library internals and the native scanner are left out.
- Local-variable changes are recorded for **planner.py and grouping.py**. `after_line` is the
  line just executed and `next_line` the one about to run. `self` and callables are left out.
- Default captures limit strings to 8,000 characters, containers to 40 items,
  and nesting to five levels. Increase `--chars` and `--items` for larger
  captured inputs/results. Full final actions are separately saved in `plan.json`.
- Worker threads have independent call-tree roots when Python's thread-pool
  dispatch crosses untraced library frames. Thread IDs and timestamps preserve
  their identity and timing, but do not invent a caller relationship.
- Exceptions in the event stream can be caught fallback/control-flow events;
  check the final status before interpreting them as a failed run.
- Durations include tracing and serialization overhead; use them to follow
  execution, not as uninstrumented performance measurements.
- The trace includes local filenames, evidence and model prompts/responses.
  Generated reports remain under the already-ignored `metrics/` directory.
- A real execution only covers branches its data triggers. Use the graph above
  for the complete set of planner paths, and the HTML for observed behavior.

The planner ends at a validated preview. `Executor` and undo are later,
separately invoked operations and are outside this pipeline.
