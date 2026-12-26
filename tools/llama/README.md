# Build the optional QuickFiles inference server

QuickFiles uses one set of patches against [llama.cpp b12911](https://github.com/ggml-org/llama.cpp/tree/30b900181be8193ff2e5267a28e9259eba5d1b0c).
Each build targets one backend. It uses the same Qwen3.5-4B Q6_K weights, image projector, prompts and inference thread count as **Setup AI**.

[Windows, Linux and macOS benchmarks](../../docs/benchmarks.md#portable-inference-26-december-2026) · [Repeat the comparison](#repeat-the-benchmarks)

| Machine | Build | App behavior |
| --- | --- | --- |
| Windows or Linux with compatible NVIDIA GPU | `--backend cuda` | Up to four slots, depending on available hardware |
| Apple silicon, native arm64 | `--backend metal` | Metal with embedded shaders, one slot |
| Intel Mac or CPU-only Windows or Linux | `--backend cpu` | CPU inference, one slot |

## Build

Start in a [QuickFiles development checkout](../../README.md#development) with its Python environment activated.
Run **Setup AI** once to install the standard engine, model and projector.
Use Python 3.12+, Git, CMake 3.24+ and a C++17 compiler. The x64 build uses AVX2 and BMI2.

**Windows** — Use an x64 Visual Studio 2022 developer shell with the C++ workload and Ninja.
For CUDA, install a compatible toolkit including cuBLAS and NVML development headers. The builder copies the matching runtime DLLs next to the server.

```powershell
$env:CMAKE_GENERATOR = "Ninja"
python tools/llama/build.py --backend cuda
```

**Linux** — Use GCC or Clang. For CUDA, install the toolkit and choose a compatible host compiler with `CUDAHOSTCXX` if needed.

```sh
python tools/llama/build.py --backend cuda
```

On either platform use `--backend cpu` for a CPU build. CUDA defaults to the build machine's GPU. Use `--arch 89` for a specific target such as the RTX 4070 Ti.

**macOS** — Use Apple Clang and a native terminal. The default is Metal on Apple silicon and CPU on Intel.

```sh
python tools/llama/build.py
```

The script checks the source archive's SHA-256, applies the patches, builds the server under `build/llama/` and runs it with `--version`. Each run creates a separate output directory. Keep the whole `bin` folder together.

- `--archive PATH` reuses a downloaded source archive with the same checksum.
- `--jobs N` sets compiler parallelism only. The default is two.

## Verify and run

Set the variable to the **absolute executable path** printed by the builder. Launch QuickFiles from the same shell so it inherits the variable. Only use builds you trust.

```powershell
$env:QUICKFILES_LLAMA_SERVER = "C:\path\to\bin\llama-server.exe"
python -m tools.llama.check
.\build\ui\quickfiles.exe
```

```sh
export QUICKFILES_LLAMA_SERVER="/path/to/bin/llama-server"
python -m tools.llama.check
build/ui/quickfiles
```

The check sends synthetic text, image and grouping requests. It fails if QuickFiles started a fallback executable. It never scans a folder or applies changes.

The override follows the app's hardware selection. A CPU build is used when the app selects CPU. Vulkan and embeddings keep the installed engines. The legacy `QUICKFILES_CUDA_SERVER` variable still works for CUDA when the new variable is unset.

If startup fails, QuickFiles tries the installed GPU engine where applicable, then the installed CPU engine. Errors during a request go back to the caller. To return to the standard setup, close QuickFiles, clear both variables or open a fresh shell, and restart.

## What the patches change

| Area | Behavior |
| --- | --- |
| [Tokenizer](tokenizer.patch) | Skip vocabulary construction during memory estimation. Reuse exact text segments briefly. |
| [Sampling](sampling.patch) | Share synchronization and candidate selection. CUDA can transfer compact scores, retaining full rows for ties and unsupported settings. |
| [Drafts](drafts.patch) | Reuse matching text prefixes. Eligible CUDA file descriptions can propose up to eight tokens alone or seven per file in a batch. The target verifies every proposal. CPU and Metal retain normal draft depth. |
| [CUDA matrix kernels](matrix.patch) | Specialize compatible Q6_K and Q8_0 operations on compute capability 8.x. Other shapes and devices retain GGML dispatch. |

The chat server also handles search. Text can vary across engines and batch orders. Review names and destinations before applying a plan.

## Repeat the benchmarks

The [runner](../benchmark_llama.py) uses eight synthetic descriptions. It starts its own servers and reverses the order each round. Close other inference jobs first. Use a fresh output filename for each comparison. The JSONL and accompanying logs contain local paths and model responses.

### Windows CUDA

After setting `QUICKFILES_LLAMA_SERVER` as above, run this in PowerShell from the repository root. It compares Setup AI with the portable build at one and four concurrent requests.

```powershell
$data = Join-Path $env:APPDATA "DesktopOrganizerAI"
$variants = @(
    @{ name = "installed"; args = @() }
    @{ name = "portable"; binary = $env:QUICKFILES_LLAMA_SERVER; args = @("--spec-draft-n-max", "8") }
)
$json = ConvertTo-Json -InputObject $variants -Depth 3
[IO.File]::WriteAllText((Join-Path $PWD "build/variants.json"), $json)
python tools/benchmark_llama.py --backend cuda --cache-prompt --rounds 8 `
  --binary "$data/bin/gpu/llama-server.exe" --variants build/variants.json `
  --model "$data/models/Qwen_Qwen3.5-4B-Q6_K.gguf" `
  --mmproj "$data/models/mmproj-Qwen_Qwen3.5-4B-f16.gguf" `
  --output build/cuda.jsonl
```

For the Windows CPU comparison, use the portable CPU executable, `--backend cpu`, `--rounds 2` and `bin/cpu/llama-server.exe`. Set the portable variant's `args` to `@()` and regenerate the JSON. The CPU test runs one request at a time.

### Physical Apple silicon Mac

Use an arm64 terminal and the Metal server. The example uses the default Setup AI model folder.
The [variant settings](metal-variants.json) run the same binary with CPU-only inference and then Metal. Use several rounds to account for changes in temperature and system load.

```sh
MODELS="$HOME/Library/Application Support/DesktopOrganizerAI/models"
export LLAMA_ARG_LOG_VERBOSITY=4
python tools/benchmark_llama.py --backend metal --cache-prompt --rounds 4 \
  --binary "$QUICKFILES_LLAMA_SERVER" --variants tools/llama/metal-variants.json \
  --model "$MODELS/Qwen_Qwen3.5-4B-Q6_K.gguf" \
  --mmproj "$MODELS/mmproj-Qwen_Qwen3.5-4B-f16.gguf" \
  --output build/mac.jsonl
grep 'offloaded .* layers to GPU' build/mac-*.log
```

The CPU logs should show zero GPU layers. Check the Metal logs for a positive layer count.
Compare the median `elapsed_seconds` for each variant. The rate `completion_tokens_per_second` includes prompt processing.

### Compatibility checks

Run `python -m unittest discover -s tools/llama` for offline checks.
The [native workflow](../../.github/workflows/inference.yml) builds each target and requests a small completion on relevant pull requests.
The manual `qwen` option downloads about 4.5 GB per runner and reports one timed batch per backend in the job summary. On Apple silicon it checks that the CPU run offloaded zero layers and that Metal actually used the GPU. Hosted Mac timings reflect virtual hardware.

The upstream llama.cpp and GGML code is covered by the [MIT license](LICENSE).
