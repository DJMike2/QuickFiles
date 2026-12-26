#pragma once
#include <algorithm>
#include <array>

// This table changes on every request. A graph input supplies fresh IDs even
// when GGML reuses the draft graph. The target never consults this table.
extern thread_local bool quickfiles_drafting_file;
extern thread_local bool quickfiles_draft_ids;

namespace proposal {
constexpr int vocab_size = 248320;
constexpr int prefix = 16384;
constexpr int size = 512;
constexpr int width = 8;
constexpr int default_width = 3;

struct Extra {
    std::array<int, size> ids{};
    int count = 0;

    void reset() {
        count = 0;
        for (int i = 0; i < size; ++i)
            ids[i] = prefix + i;
    }
    void add(int id) {
        if (id < prefix || id >= vocab_size || count == size)
            return;
        auto end = ids.begin() + count;
        if (std::find(ids.begin(), end, id) == end)
            ids[count++] = id;
    }
    int token(int row) const {
        GGML_ASSERT(row >= 0 && row < prefix + size);
        return row < prefix ? row : ids[row - prefix];
    }
};
// The request table is indexed by sequence ID. GPU columns can be
// permuted or removed between proposal steps, so never key it by column.
constexpr int max_files = 4;
constexpr int batch_width = 7;
constexpr int neural_limit = 5;
constexpr int batch_extra = 128;
static_assert(batch_extra <= size && batch_width <= width);

struct Projection {
    std::array<const Extra *, max_files> slots{};
    int rows = size;

    void write(int *dst, int seq) const {
        GGML_ASSERT(seq >= 0 && seq < max_files && slots[seq]);
        std::copy_n(slots[seq]->ids.begin(), rows, dst);
    }
};
extern thread_local const Projection *active;
// Zero when the graph supplies ordinary logits instead of a single draft ID.
extern thread_local int id_width;
} // namespace proposal
