# How QuickFiles organizes your files

[Setup](../README.md#get-started) · [Measured performance](benchmarks.md)

**Scan** creates a preview without moving anything. Compare **Before** and **After**,
adjust the proposed changes, then choose **Apply**. Only the optional
[watch mode](#watch-for-new-files) files new arrivals automatically.

```mermaid
flowchart LR
    A[Check folders] --> B[Read loose files]
    B --> C[Set duplicates aside]
    C --> D[Describe and group files]
    D --> E[Validate preview]
    E -->|You approve| F[Apply and verify]
    F --> G[Undo]
```

## What a scan includes

| Location | What QuickFiles does |
| --- | --- |
| Selected folder | Checks the location, skips excluded paths and links, and looks for loose files. A project or application selected as the root can be refused. |
| Mixed collection | Considers loose files in a subfolder if it appears to hold unrelated items. |
| Organized folder | Leaves its files in place and considers it as a destination for related files. |
| Project, application, dataset or backup | Keeps the contents together. An identical folder can still be offered for duplicate cleanup as a unit. |

**Duplicate cleanup** compares eligible files and whole folders directly inside the
selected folder. Folders must match in structure and file contents. QuickFiles keeps
the shortest name, breaking ties by name, and sets extra copies aside before asking
the model for file descriptions. Check the proposed Trash items in the preview.

## What the model sees

The local model gets the filename, type, size and modification date. Nearby filenames
or a numbered series can provide context. The reader adds evidence when available.

| File | Evidence used for organization |
| --- | --- |
| Document or text file | Up to 1,500 characters of extracted text. PDF text comes from the first three pages. |
| Picture or scanned PDF | A picture up to 1,024 pixels on its longest side, or the first PDF page up to 1,280 pixels if the reader found no text. |
| Video | Up to four frames combined into one image, plus available metadata. |
| Audio | Available metadata, such as duration and tags. The app does not listen to the recording. |
| ZIP archive | Member names without unpacking the archive. Large listings can fall back to filename and type. |
| Unsupported format | Filename, type and available file facts. The file may still join a group of the same kind. |
| Unreadable file, locked PDF or failed media preview | QuickFiles leaves the file in place and reports a warning. |

## Names and destinations

- **Renaming** applies to documents, spreadsheets, presentations and pictures whose
  content was seen. A word of at least three letters or a number of at least two digits
  in the original name can preserve it if it appears in the description, subject or proposed name.
  For example, `lab3 writeup.docx` can keep its name while `5038.jpg` gets a clearer one.
- **Grouping** looks for a shared subject such as a course, client or project, then a
  common purpose or file type. A new automatic group needs at least two files.
- **Existing folders** can take files directly or through a matching subfolder such as
  `Taxes/2025`. A new group can sit alongside similar folders, such as `School/CSE 331`
  next to `School/PHYS 211`.
- **Uncertain matches** stay in place. Review the proposed names and destinations
  before applying, especially when several folders have similar names.

## Applying and undoing

1. **Recheck the preview.** QuickFiles checks paths, conflicts, file identities and
   folder snapshots. A change since the preview can require another scan.
2. **Apply approved changes.** QuickFiles rejects occupied destinations, verifies moved
   files with SHA-256 and records the operations in a local journal. It checks duplicate
   contents again before sending a copy to the system Trash.
3. **Undo the latest batch** while the app is open. Undo skips changed files, occupied
   original paths and newly created folders that are no longer empty. It recreates a
   trashed duplicate from the retained copy. If that copy has changed, use the system Trash.

A filesystem change and its journal entry are separate operations. After an interruption,
check the affected folders before retrying.

## Watch for new files

Enable **Watch for new files** in Settings, scan the folder and keep QuickFiles open.
**Apply** and **Undo** clear the active scan. Scan again to resume automatic filing.

The app checks new files directly in that folder, ignores known partial downloads and
waits for the same size on two checks. It can then **move files without a preview** into
existing folders only. It keeps filenames, creates no folders and sends nothing to Trash.

## Follow-up scans

QuickFiles caches extracted content, descriptions, folder decisions and grouping results
locally. An unchanged scan can reuse them. Changed inputs can trigger fresh work, and
failed reads are retried. Models unload after five idle minutes.

<details>
<summary><strong>Implementation and limits</strong></summary>

- The folder survey considers up to 200 subfolders, starting at the top. Each description
  shows up to 24 direct entries and bounded recursive totals. If a folder has at most
  three entries and exactly one subfolder, up to 16 entries from that subfolder can also appear.
- During a batch, subsequent checks of a recently inspected folder can compare its names.
  Once two seconds have elapsed, the next check reads the full listing again.

[Folder survey](../app/core/scan/folder_policy.cpp) · [Reading](../app/core/organizer/preparation.cpp) ·
[Duplicates](../app/core/organizer/duplicates.cpp) · [Planning](../app/core/organizer/planner.cpp) ·
[Grouping](../app/core/organizer/grouping.cpp) · [Validation](../app/core/checks/validator.cpp) ·
[Apply](../app/core/apply/executor.cpp) · [Undo](../app/core/apply/undo.cpp) ·
[Watch](../app/core/organizer/arrival.cpp)

</details>
