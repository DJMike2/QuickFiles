// SHA-256 of bytes and of a file's contents.
#pragma once

#include "core.h"

#include <cstdint>

class Sha256 {
public:
    void update(const void *data, size_t size);
    void update(const Text &bytes) { update(bytes.data(), bytes.size()); }
    // The digest in hexadecimal; nothing can be added after it.
    Text hexdigest();

private:
    uint32_t state[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    unsigned char block[64];
    size_t filled = 0;      // bytes waiting in block
    uint64_t length = 0;    // bytes taken so far
};

Text sha256(const Text &bytes);
// SHA-256 of a file; Interrupted as soon as cancelled answers true.
Text file_hash(const Text &path, const Cancelled &cancelled = nullptr);
