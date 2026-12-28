// Fast path for a narrow PNG subset. Return None on anything else and let Pillow handle it.
#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string_view>
#include <vector>
#if (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#define PNG_SIMD
#include <tmmintrin.h>
#endif

#include <zlib.h>
#ifdef INKSKIM_DEFLATE
#include <libdeflate.h>
#endif

namespace {
using byte = uint8_t;

uint32_t checksum(const byte *data, size_t size) {
    return static_cast<uint32_t>(crc32(0, data, static_cast<uInt>(size)));
}

uint32_t word(const byte *p) {
    return p[0] * 16777216u + p[1] * 65536u + p[2] * 256u + p[3];
}

#ifdef PNG_SIMD
template <int C> __attribute__((target("ssse3"))) int paeth_simd(byte *p, const byte *up, int pitch) {
    const __m128i zero = _mm_setzero_si128();
    __m128i left = zero, corner = zero;
    int x = 0;
    // Lanes represent R, G, B and an optional A. RGB uses one extra lane.
    for (; x + 4 <= pitch - 1; x += C) {
        int q, u;
        memcpy(&q, p + x, 4);
        memcpy(&u, up + x, 4);
        const auto delta = _mm_unpacklo_epi8(_mm_cvtsi32_si128(q), zero);
        const auto above = _mm_unpacklo_epi8(_mm_cvtsi32_si128(u), zero);
        // Paeth chooses the closest of left, above and corner to left+above-corner.
        // Compare against the two midpoints instead of computing three distances.
        const auto lo = _mm_min_epi16(left, above), hi = _mm_max_epi16(left, above);
        const auto threshold = _mm_sub_epi16(_mm_add_epi16(corner, _mm_slli_epi16(corner, 1)), above);
        const auto t = _mm_sub_epi16(threshold, left);
        const auto use_min = _mm_cmpgt_epi16(hi, t);
        const auto use_max = _mm_cmpgt_epi16(t, lo);
        const auto low = _mm_or_si128(_mm_and_si128(use_min, corner), _mm_andnot_si128(use_min, lo));
        const auto val = _mm_or_si128(_mm_and_si128(use_max, low), _mm_andnot_si128(use_max, hi));
        left = _mm_add_epi8(delta, val);
        const int pixel = _mm_cvtsi128_si32(_mm_packus_epi16(left, left));
        memcpy(p + x, &pixel, C);
        corner = above;
    }

    return x;
}
#endif

template <int C> bool unfilter(byte *data, int width, int height) {
    const int pitch = 1 + C * width;

    for (int y = 0; y < height; ++y) {
        byte *p = data + y * pitch + 1, *up = y ? p - pitch : nullptr;
        byte filter = p[-1];
        if (!y) {
            if (filter == 2)
                filter = 0;
            if (filter == 4)
                filter = 1;
        }
        switch (filter) {
        case 0:
            break;
        case 1:
            for (int x = C; x < pitch - 1; ++x)
                p[x] += p[x - C];
            break;
        case 2:
            for (int x = 0; x < pitch - 1; ++x)
                p[x] += up[x];
            break;
        case 3:
            for (int x = 0; x < pitch - 1; ++x)
                p[x] += ((x >= C ? p[x - C] : 0) + (y ? up[x] : 0)) >> 1;
            break;
        case 4: {
            int x = 0;
#ifdef PNG_SIMD
            if (__builtin_cpu_supports("ssse3"))
                x = paeth_simd<C>(p, up, pitch);
#endif
            for (; x < pitch - 1; ++x) {
                int a = x < C ? 0 : p[x - C], b = up[x], c = x < C ? 0 : up[x - C];
                int da = std::abs(b - c), db = std::abs(a - c), dc = std::abs(a + b - 2 * c);
                p[x] += da <= db && da <= dc ? a : db <= dc ? b : c;
            }
            break;
        }
        default:
            return false;
        }
    }
    return true;
}

bool unpack(const byte *data, size_t size, int w, int h, int channels, byte *out, size_t capacity, bool packed) {
    if (memcmp(data, "\x89PNG\r\n\x1a\n", 8) || word(data + 8) != 13 || memcmp(data + 12, "IHDR", 4) ||
        word(data + 16) != uint32_t(w) || word(data + 20) != uint32_t(h) || checksum(data + 12, 17) != word(data + 29))
        return false;
    if (data[24] != 8 || data[25] != (channels == 3 ? 2 : 6) || data[26] || data[27] || data[28])
        return false;

    // Accept only consecutive IDAT chunks with no animation or color transforms.
    // Metadata before the pixels is limited to 64 KiB and must not affect orientation.
    size_t off = 33;
    bool done = false, sbit = false, idat = false;
    size_t metadata = 0;
    std::vector<byte> compressed_data;
    compressed_data.reserve(size);
    while (off + 12 <= size) {
        const byte *ptr = data + off + 4;
        const size_t n = word(ptr - 4);
        if (n > size - off - 12)
            return false;
        off += 12 + n;
        if (checksum(ptr, n + 4) != word(ptr + n + 4))
            return false;
        if (!memcmp(ptr, "IDAT", 4)) {
            idat = true;
            compressed_data.insert(compressed_data.end(), ptr + 4, ptr + 4 + n);
        } else if (!memcmp(ptr, "IEND", 4)) {
            done = n == 0 && off == size;
            break;
        } else if (!memcmp(ptr, "sBIT", 4) && n == size_t(channels) && !sbit && !idat) {
            sbit = true;
            for (size_t i = 0; i < n; ++i)
                if (!ptr[4 + i] || ptr[4 + i] > 8)
                    return false;
        } else if (idat || (metadata += n) > 65536) {
            return false;
        } else if (!memcmp(ptr, "iTXt", 4)) {
            // Pillow already read these headers. Reject compressed text and orientation tags.
            const std::string_view text(reinterpret_cast<const char *>(ptr + 4), n);
            const size_t end = text.find('\0');
            if (!end || end > 79 || end + 5 > n || text[end + 1] || text[end + 2])
                return false;
            const auto key = text.substr(0, end);
            if (key == "exif" || key == "Raw profile type exif" || key == "xmp" || key == "XML:com.adobe.xmp")
                return false;
        } else if (memcmp(ptr, "caBX", 4)) { // A provenance record has no effect on pixels.
            return false;
        }
    }
    if (!done || compressed_data.empty())
        return false;
#ifdef INKSKIM_DEFLATE
    auto *decoder = libdeflate_alloc_decompressor();
    if (!decoder)
        return false;
    size_t consumed = 0;
    const int status =
        libdeflate_zlib_decompress_ex(decoder, compressed_data.data(), compressed_data.size(), out, capacity, &consumed, nullptr);
    libdeflate_free_decompressor(decoder);
    if (status || consumed != compressed_data.size())
        return false;
#else
    uLong compressed = static_cast<uLong>(compressed_data.size()), written = static_cast<uLong>(capacity);
    if (uncompress2(out, &written, compressed_data.data(), &compressed) != Z_OK || compressed != compressed_data.size() ||
        written != capacity)
        return false;
#endif
    if (channels == 4) {
        if (!unfilter<4>(out, w, h))
            return false;
        for (int y = 0; y < h; ++y)
            std::memmove(out + y * w * 4, out + y * (4 * w + 1) + 1, w * 4);
        return true;
    }
    if (!unfilter<3>(out, w, h))
        return false;
    if (packed) {
        // The caller skips the first filter byte. Pad the last row to the same stride.
        out[capacity] = 0;
        return true;
    }
    // Work backwards because these rows expand from three to four bytes per pixel.
    for (int y = h - 1; y >= 0; --y) {
        byte *src = out + y * (w * 3 + 1) + 1;
        byte *dst = out + y * w * 4;
        for (int i = w - 1; i >= 0; --i) {
            byte r = src[i * 3], g = src[i * 3 + 1], b = src[i * 3 + 2];
            dst[i * 4 + 3] = 255;
            dst[i * 4 + 2] = b;
            dst[i * 4 + 1] = g;
            dst[i * 4] = r;
        }
    }
    return true;
}

PyObject *decode(PyObject *, PyObject *args) {
    const char *input;
    Py_ssize_t length;
    int w, h, channels, packed = 0;
    if (!PyArg_ParseTuple(args, "y#iii|p", &input, &length, &w, &h, &channels, &packed))
        return nullptr;
    if (length < 45 || length > 32 * 1024 * 1024 || w <= 0 || h <= 0 || w > 16384 || h > 16384 || (channels != 3 && channels != 4))
        Py_RETURN_NONE;
    const size_t capacity = (1 + size_t(w) * channels) * h;
    const size_t output_size = packed && channels == 3 ? capacity + 1 : std::max(size_t(w) * 4 * h, capacity);
    if (output_size > 64 * 1024 * 1024)
        Py_RETURN_NONE;
    PyObject *result = PyBytes_FromStringAndSize(nullptr, output_size);
    if (!result)
        return nullptr;
    auto *out = reinterpret_cast<byte *>(PyBytes_AS_STRING(result));
    bool ok = false;
    Py_BEGIN_ALLOW_THREADS
    try {
        ok = unpack(reinterpret_cast<const byte *>(input), length, w, h, channels, out, capacity, packed);
        // Clear the original per-row filter padding after compaction.
        if (ok && channels == 4)
            std::memset(out + size_t(w) * 4 * h, 0, h);
    } catch (const std::bad_alloc &) {
        ok = false;
    }
    Py_END_ALLOW_THREADS
    if (ok)
        return result;
    Py_DECREF(result);
    Py_RETURN_NONE;
}

PyMethodDef methods[] = {{"decode", decode, METH_VARARGS, nullptr}, {nullptr, nullptr, 0, nullptr}};
PyModuleDef module = {PyModuleDef_HEAD_INIT, "_pngdecode", nullptr, -1, methods};
}  // namespace

PyMODINIT_FUNC PyInit__pngdecode() {
    return PyModule_Create(&module);
}
