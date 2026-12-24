#pragma once
// Read standard Q6_K blocks. Two physical warps each handle two of GGML's
// four interleaved K sequences, with two private slots per warp.
#include "unary.cuh"

namespace q6 {

constexpr int pitch = mmq_few_sram_stride(GGML_TYPE_Q6_K, 1);
constexpr int stage = 16 * pitch;
static_assert(pitch == 240 && mmq_few_nchunks(GGML_TYPE_Q6_K, 1) == 14);

#if defined(CP_ASYNC_AVAILABLE)
template <int U> __device__ __forceinline__ void stage_rows(const char *tile, char *slot, int unit) {
    // 210 bytes plus up to 14 bytes of leading alignment fit in 14 chunks.
    // Both boundaries of the complete 16-row tile are 16-byte aligned.
#pragma unroll
    for (int i = threadIdx.x; i < 16 * 14; i += 32) {
        int row = i / 14;
        int offset = (row * U + unit) * 210;
        cp_async_cg_16<0>(ggml_cuda_cvta_generic_to_shared(slot) + row * pitch + 16 * (i % 14),
                          tile + (offset & ~15) + 16 * (i % 14));
    }
    cp_async_commit_group();
}
#endif

template <int G, int U, int Unroll>
__global__ void direct_q6(const char *x, const int4 *y, float *dst, int rows, int cols) {
#if defined(CP_ASYNC_AVAILABLE)
    const int id = blockIdx.x;
    const int warp = threadIdx.y, lane = threadIdx.x, r = lane / 4;
    const char *source = x + id * 16 * U * 210;
    __shared__ __align__(16) char storage[2][2 * stage];
    char *ring = storage[threadIdx.y];
    float left[G][4] = {}, right[G][4] = {};
    mmq_few_y_frag frag[G];
    auto load = [&](int unit) {
#pragma unroll
        for (int c = 0; c < G; ++c)
            mmq_few_load_y(frag[c], y + (unit * G + c) * MMQ_FEW_Q8_1_INT4);
    };
    ggml_cuda_pdl_sync();
    stage_rows<U>(source, ring, warp);
    load(warp);
#pragma unroll Unroll
    for (int it = 0; it < U / 2; ++it) {
        int unit = warp + 2 * it;
        if (it + 1 < U / 2)
            stage_rows<U>(source, ring + (1 - it % 2) * stage, unit + 2);
        else
            cp_async_commit_group();
        cp_async_wait_group<1>();
        ggml_cuda_syncwarp();
        // Row r and r+8 have the same byte offset for the 2560-wide input.
        const char *a = ring + (it % 2) * stage + r * pitch + ((210 * (r * U + unit)) & 15);
        const char *const xr[2] = {a, a + 8 * pitch};
        if (it % 2)
            mmq_few_vec_dot_q6_K(xr, frag, right);
        else
            mmq_few_vec_dot_q6_K(xr, frag, left);
        if (it + 1 < U / 2)
            load(unit + 2);
        ggml_cuda_syncwarp();
    }
    cp_async_wait_all();
    ggml_cuda_pdl_lc();
    // Each warp has finished reading its own two slots before reusing
    // that space. One synchronization makes all four partials visible.
    using Parts = float[2][G][4][32];
    auto parts = [](char *p) { return reinterpret_cast<Parts *>(p); };
    if (threadIdx.y) {
        auto &out = *parts(ring);
#pragma unroll
        for (int c = 0; c < G; ++c) {
#pragma unroll
            for (int l = 0; l < 4; ++l) {
                out[0][c][l][lane] = left[c][l];
                out[1][c][l][lane] = right[c][l];
            }
        }
    }
    __syncthreads();
    if (threadIdx.y)
        return;
#pragma unroll
    for (int c = 0; c < G; ++c) {
#pragma unroll
        for (int l = 0; l < 4; ++l) {
            auto read = [&](int w, int a) { return (*parts(storage[w]))[a][c][l][lane]; };
            float v = left[c][l] + read(1, 0) + right[c][l] + read(1, 1);
            int col = 8 * c + tile<16, 8, int>::get_j(l);
            if (col < cols)
                dst[col * rows + 16 * id + tile<16, 8, int>::get_i(l)] = v;
        }
    }
#endif
}

// Alternate gate and up tiles in each warp to reuse the input fragments.
template <int G>
__global__ void reuse_q6(const char *gate, const int4 *y, float *dst, int rows, int cols, const char *up) {
#if defined(CP_ASYNC_AVAILABLE)
    constexpr int U = 10;
    const int id = blockIdx.x, warp = threadIdx.y, lane = threadIdx.x, r = lane / 4;
    __shared__ __align__(16) char storage[4][2 * stage];
    char *ring = storage[warp];
    float sums[2][G][4] = {};
    gate += id * 16 * U * 210;
    up += id * 16 * U * 210;
    ggml_cuda_pdl_sync();
    stage_rows<U>(gate, ring, warp);
#pragma unroll 1
    for (int unit = warp; unit < U; unit += 4) {
        mmq_few_y_frag frag[G];
#pragma unroll
        for (int c = 0; c < G; ++c)
            mmq_few_load_y(frag[c], y + (unit * G + c) * MMQ_FEW_Q8_1_INT4);
#pragma unroll
        for (int j = 0; j < 2; ++j) {
            if (j == 0)
                stage_rows<U>(up, ring + stage, unit);
            else if (unit + 4 < U)
                stage_rows<U>(gate, ring, unit + 4);
            else
                cp_async_commit_group();
            cp_async_wait_group<1>();
            ggml_cuda_syncwarp();
            const char *a = ring + j * stage + r * pitch + ((210 * (r * U + unit)) & 15);
            const char *const xr[2] = {a, a + 8 * pitch};
            mmq_few_vec_dot_q6_K(xr, frag, sums[j]);
            ggml_cuda_syncwarp();
        }
    }
    cp_async_wait_all();
    ggml_cuda_pdl_lc();
    using Parts = float[2][G][4][32];
    if (warp) {
        auto &out = *reinterpret_cast<Parts *>(ring);
#pragma unroll
        for (int j = 0; j < 2; ++j) {
#pragma unroll
            for (int c = 0; c < G; ++c) {
#pragma unroll
                for (int l = 0; l < 4; ++l)
                    out[j][c][l][lane] = sums[j][c][l];
            }
        }
    }
    __syncthreads();
    if (warp)
        return;
#pragma unroll
    for (int c = 0; c < G; ++c) {
#pragma unroll
        for (int l = 0; l < 4; ++l) {
#pragma unroll
            for (int w = 1; w < 4; ++w) {
                auto &in = *reinterpret_cast<Parts *>(storage[w]);
#pragma unroll
                for (int j = 0; j < 2; ++j)
                    sums[j][c][l] += in[j][c][l][lane];
            }
            int col = 8 * c + tile<16, 8, int>::get_j(l);
            float v = ggml_cuda_op_silu_single(sums[0][c][l]) * sums[1][c][l];
            if (col < cols)
                dst[col * rows + 16 * id + tile<16, 8, int>::get_i(l)] = v;
        }
    }
#endif
}
} // namespace q6
