#pragma once

#include <cuda_runtime.h>
#include <math_constants.h>
#include <climits>

// Reduce a row in two bounded passes. Keep the lowest token ID on a tie,
// including ties between tiles. NaNs cannot displace a numeric score.
namespace qf {
constexpr int tile_size = 1024;
constexpr int width = 98304;
constexpr int tiles = width / tile_size;
struct Winner {
    float score;
    int id;
};

__device__ __forceinline__ Winner better(Winner a, Winner b) {
    return b.score > a.score || (b.score == a.score && b.id < a.id) ? b : a;
}

__device__ __forceinline__ Winner warp_best(Winner a) {
#pragma unroll
    for (int shift = 16; shift; shift /= 2) {
        Winner b = {__shfl_down_sync(0xffffffff, a.score, shift),
                    __shfl_down_sync(0xffffffff, a.id, shift)};
        a = better(a, b);
    }
    return a;
}

template<int warps>
__device__ __forceinline__ Winner block_best(Winner a) {
    __shared__ Winner best[warps];
    a = warp_best(a);
    const int tid = threadIdx.x;
    if (tid % 32 == 0) best[tid / 32] = a;
    __syncthreads();
    if (tid < 32) {
        a = tid < warps ? best[tid] : Winner{-CUDART_INF_F, INT_MAX};
        a = warp_best(a);
    }
    return a;
}

static __global__ void reduce_tiles(const float * scores, Winner * partial) {
    const int row = blockIdx.y;
    const int i = blockIdx.x * tile_size + threadIdx.x * 4;
    const float4 v = *reinterpret_cast<const float4 *>(scores + row * width + i);
    Winner best = {-CUDART_INF_F, INT_MAX};
    best = better(best, {v.x, i});
    best = better(best, {v.y, i + 1});
    best = better(best, {v.z, i + 2});
    best = better(best, {v.w, i + 3});
    best = block_best<8>(best);
    if (threadIdx.x == 0) partial[row * tiles + blockIdx.x] = best;
}

static __global__ void reduce_rows(const Winner * partial, int * output) {
    const Winner best = block_best<tiles / 32>(partial[blockIdx.x * tiles + threadIdx.x]);
    if (threadIdx.x == 0) output[blockIdx.x] = best.id == INT_MAX ? 0 : best.id;
}

inline void select(cudaStream_t stream, const float * scores, Winner * partial, int * ids, int rows) {
    reduce_tiles<<<dim3(tiles, rows), tile_size / 4, 0, stream>>>(scores, partial);
    reduce_rows<<<rows, tiles, 0, stream>>>(partial, ids);
}
} // namespace qf
