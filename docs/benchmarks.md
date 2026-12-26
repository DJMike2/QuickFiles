# Measured performance

[Organizer guide](organizer-process.md) · [Setup](../README.md#get-started)

These results describe specific builds, datasets and hardware. The tests below measure
different workloads. Compare columns within a table, especially when file counts differ.

## Downloads preview, 24 December 2026

**10m 14s → 3m 39s** on 308 files, including 111 PDFs. The second run took **64.3% less time**.
The combined build used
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
file preparation. No changes were applied. With one run per build and several changes
together, this comparison cannot isolate the gain from any single change.

Both runs processed the same 272 description inputs, including 66 images,
and agreed on all 25 duplicates. Of the 259 files both runs proposed moving,
207 had the same destination. There were no independent labels for placement quality.

## llama.cpp tuning, 1 December 2026

The upgrade from b11869 to **b12911** used Qwen3.5-4B Q6_K, an 8,192-token
context, four slots and a three-token MTP draft. Both versions used the same
prompts, sampling settings, model weights and quantization.

### Organizer on a real Downloads folder

Each engine ran the 1 December organizer on the same 245 loose files with empty caches
and identical flags. This version predates pictures, renaming and duplicate detection.
Files were never moved.

| Stage | b11869 | b12911 | Change |
| --- | ---: | ---: | ---: |
| **Whole preview** | **610 s** | **525 s** | **−14%** |
| Folder check | 16 s | 10 s | |
| Reading files (no model) | 23 s | 24 s | |
| File descriptions | 218 s | 210 s | −4% |
| Grouping | 353 s | 281 s | −20% |
| Model calls (errors) | 538 (0) | 537 (0) | |
| Reasonable placements | 94.7% | 96.7% | |

Each engine ran once, old engine first. Grouping accounted for 72 seconds of the
85-second difference. Two runs are insufficient to establish a change in accuracy.

### Synthetic file-description workload

Each engine ran four rounds in alternating order with a warm server, prompt caching
and eight requests per condition. Throughput includes prompt processing and request
overhead. The four-request figure combines output from all four requests.

| Output tokens per second (median of 4 rounds) | b11869 | b12911 | Change |
| --- | ---: | ---: | ---: |
| One request at a time | 14.86 | 18.74 | +26% (faster in 4/4 rounds) |
| Four concurrent requests | 53.54 | 61.65 | +15% (faster in 4/4 rounds) |

All 128 responses passed the application's output validation. One at a time, b12911
returned the same answer in every round. Its answers differed from b11869 on 5 of 32 requests.

### Settings tested without a gain

These experiments used the standard b12911 engine and its settings at the time.
The optional CUDA build above also changes how the server drafts and verifies tokens.

- FlashAttention on/off, and microbatches of 128, 256 and 512.
- MTP draft lengths 1, 6, 8 and 12, and confidence-gated drafting (`--spec-draft-p-min 0.5`).
- A q8_0 KV cache (`-ctk/-ctv q8_0`), `--backend-sampling` and `--poll 100`.
- Removing `maxLength` and `pattern` from JSON schemas. Time to first token was 407 ms
  with the app's schema and 437 ms with a bare schema. The measured schema overhead
  was about 200 ms in this setup.

The test machine had an RTX 4070 Laptop GPU with 8 GiB of memory and a 20 W power
limit. The test suite and live text, image and embedding checks passed after the upgrade.

### Run the synthetic comparison

Use the [benchmark runner](../tools/benchmark_llama.py) from a built checkout with
Python 3.11+, working `nvidia-smi` and local model files. The runner uses the settings
and prompts in that checkout. The [December measurement record](llama-benchmark.json)
documents the original configuration.

Close other GPU inference jobs. Use a fresh output filename for each run.

```sh
python tools/benchmark_llama.py \
  --binary /path/to/llama-server \
  --model /path/to/Qwen_Qwen3.5-4B-Q6_K.gguf \
  --mmproj /path/to/mmproj-Qwen_Qwen3.5-4B-f16.gguf \
  --output metrics/llama-run.jsonl --rounds 4 --cache-prompt
```

The runner starts and stops its own servers and records commands, model hash, engine
versions, GPU details, responses and timings. To compare two servers, add
`--variants variants.json` to the command and save this array in `variants.json`.

```json
[
  {"name": "baseline", "args": []},
  {"name": "candidate", "binary": "/path/to/other/llama-server", "args": []}
]
```

The baseline uses `--binary`. Rounds alternate variant order. Omit `--cache-prompt`
to disable prompt caching.

For the [optional CUDA server](../tools/llama/README.md), use
`"args": ["--spec-draft-n-max", "8"]` on that variant to enable its extended file drafts.
When comparing organizer previews in the app, use different binary paths or empty caches.
The organizer cache key includes the configured server path, so replacing the binary
in place can reuse earlier results.

## Organizer accuracy and time

Tests on 2 December 2026 used local Qwen3.5-4B Q6_K on a Linux laptop with a 20 W
GPU limit. All four locations informed tuning, so these scores reflect development data.

### Four locations with pictures, scanned end to end

| Location | Files | Reasonable placements | Vague names fixed, clear names kept |
| --- | ---: | ---: | ---: |
| Downloads with 7 software and dataset subfolders and 16 duplicate candidates | 229 | **95.2%** | 29 renamed (not graded) |
| Home Desktop with receipts, a scanned form, screenshots and photos | 62 | 93.5% | 100% (56 of 56) |
| FAT USB stick with site photos, a scanned card and drawings | 53 | 94.3% | 100% (52 of 52) |
| Student’s Documents with similar courses and 5,500 files in software folders | 56 | 92.9% | 98.0% (48 of 49) |

Across the three generated locations, the score rose from **71.9%** with filenames alone
to **about 93%** with pictures and scanned pages visible. All runs stopped at the preview.

- **Downloads** is graded against a labelled reference. Once images were visible, the
  preview placed eleven screenshots in groups matching their contents.
- **The generated locations** use sealed answer keys with the strict score below. Two keys
  were widened to accept a folder named after the organization its files come from.

A first Downloads preview read 228 files in about 6 minutes and grouped them in 4 to 8 minutes on
the capped GPU. An unchanged repeat made no model requests.

### Other models on the same four locations

Each model ran once with empty caches and the same code and settings. The placement
score covers all 400 files. The wrong-move count covers incorrect proposed moves only.
A file left in place can miss the expected placement without counting as a wrong move.

| Model | Placements right (400 files) | Wrong moves | Vague names | VRAM after loading |
| --- | ---: | ---: | ---: | ---: |
| **Qwen3.5-4B Q6_K (shipped)** | **93.0%** | 9 | 99.4% | 5.2 GB |
| Qwen3.5-4B Q8_0 | 90.8% | 9 | 99.4% | 6.0 GB |
| Qwen3.5-4B Q5_K_M | 81.0% | 9 | 96.9% | 4.9 GB |
| Qwen3.5-4B Q4_K_M | 89.0% | 20 | 99.4% | 4.5 GB |
| Qwen3.5-9B Q4_K_S | 91.5% | 10 | 97.5% | 7.0 GB |

- The Q5_K_M judged the USB stick's top folder to be one unit, so that scan was refused. On
  the other three locations it scored 91.9%.
- The same code has varied by six files on one location between runs. Only the Q4_K_M's
  wrong moves and that refused scan stand out.
- Prompts were tuned on Q6_K. The runs were hours apart with varying thermal throttling,
  so scan times are omitted.

### Folder check on heavy trees

| Selected folder | Result |
| --- | --- |
| A whole home folder (about 58 GB, software projects, datasets, game library) | 29 s and 32 model requests. Projects, datasets, backups and apps stayed intact. |
| Documents with a 3,000-file game project and a 2,500-file `node_modules` tree | 7.6 s. Both recognized as units. |

The survey uses a sample of names and bounded recursive counts. It recognizes home and
standard folders as collections and considers up to 200 subfolders per scan.

### Generated folders with sealed answer keys

| Set | 1 December | 2 December (grouping stage re-run on saved descriptions) |
| --- | ---: | ---: |
| 19 folders from November, development (142 files) | 89.4% | 89.4% |
| 19 folders from November, test (149 files) | 75.8% | 75.2% |
| 6 folders generated on 1 December (84 files) | 75.0% | **81.0%** |
| A messy student Documents folder (54 files), on its first scan, before it was used for tuning | | 83.3% (90.7% counting grouping only) |

A move counts only when its folder holds mostly that group and its
name contains an expected word. These folders informed changes, so none is an independent
test. The grouping stage for all 27 folders and Downloads took 16.6 minutes and 999 model
requests, down from 33 minutes and 1,497.

## Metadata inventory, 1,000,000 files

| Measured scope | Native workers | Median | Observed range |
| --- | ---: | ---: | ---: |
| Native executable + buffered JSONL output | 1 | **11.171 s** | 10.110–14.838 s |
| Native executable + buffered JSONL output | 4 | **5.221 s** | 5.187–10.266 s |
| Complete Python app inventory, 1M file cap | 1 | **26.233 s** | 22.159–29.974 s |

Three timed runs per row on **1,000 folders × 1,000 empty text files**.
Every native run returned one million file records with zero errors or skips.
Every app run returned **1,000,000 unique inventory entries**.

Native-only timing includes process startup, traversal, metadata, and buffered JSONL
writing. The app timing also includes policy setup, parsing, inventory objects, and
sorting. Neither includes file contents or AI. Fixture creation, output validation,
and cleanup are outside the timers. Native output was checked after each run.

One native warm-up per worker configuration preceded timing. OS caches were left in
place. The app run used `max_files=1_000_000` on the machine below at commit
[`db8cb4e`](https://github.com/DJMike2/QuickFiles/commit/db8cb4e).
The generated million-file tree was removed after verification.

## Native inventory, 20,000 files

| Native workers | Median | Observed range |
| --- | ---: | ---: |
| **1** · Linux automatic default | **1.470 s** | 0.671–1.565 s |
| **4** · explicit override | **1.450 s** | 0.756–1.462 s |

- Seven timed runs per configuration in randomized order after one warm-up each (`max_files=20000`).
- The tree held 100 folders × 200 text files. Every run returned all 20,000 with
  **zero skipped files and zero errors**.
- Timing covers process startup, policy checks, metadata parsing and sorting. It excludes
  content reading and AI. Four workers brought little benefit on this fixture.

<details>
<summary><strong>Test machine and earlier Downloads runs from 1 December</strong></summary>

| Setting | Value |
| --- | --- |
| CPU / RAM | Intel Core i7-14700HX / approximately 31 GiB usable RAM |
| GPU | NVIDIA GeForce RTX 4070 Laptop GPU, 8 GiB VRAM, CUDA |
| System | Linux x86-64, ext4, NVIDIA driver 595.99.02 |
| Local engine | llama.cpp `b11869` |
| Model | Qwen3.5-4B Q6_K without vision or embeddings in this organizer build |
| Generation | Temperature 0, 8,192-token context shared by 4 parallel slots, MTP speculative decoding |
| Source | Uncommitted snapshot of `fix/organizer-pipeline-repair` on 1 December 2026 |
| GPU power | 20 W cap reported by the driver (firmware), well below the GPU's normal limit |

| Downloads run | Model requests | Reasonable | Wrong moves |
| --- | ---: | ---: | ---: |
| 1 | 393 | 94.3% | 3 |
| 2 | grouping only (descriptions cached) | 93.9% | 2 |
| 3 | 230 descriptions + grouping | 93.9% | 6 |
| 4 | grouping only | 93.9% | 4 |
| 5 | grouping only | 93.5% | 6 |

These five Downloads runs used successive development builds on 1 December 2026.
Run 5 was the last build in that series.

The original Downloads files, model traces and inventory fixtures are private. The
public synthetic runner above uses its own sample descriptions.

</details>
