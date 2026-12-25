<p align="center">
  <img src="assets/QuickFiles-Banner-Compact.png" alt="QuickFiles Banner" width="100%">
</p>

<div align="center">

**Organize your files. Find what you need. Keep it local.**

Windows 10/11 · Ubuntu 22.04+ · macOS · Local AI · Native C++ Scanner

[Get Started](#get-started) · [How It Works](#how-it-works) · [Development](#development)

</div>

---

## What you can do

| | Feature |
| --- | --- |
| **Organize** | Group loose files by what they are for, reading their text and looking at pictures and scanned PDFs before trusting a filename. |
| **Clean up** | Offer exact duplicate files and folders for the Trash, and give files with meaningless names (`5038.jpg`, `scan0012.pdf`) a clear one. |
| **Preview** | Compare Before/After trees, rename items, drag files, or move them into a new folder. |
| **Search** | Describe what you need; browse matching files in an interactive graph. |
| **Visual search** | Search images, video frames, and scanned PDFs using the same local AI model. |
| **Undo** | Restore the most recent batch, preserving files that have since changed or would conflict. |

## Get started

| Download target | Minimum system |
| --- | --- |
| Windows x64 | Windows 10 version 1809+ or Windows 11 |
| Linux x64 | Ubuntu 22.04 LTS or newer; other distributions require glibc 2.35+ and are not yet validated |
| macOS arm64 / x64 | macOS 15 on Apple silicon or Intel |

Windows 7/8.x are unsupported. Linux CUDA acceleration requires Ubuntu 24.04+
or equivalent libraries; older supported systems use CPU inference. A compatible GPU
and driver are also required. Linux builds run natively without Wine.

**Requirements:** Python 3.10+ with its development headers, a C++17 compiler, CMake 3.21+ and the
Qt 6 development files (Qt 6.12 is the last series that supports Windows 10).

The window is a C++ program built with Qt. The organizer and search are C++ as well: the files of
`app/core`, which `tools/build_ui.py` builds together with the window as the Python module `app.core.api`.
The model code in `app/ai` runs in Python inside the window.
The same build fetches and builds [InkSkim](https://github.com/DJMike2/inkskim) for PDF text.
The organizer and search read the first three pages using up to half the available logical CPUs
(one to eight workers). If InkSkim cannot read a PDF, QuickFiles can try an installed
`pdftotext` and the bundled PDFium library. PDFium also renders scanned pages for vision.

If Qt is not installed system-wide, `python tools/install_qt.py` downloads it (needs `pip install py7zr`)
and prints its folder. Set `CMAKE_PREFIX_PATH` to that folder before building; on Windows also add
its `bin` folder to `PATH` before running the program.

| Platform | Compiler |
| --- | --- |
| Windows | Visual Studio 2022 with the C++ workload for the window; MinGW-w64 with POSIX threads, such as MSYS2's mingw64 toolchain, for the scanner |
| Linux | `g++` with static runtime libraries |
| macOS | Apple Clang from Xcode Command Line Tools |

Run these commands from the repository folder:

<details open>
<summary><strong>Linux</strong></summary>

```bash
python3 -m venv .venv
source .venv/bin/activate
python -m pip install -r requirements.txt pybind11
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
export CMAKE_PREFIX_PATH=$(python tools/install_qt.py build/qt)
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
python -m pip install -r requirements.txt pybind11
python tools\build_scanner.py
python tools\build_ui.py
build\ui\quickfiles.exe
```

</details>

On first launch, choose **Setup AI** to download the local engine and **Qwen3.5-4B Q6_K** with its image projector (about 4.48 GB total). One model handles text and images. Apple silicon tries Metal. Intel Macs use the CPU. If GPU startup fails, the app retries on the CPU. AI setup is required for organization.

QuickFiles supplies its own light/dark themes. Desktops such as XFCE can run without
the optional desktop Settings portal; its absence is recorded in the app log.

Models load when you scan or search, stay ready for follow-up work, and unload after five idle minutes. Opening the app alone does not load them.

> **Your files stay on your computer.** Internet is needed for engine and model downloads; planning, search, and cached file content stay local.

## How it works

1. **Choose a folder and scan.** QuickFiles reads supported file contents, looks at pictures and proposes related groups, clearer names and duplicates to remove.
2. **Review the preview.** Edit names, drag items, or right-click a file → **Move to new folder…**.
3. **Apply when ready.** Files move only after you apply the preview. Use **Undo** to reverse the latest batch.

### Built-in safeguards

- Organizes loose files; existing folder contents and protected project/application folders stay in place.
- Uncertain matches stay put. Unreadable contents allow broad grouping without invented subjects, and such files keep their names.
- Settings decide whether programs and shortcuts may be moved. Downloads still in progress, libraries and live databases never are.
- New groups need at least two assigned files. Paths, collisions, and file changes are checked before moving.
- Moves are verified with SHA-256 and recorded for undo. Nothing is deleted outright: an exact duplicate goes to the system Trash only after its contents are compared again, and Undo brings it back.

### Find files with AI Search

Open **AI Search**, select a folder, and describe the files you want. Search supports file-type, size, and date filters and never moves files.

The first search downloads a small embedding model (about 46 MB). The shared Qwen model also describes images, samples video frames, and reads the first page of scanned PDFs. Descriptions are cached; audio contents are not inspected.

## Development

The [optional CUDA build](tools/llama/README.md) adds batched file drafts for Qwen3.5-4B on Linux.
Setup AI continues to install the standard llama.cpp release.

<details>
<summary><strong>Native scanner builds</strong></summary>

Rebuild after changing the C++ source:

```sh
python tools/build_scanner.py
```

| Platform | Output |
| --- | --- |
| Windows | `app/core/scan/bin/fastscan.exe` |
| Linux | `app/core/scan/bin/fastscan` — native ELF; no Wine required |
| macOS | `app/core/scan/bin/fastscan` |

Include the matching binary when distributing the app. Preserve executable permissions on Linux and macOS.

Cross-compile Windows x64 from Linux with MinGW-w64:

```sh
python tools/build_scanner.py --target windows --cxx x86_64-w64-mingw32-g++-posix
```

</details>

<details>
<summary><strong>Backend C++ module</strong></summary>

The organizer and search are the C++ files of `app/core`. Rebuild after changing them:

```sh
python tools/build_ui.py
```

| Platform | Output |
| --- | --- |
| Windows | `app/core/api.*.pyd` |
| Linux and macOS | `app/core/api.*.so` |

The module is built for the Python that runs `tools/build_ui.py`; the backend imports it as
`app.core.api` and does not start without it.

| Folder of `app/core` | What is in it |
| --- | --- |
| `filesystem` | Files and folders by each system's own calls, hashes, file kinds, where a folder is |
| `storage` | The SQLite database and the cache kept in it |
| `reading` | What a file says: text, PDFs, archives, media facts |
| `scan` | The scanner program, the inventory it gives, and which folders may be entered |
| `checks` | The checks every path, folder and plan passes before anything is read or moved |
| `organizer` | Planning: what was read of each file, grouping, duplicates, new files in a watched folder |
| `apply` | Applying a plan, undo, and the journal both rely on |
| `search` | Search and the folders it enters |
| `binding` | The Python module `app.core.api` |

The files directly in `app/core` are what every folder shares: text, JSON, the model interface.

</details>

<details>
<summary><strong>Settings and local data</strong></summary>

Model defaults: [`models/settings.json`](models/settings.json). Prompts: [`app/ai/prompts.py`](app/ai/prompts.py).

Preferences, logs, downloaded models, search caches, and the undo journal are stored outside the repository:

| Platform | Location |
| --- | --- |
| Windows | `%APPDATA%\DesktopOrganizerAI` |
| Linux | `~/.local/share/DesktopOrganizerAI` |
| macOS | `~/Library/Application Support/DesktopOrganizerAI` |

</details>

Public CI builds the Windows, Linux and Mac scanners. Models, caches, and
generated binaries are excluded from version control.

Release checks launch the packaged app on Ubuntu 22.04 and 24.04, Windows Server 2022,
and macOS 15 on Intel and Apple silicon. They exercise the window, themes, file readers
and scanner, and run the CPU engine's version command. Mac checks also cover Finder
metadata, packages, filename conflicts, moving files and undo.

Windows 10 and 11 are the desktop targets. CI uses Windows Server for compatibility checks.

## License

QuickFiles is **source-available** under the [Sustainable Use License 1.0](LICENSE).
Personal use, internal business use, and modifications for those purposes are allowed.
Sharing must be free of charge and for noncommercial purposes; selling copies or
charging others for hosted access requires separate permission.

Third-party dependencies and model weights retain their respective licenses.
The standalone InkSkim worker is distributed under GPL v2 or v3 with MIT-licensed components.
Release packages include its matching source archive, license and notices in `inkskim/`.

---

[Organizer guide](docs/organizer-process.md) · [Benchmarks](docs/benchmarks.md) · [License](LICENSE)
