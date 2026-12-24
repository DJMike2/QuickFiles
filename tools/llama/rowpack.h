#pragma once
#include "../include/llama.h"
#include "ggml-backend.h"
#include <vector>

// The unmodified rows remain on the device for full-logit requests and ambiguous rankings.
struct PackedRows {
    // Four requests can each require up to nine verified outputs.
    static constexpr int capacity = 40;
    struct Tile {
        float first, second, bound;
        int first_id, second_id;
    };
    Tile * device_tiles = nullptr;
    Tile * host_tiles = nullptr;
    float * backup = nullptr;
    int device = -1;
    int width = 0, count = 0;
    unsigned char mapping[capacity] = {};
    bool restored[capacity] = {};
    bool ready = false;
    bool disabled = false;

    PackedRows() = default;
    PackedRows(const PackedRows &) = delete;
    PackedRows & operator=(const PackedRows &) = delete;
    ~PackedRows();
    void clear() { count = 0; ready = false; }
    bool submit(ggml_backend_t backend, const ggml_tensor * tensor, int n, int rows);
    void restore(float * output, int row);
    bool top(int row, int k, std::vector<llama_token_data> & out);
};
