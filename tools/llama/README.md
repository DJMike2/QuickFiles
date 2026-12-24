# Optional CUDA server

QuickFiles can run a local build of [llama.cpp b12911](https://github.com/ggml-org/llama.cpp/tree/30b900181be8193ff2e5267a28e9259eba5d1b0c) for Qwen3.5-4B Q6_K. It changes how the server proposes and verifies tokens. It keeps the original model weights, prompts and thread counts.

## Build and run

Use a Linux development checkout with the [QuickFiles window and core built](../../README.md#development). Run **Setup AI** once so the standard engine, model and projector are available.

You need Python 3.12+, GNU patch, CMake 3.24+, a C++17 compiler and the CUDA toolkit. Build on the GPU that will run the server. The custom matrix kernels target NVIDIA compute capability 8.x.

```sh
python tools/llama/build.py
```

The script verifies the upstream archive and builds in a new directory under `build/llama/`. The warning about missing web UI assets is expected. QuickFiles uses the local API, so the build skips the browser interface.

Use the printed absolute server path in the shell that starts QuickFiles.

```sh
export QUICKFILES_CUDA_SERVER="/absolute/path/to/bin/llama-server"
python -m tools.llama.check
build/ui/quickfiles
```

The check starts the server, sends synthetic file, image and grouping requests and checks that QuickFiles used the requested executable. It never scans a folder or applies a plan.

- If nvcc requires a different host compiler, set `CUDAHOSTCXX` before building. For example, CUDA 12.0 can use `CUDAHOSTCXX=g++-12`.
- Use `--archive PATH` for a downloaded copy of the pinned source archive. The same checksum applies.
- `--jobs` controls compilation only. The default is two compiler jobs.

## Switch back

Close QuickFiles, run `unset QUICKFILES_CUDA_SERVER` and restart. You can delete an unused build directory after the server exits. Setup AI's files stay in place.

Only point the variable at a trusted build. QuickFiles tries the local server for CUDA chat requests, then the installed GPU and CPU servers on startup failure. Embeddings use the installed engine. A failure during a request still surfaces to the caller.

## What changes

| Area | Behavior |
| --- | --- |
| [Tokenizer](tokenizer.patch) | Skip vocabulary construction during memory estimation. Reuse an exact text segment once within ten seconds, with at most eight entries per vocabulary. |
| [Sampling](sampling.patch) | Copy candidate scores to the host. Keep the full scores available for ties, uncertain rankings and other sampling settings. |
| [Drafts](drafts.patch) | Reuse matching text prefixes. Eligible file requests propose up to eight tokens alone or seven per file in a batch. The target model verifies every proposal. |
| [CUDA](matrix.patch) | Specialize dense Q6_K and Q8_0 projections and fuse compatible gate, up and SwiGLU operations. Other shapes retain GGML's normal dispatch. |

The chat server also handles search. Specialized file drafts require greedy sampling and the file description schema. Text can differ across engines and batch orders. Review the proposed names and destinations before applying them. Each local build has a separate organizer cache key.

The [upstream MIT license](LICENSE) covers the llama.cpp and GGML code used here.
