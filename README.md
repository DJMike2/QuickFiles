<p align="center">
  <img src="assets/QuickFiles-Banner-Compact.png" alt="QuickFiles Banner" width="100%">
</p>

<div align="center">

**Organize your files. Find what you need. Keep it local.**

Windows 10/11 · Ubuntu 22.04+ · macOS · Local AI · Native C++ Scanner

[Get started](#get-started) · [How it works](#how-it-works) · [Build from source](#build-from-source) · [Benchmarks](docs/benchmarks.md)

</div>

---

## What you can do

| Feature | What it does |
| --- | --- |
| **Organize** | Group loose files by subject or purpose using text, pictures and scanned pages. |
| **Clean up** | Review exact duplicates and clearer names for files such as `5038.jpg` and `scan0012.pdf`. |
| **Preview** | Compare Before/After trees, rename items, drag files, or move them into a new folder. |
| **Search** | Describe what you need and browse matching files in an interactive graph. |
| **Visual search** | Search images, video frames, and scanned PDFs using the same local AI model. |
| **Undo** | Reverse the latest batch from this session. Changed files and occupied paths are protected. |

## Get started

| Download target | Minimum system |
| --- | --- |
| Windows x64 | Windows 10 version 1809+ or Windows 11 |
| Linux x64 | Ubuntu 22.04 LTS or newer. Other distributions with glibc 2.35+ are unverified. |
| macOS arm64 / x64 | macOS 15 on Apple silicon or Intel |

A [source build](#build-from-source) requires development tools. A packaged build
includes Python, Qt and the scanner.

1. Open QuickFiles and choose **Setup AI**. This installs the local engine, **Qwen3.5-4B Q6_K**
   and its image projector. The model and projector together take about 4.48 GB.
2. Select a folder and click **Scan**. Compare the **Before** and **After** trees.
   Rename items, drag files or right-click a file and choose **Move to new folder…**.
3. Review any proposed duplicates and click **Apply**. **Undo** is available for the
   latest batch while the app stays open.

> **Your files stay on your computer.** Setup and model downloads need internet access.
> Analysis, search, cached content and the undo journal stay local.

QuickFiles uses a compatible GPU when available and retries on the CPU if GPU startup fails.
Linux CUDA acceleration requires Ubuntu 24.04+ or equivalent libraries. Apple silicon uses
Metal when available. Intel Macs use the CPU.

## How it works

### Built-in safeguards

- QuickFiles groups loose files in the selected folder and in subfolders it identifies as mixed collections.
  It leaves sorted folders intact and can use them as destinations.
- Projects and applications stay together. A whole duplicate folder can still appear in
  the preview. QuickFiles checks each duplicate against the retained copy again before sending it to Trash.
- Password-protected PDFs and unreadable files stay in place. A file with no supported
  content reader can still be grouped by name and type. Settings control programs and shortcuts.
- Automatic groups need at least two files. Before moving anything, QuickFiles checks
  paths, conflicts and file changes. It verifies moved files with SHA-256 and records the batch for undo.

**Watch for new files** can move new arrivals into existing folders without a preview.
It keeps filenames and never sends duplicates to Trash. After **Apply** or **Undo**,
scan the folder again to resume automatic filing. See the [organizer guide](docs/organizer-process.md)
for examples, limits and undo behavior.

### Find files with AI Search

Open **AI Search**, select a folder and describe what you want. You can filter by file type,
size and date. Searching never moves files.

The first search downloads an embedding model (about 46 MB). The shared Qwen model can
describe pictures, sample video frames and read the first page of a scanned PDF.
QuickFiles caches descriptions and does not listen to audio.

Models load on demand and unload after five idle minutes. Opening the app alone does not load them.

## Build from source

Use Python 3.10+ with development headers and a C++17 compiler. The commands below
install Qt 6.12, which requires **CMake 3.25+**. If you already use Qt 6.11, use CMake 3.22+.
The release workflow uses Python 3.12. The build downloads native dependencies,
including [InkSkim](https://github.com/DJMike2/inkskim) for PDF text.

| Platform | Compiler |
| --- | --- |
| Windows | Visual Studio 2022 with the C++ workload for the window and MinGW-w64 with POSIX threads for the scanner |
| Linux | `g++` with static runtime libraries |
| macOS | Apple Clang from Xcode Command Line Tools |

Run these commands from the repository root. If you already have a compatible Qt
installation, skip the Qt download and point `CMAKE_PREFIX_PATH` at your installation.

<details open>
<summary><strong>Linux</strong></summary>

```bash
python3 -m venv .venv
source .venv/bin/activate
python -m pip install -r requirements.txt pybind11 py7zr
export CMAKE_PREFIX_PATH="$(python tools/install_qt.py)"
python tools/build_scanner.py
python tools/build_ui.py
build/ui/quickfiles
```

</details>

<details>
<summary><strong>macOS</strong></summary>

Use a native terminal with CMake and uv installed. Choose arm64 on Apple silicon or x64 on Intel.

```bash
uv venv --managed-python --python 3.12 --seed .venv
source .venv/bin/activate
python -m pip install -r requirements.txt pybind11 py7zr
export SSL_CERT_FILE=$(python -m certifi)
python tools/build_scanner.py
export CMAKE_PREFIX_PATH="$(python tools/install_qt.py)"
python tools/build_ui.py
python release/package.py "$CMAKE_PREFIX_PATH"
open dist/QuickFiles.app
```

The Mac build is ad hoc signed. Downloaded builds may be blocked by Gatekeeper until
Developer ID signing and notarization are in place. Allow access to the folders
you choose when macOS asks.

- QuickFiles skips unfinished Safari downloads, cloud-only placeholders and common Mac packages,
  including Photos libraries and folders saved by Pages, Numbers and Keynote.
- Finder view changes won't invalidate your preview. Changes to regular documents still trigger a recheck.
- Files with Finder tags, comments or resource forks stay out of duplicate cleanup.
  This also protects folders containing those files.

</details>

<details>
<summary><strong>Windows — Command Prompt</strong></summary>

```bat
python -m venv .venv
.venv\Scripts\activate
python -m pip install -r requirements.txt pybind11 py7zr
for /f "delims=" %Q in ('python tools\install_qt.py') do set "CMAKE_PREFIX_PATH=%Q"
set "PATH=%CMAKE_PREFIX_PATH%\bin;%PATH%"
python tools\build_scanner.py
python tools\build_ui.py
build\ui\quickfiles.exe
```

</details>

## Development

The Qt window embeds Python. The organizer and search live in the C++ extension
`app.core.api`. Python code in `app/ai` manages the model.

InkSkim reads up to three PDF pages. QuickFiles assigns one worker per two logical CPUs,
with a minimum of one and a maximum of eight. Fallback readers
include an installed `pdftotext` and the bundled PDFium library. PDFium also renders
scanned pages for the vision model.

The [optional CUDA build](tools/llama/README.md) adds batched file drafts for Qwen3.5-4B on Linux.
Setup AI continues to install the standard llama.cpp release.

<details>
<summary><strong>Native scanner builds</strong></summary>

Rebuild the standalone scanner after changing `fastscan_mt.cpp`.

```sh
python tools/build_scanner.py
```

| Platform | Output |
| --- | --- |
| Windows | `app/core/scan/bin/fastscan.exe` |
| Linux and macOS | `app/core/scan/bin/fastscan` |

Include the matching binary when distributing the app. Preserve executable permissions on Linux and macOS.

To cross-compile Windows x64 from Linux, use MinGW-w64.

```sh
python tools/build_scanner.py --target windows --cxx x86_64-w64-mingw32-g++-posix
```

</details>

<details>
<summary><strong>Backend C++ modules</strong></summary>

Rebuild the window and native modules together after changing their C++ sources.

```sh
python tools/build_ui.py
```

The build places `api`, `_preview` and `_pngdecode` in `app/core` as Python extensions
(`.pyd` on Windows, `.so` on Linux and macOS). The preview modules accelerate
common image formats. Pillow handles unsupported formats and resize operations.

Use the same Python environment to build and run QuickFiles.

| Folder under `app/core` | Responsibility |
| --- | --- |
| `filesystem` | Native file access, hashes, file types and locations |
| `storage` | SQLite access and caching |
| `reading` | Text extraction, PDFs, archive listings, previews and media metadata |
| `scan` | Scanner executable, inventory and folder selection |
| `checks` | Path validation, folder snapshots and plan checks |
| `organizer` | File descriptions, grouping, duplicates and watched arrivals |
| `apply` | Moves, undo and the journal |
| `search` | Indexing, search scope and ranking |
| `binding` | Python bindings for `app.core.api` |

Shared text, JSON and model interfaces live directly in `app/core`.

</details>

<details>
<summary><strong>Settings and local data</strong></summary>

See [model defaults](models/settings.json) and [prompts](app/ai/prompts.py).
QuickFiles stores preferences, logs, downloaded models, search caches and the undo journal
in the platform's application data folder.

| Platform | Location |
| --- | --- |
| Windows | `%APPDATA%\DesktopOrganizerAI` |
| Linux | `~/.local/share/DesktopOrganizerAI` |
| macOS | `~/Library/Application Support/DesktopOrganizerAI` |

</details>

### Verification

On Linux, run the same scan tests as the release workflow from the build environment.

```sh
python -m pip install pypdf
python -m unittest release.test_scan
```

CI builds the Windows, Linux and Mac scanners. Models, caches and generated binaries
are excluded from version control.

Release checks launch the packaged app on Ubuntu 22.04 and 24.04, Windows Server 2022,
and macOS 15 on Intel and Apple silicon. They exercise the window, themes, file readers
and scanner, and run the CPU engine's version command. Mac checks also cover Finder
metadata, packages, filename conflicts, moving files and undo.

Windows 10 and 11 are the desktop targets. CI uses Windows Server for compatibility checks.

## License

QuickFiles is **source-available** under the [Sustainable Use License 1.0](LICENSE).
Personal use, internal business use, and modifications for those purposes are allowed.
Sharing must be free of charge and for noncommercial purposes. Selling copies or
charging others for hosted access requires separate permission.

Third-party dependencies and model weights retain their respective licenses.
Thumbnail sampling follows [Pillow](docs/Pillow-LICENSE.txt).
The standalone InkSkim worker is distributed under GPL v2 or v3 with MIT-licensed components.
Release packages include its matching source archive, license and notices in `inkskim/`.

---

[Organizer guide](docs/organizer-process.md) · [Benchmarks](docs/benchmarks.md) · [License](LICENSE)
