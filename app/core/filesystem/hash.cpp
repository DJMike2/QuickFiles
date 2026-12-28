#include "filesystem/hash.h"

#include "filesystem/files.h"

#include <algorithm>
#include <cstring>
#include <memory>

#if defined(__x86_64__) || defined(_M_X64)
#define SHA_INSTRUCTIONS
#include <immintrin.h>
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

namespace {

const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

uint32_t rotated(uint32_t value, int bits) {
    return value >> bits | value << (32 - bits);
}

// The 64-byte blocks of data mixed into the state.
void compress(uint32_t state[8], const unsigned char *data, size_t blocks) {
    for (; blocks; --blocks, data += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i)
            w[i] = uint32_t(data[4 * i]) << 24 | uint32_t(data[4 * i + 1]) << 16 | uint32_t(data[4 * i + 2]) << 8 | data[4 * i + 3];
        for (int i = 16; i < 64; ++i)
            w[i] = w[i - 16] + (rotated(w[i - 15], 7) ^ rotated(w[i - 15], 18) ^ w[i - 15] >> 3) + w[i - 7]
                   + (rotated(w[i - 2], 17) ^ rotated(w[i - 2], 19) ^ w[i - 2] >> 10);
        uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4], f = state[5], g = state[6], h = state[7];
        for (int i = 0; i < 64; ++i) {
            const uint32_t first = h + (rotated(e, 6) ^ rotated(e, 11) ^ rotated(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
            const uint32_t second = (rotated(a, 2) ^ rotated(a, 13) ^ rotated(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            h = g, g = f, f = e, e = d + first, d = c, c = b, b = a, a = first + second;
        }
        state[0] += a, state[1] += b, state[2] += c, state[3] += d, state[4] += e, state[5] += f, state[6] += g, state[7] += h;
    }
}

#ifdef SHA_INSTRUCTIONS
// Whether the processor has SHA instructions (with the SSE4.1 the code around them uses).
bool has_sha_instructions() {
#ifdef _MSC_VER
    int basic[4], extended[4];
    __cpuid(basic, 0);
    if (basic[0] < 7)
        return false;
    __cpuid(basic, 1);
    __cpuidex(extended, 7, 0);
    return (basic[2] >> 19 & 1) && (extended[1] >> 29 & 1);
#else
    unsigned a, b, c, d, extended_b;
    return __get_cpuid(1, &a, &b, &c, &d) && (c >> 19 & 1) && __get_cpuid_count(7, 0, &a, &extended_b, &c, &d)
           && (extended_b >> 29 & 1);
#endif
}

// compress with the processor's SHA instructions: several times faster.
#ifdef _MSC_VER
#define SHA_TARGET
#else
#define SHA_TARGET __attribute__((target("sha,sse4.1")))
#endif
SHA_TARGET void compress_fast(uint32_t state[8], const unsigned char *data, size_t blocks) {
    const __m128i big_endian = _mm_set_epi64x(0x0c0d0e0f08090a0bLL, 0x0405060700010203LL);
    // The instructions take the state as the words ABEF and CDGH.
    __m128i low = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(state)), 0xB1);
    __m128i high = _mm_shuffle_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i *>(state + 4)), 0x1B);
    __m128i abef = _mm_alignr_epi8(low, high, 8), cdgh = _mm_blend_epi16(high, low, 0xF0);
    for (; blocks; --blocks, data += 64) {
        const __m128i abef_before = abef, cdgh_before = cdgh;
        // Four rounds: the next four words of the message schedule, from the bytes of the block and
        // then from the sixteen words before them (oldest, second, third, newest).
        const auto rounds = [&](int group, __m128i &oldest, const __m128i &second, const __m128i &third, const __m128i &newest) SHA_TARGET {
            if (group < 4) {
                oldest = _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i *>(data + 16 * group)), big_endian);
            } else {
                oldest = _mm_add_epi32(_mm_sha256msg1_epu32(oldest, second), _mm_alignr_epi8(newest, third, 4));
                oldest = _mm_sha256msg2_epu32(oldest, newest);
            }
            const __m128i keyed = _mm_add_epi32(oldest, _mm_loadu_si128(reinterpret_cast<const __m128i *>(K + 4 * group)));
            cdgh = _mm_sha256rnds2_epu32(cdgh, abef, keyed);
            abef = _mm_sha256rnds2_epu32(abef, cdgh, _mm_shuffle_epi32(keyed, 0x0E));
        };
        __m128i first, second, third, fourth;
        for (int group = 0; group < 16; group += 4) {
            rounds(group, first, second, third, fourth);
            rounds(group + 1, second, third, fourth, first);
            rounds(group + 2, third, fourth, first, second);
            rounds(group + 3, fourth, first, second, third);
        }
        abef = _mm_add_epi32(abef, abef_before);
        cdgh = _mm_add_epi32(cdgh, cdgh_before);
    }
    low = _mm_shuffle_epi32(abef, 0x1B);
    high = _mm_shuffle_epi32(cdgh, 0xB1);
    _mm_storeu_si128(reinterpret_cast<__m128i *>(state), _mm_blend_epi16(low, high, 0xF0));
    _mm_storeu_si128(reinterpret_cast<__m128i *>(state + 4), _mm_alignr_epi8(high, low, 8));
}
#undef SHA_TARGET
#endif

void mix(uint32_t state[8], const unsigned char *data, size_t blocks) {
#ifdef SHA_INSTRUCTIONS
    static const bool fast = has_sha_instructions();
    if (fast)
        return compress_fast(state, data, blocks);
#endif
    compress(state, data, blocks);
}

}  // namespace

void Sha256::update(const void *data, size_t size) {
    const unsigned char *bytes = static_cast<const unsigned char *>(data);
    length += size;
    if (filled) {
        const size_t taken = std::min(size, sizeof block - filled);
        std::memcpy(block + filled, bytes, taken);
        filled += taken, bytes += taken, size -= taken;
        if (filled < sizeof block)
            return;
        mix(state, block, 1);
        filled = 0;
    }
    mix(state, bytes, size / 64);
    filled = size % 64;
    if (filled)
        std::memcpy(block, bytes + size - filled, filled);
}

Text Sha256::hexdigest() {
    // A 1 bit, zeros up to the last eight bytes of a block, then the length in bits.
    unsigned char padding[72] = {0x80};
    const size_t zeros = (filled < 56 ? 56 : 120) - filled;
    const uint64_t bits = length * 8;
    for (int index = 0; index < 8; ++index)
        padding[zeros + index] = static_cast<unsigned char>(bits >> (56 - 8 * index));
    update(padding, zeros + 8);
    Text digest;
    for (const uint32_t word : state)
        for (int shift = 28; shift >= 0; shift -= 4)
            digest += "0123456789abcdef"[word >> shift & 0xF];
    return digest;
}

Text sha256(const Text &bytes) {
    Sha256 digest;
    digest.update(bytes);
    return digest.hexdigest();
}

Text file_hash(const Text &path, const Cancelled &cancelled) {
    Reader file(path);
    Sha256 digest;
    // The reader fills every byte used by the digest, even on a short read.
    constexpr size_t capacity = 1024 * 1024;
    std::unique_ptr<char[]> chunk(new char[capacity]);
    while (true) {
        if (cancelled && cancelled())
            throw Interrupted("File verification stopped");
        const size_t count = file.read(chunk.get(), capacity);
        if (!count)
            return digest.hexdigest();
        digest.update(chunk.get(), count);
    }
}
