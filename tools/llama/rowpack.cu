#include "rowpack.h"
#include "ggml-backend-impl.h"
#include "ggml-cuda/common.cuh"
#include <algorithm>
#include <cmath>

// A warp examines eight coalesced strips. The third score is an upper bound
// on every entry we omit from this tile, including those tied for second.
static __device__ float warp_max(float x) {
    for (int mask = 16; mask; mask >>= 1)
        x = fmaxf(x, __shfl_xor_sync(0xffffffffu, x, mask));
    return x;
}

static __global__ void select_tiles(const float * input, float * backup, PackedRows::Tile * tiles, int n, int groups) {
    const int group = (blockIdx.x * blockDim.x + threadIdx.x) / 32;
    const int lane = threadIdx.x % 32;
    const int row = blockIdx.y;
    // Spread nearby token IDs over eight different tiles. Coalesced reads
    // and writes, then one shared-memory transpose. Padding avoids bank conflicts.
    __shared__ float scores[8][8][33];
    const int warp = threadIdx.x / 32;
    #pragma unroll
    for (int j = 0; j < 8; ++j) {
        const int i = ((8*j + warp)*gridDim.x + blockIdx.x)*32 + lane;
        if (i < n) {
            const float v = input[row*n+i];
            backup[row*n+i] = v;
            scores[j][warp][lane] = v;
        }
    }
    __syncthreads();
    const int offset = lane * 8 + warp;
    float a = -INFINITY, b = -INFINITY, c = -INFINITY;
    int ia = -1, ib = -1;
    bool bad = false;
    #pragma unroll
    for (int j = 0; j < 8; ++j) {
        const int i = ((8*j + offset/32)*gridDim.x + blockIdx.x)*32 + offset%32;
        if (i >= n) continue;
        const float v = scores[j][offset/32][offset%32];
        bad |= (__float_as_uint(v) & 0x7f800000u) == 0x7f800000u;
        if (v > a) {
            c = b; b = a; ib = ia; a = v; ia = i;
        } else if (v > b) {
            c = b; b = v; ib = i;
        } else {
            c = fmaxf(c, v);
        }
    }
    const float first = warp_max(a);
    const int winner = __ffs(__ballot_sync(0xffffffffu, a == first)) - 1;
    const int first_id = __shfl_sync(0xffffffffu, ia, winner);
    if (lane == winner) { a = b; ia = ib; b = c; }
    const float second = warp_max(a);
    const int runner = __ffs(__ballot_sync(0xffffffffu, a == second)) - 1;
    const int second_id = __shfl_sync(0xffffffffu, ia, runner);
    const float bound = warp_max(lane == runner ? b : a);
    const bool invalid = __any_sync(0xffffffffu, bad);
    if (!lane)
        tiles[row*groups + group] = {first, second, invalid ? INFINITY : bound, first_id, second_id};
}

PackedRows::~PackedRows() {
    if (backup) cudaFree(backup);
    if (device_tiles) cudaFree(device_tiles);
    if (host_tiles) cudaFreeHost(host_tiles);
}

bool PackedRows::submit(ggml_backend_t backend, const ggml_tensor * tensor, int n, int rows) {
    if (disabled || n != 248320 || rows < 1 || rows > capacity ||
        tensor->type != GGML_TYPE_F32 || !ggml_is_contiguous(tensor) ||
        tensor->ne[0] != n || ggml_nelements(tensor) != n*rows || !ggml_backend_is_cuda(backend)) return false;
    auto * ctx = static_cast<ggml_backend_cuda_context *>(backend->context);
    int current;
    if (cudaGetDevice(&current) != cudaSuccess || current != ctx->device || !tensor->buffer ||
        ggml_backend_buffer_get_type(tensor->buffer) != ggml_backend_cuda_buffer_type(current)) return false;
    cudaStream_t stream = ctx->streams[current][ctx->curr_stream_no];
    if (!stream) return false;

    const int groups = 8*((n+2047)/2048);
    if (!backup) {
        width = n;
        device = current;
        if (cudaMalloc(&backup, capacity*n*sizeof(float)) != cudaSuccess ||
            cudaMalloc(&device_tiles, capacity*groups*sizeof(Tile)) != cudaSuccess ||
            cudaMallocHost(&host_tiles, capacity*groups*sizeof(Tile)) != cudaSuccess) {
            cudaGetLastError();
            if (backup) { cudaFree(backup); backup = nullptr; }
            if (device_tiles) { cudaFree(device_tiles); device_tiles = nullptr; }
            disabled = true;
            return false;
        }
    }
    if (width != n || current != device) return false;
    select_tiles<<<dim3((groups+7)/8, rows), 256, 0, stream>>>(
        static_cast<const float *>(tensor->data), backup, device_tiles, n, groups);
    if (cudaGetLastError() != cudaSuccess) return false;
    if (cudaMemcpyAsync(host_tiles, device_tiles, rows*groups*sizeof(Tile), cudaMemcpyDeviceToHost, stream) != cudaSuccess)
        return false;
    for (int i = 0; i < rows; ++i) {
        mapping[i] = i;
        restored[i] = false;
    }
    count = rows;
    ready = false;
    return true;
}

void PackedRows::restore(float * output, int row) {
    GGML_ASSERT(row >= 0 && row < count);
    if (restored[row]) return;
    GGML_ASSERT(cudaMemcpy(output + row*width, backup + mapping[row]*width,
                           width*sizeof(float), cudaMemcpyDeviceToHost) == cudaSuccess);
    restored[row] = true;
}

bool PackedRows::top(int row, int k, std::vector<llama_token_data> & out) {
    if (row < 0 || row >= count || restored[row] || k < 1 || k > 128) return false;
    const int groups = 8*((width+2047)/2048);
    const Tile * tiles = host_tiles + mapping[row]*groups;
    float bound = -INFINITY;
    out.clear();
    out.reserve(2*groups);
    for (int i = 0; i < groups; ++i) {
        const Tile & t = tiles[i];
        bound = std::max(bound, t.bound);
        out.push_back({t.first_id, t.first, 0});
        out.push_back({t.second_id, t.second, 0});
    }
    if (!std::isfinite(bound)) return false;
    std::partial_sort(out.begin(), out.begin()+k+1, out.end(),
                      [](const auto & a, const auto & b) { return a.logit > b.logit; });
    if (out[k].logit <= bound) return false;
    for (int i = 0; i < k; ++i)
        if (out[i].logit == out[i+1].logit) return false;
    out.resize(k);
    return true;
}
