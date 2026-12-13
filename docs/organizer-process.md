# How QuickFiles organizes your files

**Choose a folder → review the preview → apply when ready.**

[Setup](../README.md#get-started) · [Measured performance](benchmarks.md)

> [!TIP]
> Analysis runs locally. Scanning never moves your files; internet access is needed
> to download the engine and model.

```mermaid
flowchart LR
    A[Check folders] --> A2[Set duplicates aside]
    A2 --> B[Read text and pictures]
    B --> C[Describe and name each file]
    C --> D[Group by named thing]
    D --> E[Group by purpose or kind]
    E --> F[Tidy and confirm]
    F --> G[Before / After]
    G -->|You approve| H[Apply and verify]
    H --> I[Undo]
```

## From folder to preview

| Step | What happens |
| --- | --- |
| **Check the location** | Resolve the selected folder and skip system paths, exclusions and links. The model is told where it is (your Downloads folder, the top of a removable drive). |
| **Understand folders** | Your home and standard folders are yours by definition. Any other folder is judged from a bounded listing: a place where you keep files, or one unit (an app, project, dataset, backup). Units are never entered. |
| **Set exact duplicates aside** | Files and whole subfolders with identical bytes (compared byte for byte) are offered for the Trash and never sent to the model. The shortest name stays. |
| **Read loose files** | Document text and ZIP member names are read. Pictures and PDFs without text are shown to the model as an image. |
| **Describe each file** | One short model answer per file: what it is, up to four named things it is about, its kind, and a clear name. |
| **Give vague names a real one** | `5038.jpg` or `scan0012.pdf` gets the clear name; `lab3 writeup.docx` keeps its own. See the rule below. |
| **Group by named thing** | Files about the same course, project, client or event share a folder. Spellings, codes and titles are matched; owners and dates never become folders. |
| **Group by purpose or kind** | Readable files for one purpose (a trip, an apartment, a job) share a folder; then files of one useful kind (photos, screenshots, installers). |
| **Tidy and confirm** | Duplicate folders merge after a check of the pair. Every remaining file, and every move into one of your existing folders, is confirmed on its own. A new folder needs two files. |
| **Validate the preview** | Paths, collisions, file identities and folder snapshots are checked before any move is offered. |

**When a name counts as vague.** A name says something when one of its words (three letters or
more, or a number of two digits or more) appears in what the file was found to be.

- Only documents and pictures whose contents were seen are renamed.
- Code, configuration and data files keep their names.
- Nothing is renamed in **Watch for new files**.

**Existing folders.** A file confirmed for one of your folders goes into its matching subfolder
when there is one (`Taxes/2025`). A new group that belongs in a folder organized by subfolders
becomes a new subfolder there (`School/CSE 331` next to `School/PHYS 211`).

## When evidence is limited

| Situation | Behavior |
| --- | --- |
| Readable document | Contents take priority over a misleading filename. |
| Picture or scanned PDF | Shown to the model as an image; receipts, forms, screenshots and photos are filed by what they show. |
| Unreadable or unsupported file | Described from its name and type only; it can still join files of the same kind. |
| ZIP archive | Member names are read without unpacking. Oversized ZIPs or archive indexes fall back to name and type. |
| Application, project or uncertain folder | Not entered and not offered as a destination. |
| No supported folder | The file stays where it is. |

## Applying and undoing

- **Folder changes require another scan.** Before each move the file itself and the names in its folders are checked again, and every folder is read completely at least every two seconds while applying; the app accounts for its own changes within the batch.
- **No overwrites.** Occupied destinations are rejected. Completed moves are checked with SHA-256 and recorded in a local journal.
- **Duplicates go to the Trash, not away for good.** Each is compared with the copy that stays again, right before removal. Undo copies it back.
- **Undo touches journalled paths only.** It checks folder identities, file hashes and occupied original locations. Changed files and nonempty created folders are preserved.

Filesystem changes and journal commits are separate operations; crash-atomic
recovery is not promised. Older journal records may lack hashes or folder snapshots.

## Follow-up scans

File contents, file descriptions, folder judgments and the finished grouping are cached locally,
so an unchanged folder is not asked about again. Changed files, prompts, models or settings
invalidate them; uncertain folder judgments and files that failed to read are tried again.

Models load when work begins and unload after **five idle minutes**. Optional
**Watch for new files** uses the same folder checks, descriptions and apply checks, placing
arrivals into existing folders only, each confirmed file by file.

<details>
<summary><strong>Evidence limits and implementation</strong></summary>

| Area | Bound |
| --- | --- |
| Folder role | Up to 24 direct entries with bounded recursive totals; no file contents. At most 200 folders are judged per scan, top levels first. |
| File contents | The first 1,500 characters of text; pictures at up to 1,024 px; a text-less PDF's first page at up to 1,280 px. Videos and audio are judged by name. |
| Model answers | Small JSON objects with fixed fields; a folder name is one valid path component. Any answer outside its form leaves that file in place. |

[Folder checks](../app/core/scan/folder_policy.cpp) · [Path and plan checks](../app/core/checks/checks.h) · [Evidence](../app/core/organizer/preparation.cpp) ·
[Duplicates](../app/core/organizer/duplicates.cpp) · [Planning](../app/core/organizer/planner.cpp) · [Grouping](../app/core/organizer/grouping.cpp) · [Apply](../app/core/apply/executor.cpp) ·
[Undo](../app/core/apply/undo.cpp)

</details>
