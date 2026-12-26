# Measured performance

[Organizer guide](organizer-process.md) · [Setup](../README.md#get-started)

## Portable inference, 26 December 2026

**Eight file descriptions took 0.742–0.808 s on Windows with four concurrent CUDA requests.**
Across two sets of eight rounds, the portable build reduced median time by **57–60%** against Setup AI.
The [full Downloads preview](#downloads-preview-24-december-2026) measures the entire organizer separately.

### Windows desktop

Ryzen 9 7900X · RTX 4070 Ti 12 GB · Qwen3.5-4B Q6_K · llama.cpp b12911

| Backend | Concurrent requests | Installed | Previous patches | Portable | Time saved vs installed | Portable output tokens/s |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| CUDA | 4 | 1.857 s | 0.743 s | **0.742 s** | **60.1%** | 672.74 |
| CUDA | 1 | 3.508 s | 1.752 s | **1.744 s** | **50.3%** | 292.37 |
| CPU | 1 | 55.79 s | — | **36.71 s** | **34.2%** | 13.48 |

**Portability cost.** Both patched CUDA builds ran on the same Windows PC with MSVC 19.41,
CUDA 12.8.1 and up to eight draft tokens. The previous build used the original Linux patches.
Their median batch times differed by less than 0.5%. The installed Clang build used the standard
draft settings, so the larger savings above include earlier optimizations and build differences.

**Method.** Each run used the [same eight synthetic text prompts](../tools/benchmark_llama.py),
four inference threads, an 8,192-token context, temperature zero and prompt caching. The server
was warmed before timing. The table gives medians over eight CUDA rounds and two CPU rounds.
Server order reversed each round. The median GPU clock was 2,805 MHz for each CUDA variant.

- The four-request portable batches ranged from 0.716 to 0.805 s. The installed range was 1.818 to 1.865 s.
- Throughput counts all output tokens per second of batch wall time, including prompt processing and HTTP overhead.
- All 416 timed responses in this comparison passed schema validation. The two patched builds returned matching answers
  for 64/64 sequential and 58/64 concurrent descriptions. Correctness of the proposed names was not graded.

**Repeat using the [PowerShell instructions](../tools/llama/README.md#windows-cuda).**
The second run compared just the installed and portable servers. All 256 responses passed validation.

| CUDA requests | Installed | Portable | Time saved | Portable output tokens/s |
| --- | ---: | ---: | ---: | ---: |
| Four concurrent | 1.882 s | **0.808 s** | **57.1%** | 637.32 |
| One at a time | 3.579 s | **1.767 s** | **50.6%** | 288.60 |

A separate Windows CPU check took 36.47 s for eight valid descriptions on the portable server.

### Hosted compatibility checks

One warm batch of eight sequential descriptions per backend. Each row links to its job log.
Different runners have different hardware, so compare backends only within the same job.

| Runner | Backend | Batch time | Output tokens/s | Valid answers |
| --- | --- | ---: | ---: | ---: |
| [Ubuntu 24.04 x64](https://github.com/DJMike2/QuickFiles/actions/runs/51887638290/job/160421393641) | CPU | 100.43 s | 4.93 | 8/8 |
| [macOS 15 Intel](https://github.com/DJMike2/QuickFiles/actions/runs/51887638290/job/160421393447) | CPU | 209.42 s | 2.41 | 8/8 |
| [macOS 15 arm64](https://github.com/DJMike2/QuickFiles/actions/runs/51890821965/job/160440831054) | CPU | 600.71 s | 0.82 | 8/8 |
| [macOS 15 arm64](https://github.com/DJMike2/QuickFiles/actions/runs/51890821965/job/160440831054) | Metal | 816.90 s | 0.60 | 8/8 |

**Apple silicon.** The same executable ran first on CPU, then on Metal. The virtual Mac had
three logical CPUs and 7 GiB of memory. Metal took 36.0% longer on its Apple Paravirtual GPU.
All 34 layers were offloaded, but the device lacked SIMD-group matrix multiplication and
the server reported unsupported Flash Attention. Use a physical Mac to assess native Metal speed.

[Per-round timings and token counts](inference-benchmarks.json) · [Build and repeat the comparison](../tools/llama/README.md#repeat-the-benchmarks)

## Downloads preview, 24 December 2026

**10m 14s → 3m 39s** on 308 files, including 111 PDFs. The second build combined
faster duplicate comparisons, disabled context snapshots and the
[optional CUDA server](../tools/llama/README.md).

| Stage | [Previous build](https://github.com/DJMike2/QuickFiles/commit/1b78842) | Combined build |
| --- | ---: | ---: |
| Duplicate detection | 9.62 s | 5.65 s |
| File descriptions | 369.82 s | 139.44 s |
| Grouping | 215.69 s | 63.71 s |
| **Full preview** | **613.62 s** | **219.08 s** |

Each build ran once with an empty organizer cache, four threads and four slots
on an RTX 4070 Laptop GPU. GPU clocks varied. The totals include startup and
file preparation. No changes were applied.

Both runs processed the same 272 description inputs, including 66 images,
and agreed on all 25 duplicates. Of the 259 files both runs proposed moving,
207 had the same destination. There were no independent labels for placement quality.

## llama.cpp tuning, 1 December 2026

The upgrade from b11869 to **b12911** used Qwen3.5-4B Q6_K, an 8,192-token
context, four slots and a three-token MTP draft. Both versions used the same
prompts, sampling settings, model weights and quantization.

### Organizer on a real Downloads folder

The organizer preview as it was on 1 December (before pictures, renaming and duplicate
detection) on the same 245 loose files, with empty caches and the same engine flags; only the
engine binary differed. Files were never moved.

| Stage | b11869 | b12911 | Change |
| --- | ---: | ---: | ---: |
| **Whole preview** | **610 s** | **525 s** | **−14%** |
| Folder check | 16 s | 10 s | |
| Reading files (no model) | 23 s | 24 s | |
| File descriptions | 218 s | 210 s | −4% |
| Grouping | 353 s | 281 s | −20% |
| Model calls (errors) | 538 (0) | 537 (0) | |
| Reasonable placements | 94.7% | 96.7% | |

One run per engine, old engine first. Most of the gain is in grouping, where requests
generate more text; descriptions are dominated by reading about 1,500 characters of
file text, which the upgrade changed little. The placement difference is within
run-to-run variation, so it shows no accuracy loss rather than a gain.

### Synthetic file-description workload

Four rounds per engine, alternating order, eight requests per condition, warm server
with prompt caching. Effective throughput includes prompt processing and request
overhead; the four-request figure is aggregate throughput.

| Output tokens per second (median of 4 rounds) | b11869 | b12911 | Change |
| --- | ---: | ---: | ---: |
| One request at a time | 14.9 | 18.7 | +26% (faster in 4/4 rounds) |
| Four concurrent requests | 53.5 | 61.7 | +15% (faster in 4/4 rounds) |

All 128 responses passed the application's output validation. One at a time, b12911
returned the same answer in every round; it differed from b11869 on 5 of 32.

### Settings tested without a gain

These experiments used the standard b12911 engine and its settings at the time.
The optional CUDA build above also changes how the server drafts and verifies tokens.

- FlashAttention on/off, and microbatches of 128, 256 and 512.
- MTP draft lengths 1, 6, 8 and 12, and confidence-gated drafting (`--spec-draft-p-min 0.5`).
- A q8_0 KV cache (`-ctk/-ctv q8_0`), `--backend-sampling` and `--poll 100`.
- Removing `maxLength`/`pattern` from the JSON schemas: time to first token was 407 ms with
  the app's schema and 437 ms with a bare one. Having a schema at all costs about 200 ms.

Validation after the upgrade: the full test suite passed, as did live text, image
description and embedding smoke checks. Test machine: RTX 4070 Laptop 8 GiB running at a
20 W power limit, so absolute times are pessimistic.

The reusable runner is [tools/benchmark_llama.py](../tools/benchmark_llama.py), and the
portable measurement record is [llama-benchmark.json](llama-benchmark.json). Both are
ordinary repository files, not ignored local metrics. Run from the repository root:

```sh
python tools/benchmark_llama.py \
  --binary /path/to/llama-server \
  --model /path/to/Qwen_Qwen3.5-4B-Q6_K.gguf \
  --mmproj /path/to/mmproj-Qwen_Qwen3.5-4B-f16.gguf \
  --output metrics/llama-run.jsonl --rounds 2 --cache-prompt
```

The runner starts and stops only its own servers and saves exact commands, model hash,
engine versions, GPU information, raw responses and timings. For comparisons, pass
`--variants variants.json`:

```json
[{"name": "baseline", "args": []},
 {"name": "candidate", "binary": "/path/to/other/llama-server", "args": []}]
```

Rounds alternate variant order. Close other GPU inference jobs first to avoid VRAM
contention. Omit `--cache-prompt` to measure cold prompts instead.

## Organizer accuracy and time

**Organizer measured on 2 December 2026 · local Qwen3.5-4B Q6_K · Linux laptop whose GPU was held at
20 W by its firmware, so model timings here are pessimistic**

## Four locations with pictures, scanned end to end

| Location | Files | Reasonable placements | Vague names fixed, clear names kept |
| --- | ---: | ---: | ---: |
| A real Downloads folder (7 software and dataset subfolders; 16 exact copies offered for the Trash) | 229 | **95.2 %** | 29 renamed (not graded) |
| A home Desktop (`~/Desktop`; receipts, a scanned form, screenshots, photos) | 62 | 93.5 % | 100 % (56 of 56) |
| A USB stick (mounted FAT volume; site photos, a scanned card, drawings) | 53 | 94.3 % | 100 % (52 of 52) |
| A student's Documents (`~/Documents`; look-alike courses, 5,500 files of software trees) | 56 | 92.9 % | 98.0 % (48 of 49) |

Pictures and PDFs without text are shown to the model. With the same code and pictures hidden
(names only), the three generated locations scored 71.9 % together; with pictures about 93 %.
The files were never moved, and no file inside an existing folder or a software folder was touched.

- **Downloads** is graded against a labelled reference. Eleven screenshots were moved to the
  group their picture shows once pictures became readable.
- **The generated locations** use sealed answer keys with the strict score below. Two keys
  were widened to accept a folder named after the organization its files come from.
- All four were used while tuning, so they are not independent tests.

A first Downloads preview read 228 files in about 6 minutes and grouped them in 4 to 8 minutes on
the capped GPU; an unchanged repeat makes no model requests.

## Other models on the same four locations

One run per model, 2 December 2026, empty caches, same code and settings.

| Model | Placements right (400 files) | Wrong moves | Vague names | VRAM after loading |
| --- | ---: | ---: | ---: | ---: |
| **Qwen3.5-4B Q6_K (shipped)** | **93.0 %** | 9 | 99.4 % | 5.2 GB |
| Qwen3.5-4B Q8_0 | 90.8 % | 9 | 99.4 % | 6.0 GB |
| Qwen3.5-4B Q5_K_M | 81.0 % | 9 | 96.9 % | 4.9 GB |
| Qwen3.5-4B Q4_K_M | 89.0 % | 20 | 99.4 % | 4.5 GB |
| Qwen3.5-9B Q4_K_S | 91.5 % | 10 | 97.5 % | 7.0 GB |

- The Q5_K_M judged the USB stick's top folder to be one unit, so that scan was refused. On
  the other three locations it scored 91.9 %.
- The same code has varied by six files on one location between runs. Only the Q4_K_M's
  wrong moves and that refused scan stand out.
- The prompts were tuned on the Q6_K, and scan times are not compared: the runs were hours
  apart on a laptop whose throttling varies.

## Folder check on heavy trees

| Selected folder | Result |
| --- | --- |
| A whole home folder (about 58 GB, software projects, datasets, game library) | 29 s, 32 model requests; every project, dataset, backup and app folder kept out |
| Documents with a 3,000-file game project and a 2,500-file `node_modules` tree | 7.6 s; both recognised as units |

A folder is judged from a bounded listing, never by walking all of its files. The home folder and
the standard folders are collections by operating-system fact; at most 200 folders are judged per scan.

## Generated folders with sealed answer keys

| Set | 1 December | 2 December (grouping stage re-run on saved descriptions) |
| --- | ---: | ---: |
| 19 folders from November, development (142 files) | 89.4 % | 89.4 % |
| 19 folders from November, test (149 files) | 75.8 % | 75.2 % |
| 6 folders generated on 1 December (84 files) | 75.0 % | **81.0 %** |
| A messy student Documents folder (54 files), on its first scan, before it was used for tuning | | 83.3 % (90.7 % counting grouping only) |

These scores are strict: a move counts only when its folder holds mostly that group and its
name contains an expected word. These folders informed changes, so none is an independent
test. The grouping stage for all 27 folders and Downloads took 16.6 minutes and 999 model
requests, down from 33 minutes and 1,497.

## Metadata inventory: 1,000,000 files

| Measured scope | Native workers | Median | Observed range |
| --- | ---: | ---: | ---: |
| Native executable + buffered JSONL output | 1 | **11.171 s** | 10.110–14.838 s |
| Native executable + buffered JSONL output | 4 | **5.221 s** | 5.187–10.266 s |
| Complete Python app inventory, 1M file cap | 1 | **26.233 s** | 22.159–29.974 s |

Three timed runs per row on **1,000 folders × 1,000 empty text files**.
Every native run returned one million file records with zero errors or skips;
every app run returned **1,000,000 unique inventory entries**.

Native-only timing includes process startup, traversal, metadata, and buffered JSONL
writing. The app timing also includes policy setup, parsing, inventory objects, and
sorting. Neither includes file contents or AI. Fixture creation, output validation,
and cleanup are outside the timers. Native output was checked after each run.

One native warm-up per worker configuration preceded timing; OS caches were not
flushed. The app run explicitly used `max_files=1_000_000`. Same machine as below;
source [`db8cb4e`](https://github.com/DJMike2/QuickFiles/commit/db8cb4e).
The generated million-file tree was removed after verification.

## Native inventory: 20,000 files

| Native workers | Median | Observed range |
| --- | ---: | ---: |
| **1** · Linux automatic default | **1.470 s** | 0.671–1.565 s |
| **4** · explicit override | **1.450 s** | 0.756–1.462 s |

- Seven timed runs per configuration, randomized order, after one warm-up each; `max_files=20000`.
- The tree held 100 folders × 200 text files; all 20,000 were returned in every run, with
  **zero skipped files and zero errors**.
- Timing covers process startup, policy checks, metadata parsing and sorting, not content
  reading or AI. Four workers brought little benefit on this fixture.

<details>
<summary><strong>Machine, method, and individual runs</strong></summary>

| Setting | Value |
| --- | --- |
| CPU / RAM | Intel Core i7-14700HX / approximately 31 GiB usable RAM |
| GPU | NVIDIA GeForce RTX 4070 Laptop GPU, 8 GiB VRAM; CUDA |
| System | Linux x86-64, ext4; NVIDIA driver 595.99.02 |
| Local engine | llama.cpp `b11869` |
| Model | Qwen3.5-4B Q6_K; no vision or embedding model used by the organizer |
| Generation | Temperature 0; 8,192-token context shared by 4 parallel slots; MTP speculative decoding |
| Source | Working tree of `fix/organizer-pipeline-repair` on 1 December 2026 (not yet committed) |
| GPU power | 20 W cap reported by the driver (firmware), well below the GPU's normal limit |

| Downloads run | Model requests | Reasonable | Wrong moves |
| --- | ---: | ---: | ---: |
| 1 | 393 | 94.3 % | 3 |
| 2 | grouping only (descriptions cached) | 93.9 % | 2 |
| 3 | 230 descriptions + grouping | 93.9 % | 6 |
| 4 | grouping only | 93.9 % | 4 |
| 5 | grouping only | 93.5 % | 6 |

Runs used successive versions from the same day; run 5 is the current code.

Raw inputs, full model traces, and reproduction runners stay in local benchmark storage.
The tables report aggregate results only. Hardware, files, power state, and cache
conditions affect timings; the measured first-preview cost remains visible above.

</details>
