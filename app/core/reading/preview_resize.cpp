// Resize Pillow Arrow pixels or a strided RGB plane using Pillow-compatible bicubic sampling.
// The sampling rules follow Pillow. See docs/Pillow-LICENSE.txt.
// Keep Pillow in charge of decoding, orientation, unusual formats and unsupported processors.
#include <Python.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define RESIZE_AVX2 __attribute__((target("avx2")))
#endif

namespace {
// Set and cleared with the Python lock held. Skip allocator work for cached results.
#ifdef __GLIBC__
bool resized = false;
#endif

PyObject *release_unused(PyObject *, PyObject *) {
#ifdef __GLIBC__
    if (resized) {
        resized = false;
        Py_BEGIN_ALLOW_THREADS
        malloc_trim(0);
        Py_END_ALLOW_THREADS
    }
#endif
    Py_RETURN_NONE;
}

#ifdef RESIZE_AVX2
// Arrow C Data interface. Only the list of fixed-size four-byte pixels is accepted.
struct Schema {
    const char *format, *name, *metadata;
    int64_t flags, n_children;
    Schema **children, *dictionary;
    void (*release)(Schema *);
    void *private_data;
};

bool rgb_layout(const Schema *schema) {
    if (!schema || !schema->release || !schema->format || std::strcmp(schema->format, "+w:4") || schema->dictionary ||
        schema->n_children != 1 || !schema->children)
        return false;
    const auto *channel = schema->children[0];
    return channel && channel->release && channel->format && !std::strcmp(channel->format, "C") && !channel->n_children &&
           !channel->dictionary;
}

struct Array {
    int64_t length, null_count, offset, n_buffers, n_children;
    const void **buffers;
    Array **children, *dictionary;
    void (*release)(Array *);
    void *private_data;
};

const unsigned char *pixels(const Array *array, int64_t n) {
    if (!array || !array->release || array->offset || array->length != n || array->n_children != 1 || array->n_buffers != 1 ||
        !array->children || array->null_count || array->dictionary)
        return nullptr;
    const auto data = array->children[0];
    if (!data || !data->release || data->length != 4 * n || data->null_count || data->offset || data->n_buffers != 2 ||
        !data->buffers || data->dictionary || data->n_children)
        return nullptr;
    return static_cast<const unsigned char *>(data->buffers[1]);
}

// Catmull–Rom with Pillow's pixel centers, clipped edges and signed 22-bit coefficients.
constexpr int bits = 22;
// Both axes shrink by less than 4x. A bicubic filter spans at most 4 * 4 input pixels.
constexpr int max_taps = 16;
struct Filter {
    int start = 0, count = 0;
    int weight[max_taps] = {};
};

std::vector<Filter> filters(int src, int dst) {
    const double step = double(src) / dst, inv = 1 / step;
    std::vector<Filter> result(dst);
    for (int pos = 0; pos < dst; pos++) {
        auto &f = result[pos];
        const double center = (pos + 0.5) * step;
        f.start = std::max(0, int(center - 2 * step + 0.5));
        f.count = std::min(int(center + 2 * step + 0.5), src) - f.start;
        double raw[max_taps], sum = 0;
        for (int j = 0; j < f.count; j++) {
            const double x = std::abs((f.start + j - center + 0.5) * inv);
            raw[j] = x < 1 ? 1 + (1.5 * x - 2.5) * x * x : x < 2 ? -0.5 * (((x - 5) * x + 8) * x - 4) : 0;
            sum += raw[j];
        }
        for (int j = 0; j < f.count; j++)
            f.weight[j] = int(std::round((raw[j] / sum) * (1 << bits)));
    }
    return result;
}

RESIZE_AVX2 inline __m128i pack(__m128i left, __m128i right) {
    const auto paired = _mm_packs_epi32(_mm_srai_epi32(left, bits), _mm_srai_epi32(right, bits));
    return _mm_packus_epi16(paired, paired);
}

// Several rows share the same coefficient broadcasts and the final pack.
constexpr int group = 4;
constexpr int ring = max_taps + group;
RESIZE_AVX2 void horizontal(const unsigned char *src, unsigned char *out, int input_stride, int stride,
                            const std::vector<Filter> &x) {
    const auto select = _mm256_setr_epi32(0, 0, 0, 0, 1, 1, 1, 1);
    for (const auto &f : x) {
        const unsigned char *p = src + 4 * f.start;
        __m256i sums[group] = {};
        int j = 0;
        for (; j + 1 < f.count; j += 2) {
            const auto w = _mm_loadl_epi64(reinterpret_cast<const __m128i *>(f.weight + j));
            const auto coeff = _mm256_permutevar8x32_epi32(_mm256_castsi128_si256(w), select);
            for (int k = 0; k < group; k++) {
                const auto *q = p + 4 * j + k * input_stride;
                const auto px = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(q)));
                sums[k] = _mm256_add_epi32(sums[k], _mm256_mullo_epi32(px, coeff));
            }
        }
        __m128i vals[group];
        for (int k = 0; k < group; k++)
            vals[k] = _mm_add_epi32(_mm256_castsi256_si128(sums[k]), _mm256_extracti128_si256(sums[k], 1));
        if (j < f.count) {
            const auto coeff = _mm_set1_epi32(f.weight[j]);
            for (int k = 0; k < group; k++) {
                int word;
                std::memcpy(&word, p + 4 * j + k * input_stride, 4);
                const auto px = _mm_cvtepu8_epi32(_mm_cvtsi32_si128(word));
                vals[k] = _mm_add_epi32(vals[k], _mm_mullo_epi32(px, coeff));
            }
        }
        for (int k = 0; k < group; k++)
            vals[k] = _mm_add_epi32(vals[k], _mm_set1_epi32(1 << (bits - 1)));
        for (int k = 0; k < group; k += 2) {
            const auto pair = pack(vals[k], vals[k + 1]);
            int a = _mm_cvtsi128_si32(pair), b = _mm_extract_epi32(pair, 1);
            std::memcpy(out + k * stride, &a, 4);
            std::memcpy(out + (k + 1) * stride, &b, 4);
        }
        out += 4;
    }
}

// Expand or average exactly one RGB24 row. A complete RGBX source image need not be live.
RESIZE_AVX2 void from_plane(const unsigned char *s, int width, int stride, int reduction, unsigned char *row) {
    int j = 0;
    const auto expand = _mm_setr_epi8(0, 1, 2, -1, 3, 4, 5, -1, 6, 7, 8, -1, 9, 10, 11, -1);
    if (reduction == 1) {
        for (; j + 6 <= width; j += 4)
            _mm_storeu_si128(reinterpret_cast<__m128i *>(row + j * 4),
                             _mm_shuffle_epi8(_mm_loadu_si128(reinterpret_cast<const __m128i *>(s + j * 3)), expand));
    } else {
        const auto pairs = _mm_setr_epi8(0, 3, 1, 4, 2, 5, -1, -1, 6, 9, 7, 10, 8, 11, -1, -1);
        const auto ones = _mm_set1_epi8(1);
        for (; j + 3 <= width; j += 2) {
            const auto a = _mm_loadu_si128(reinterpret_cast<const __m128i *>(s + 6 * j));
            const auto b = _mm_loadu_si128(reinterpret_cast<const __m128i *>(s + 6 * j + stride));
            const auto sums = _mm_add_epi16(_mm_maddubs_epi16(_mm_shuffle_epi8(a, pairs), ones),
                                            _mm_maddubs_epi16(_mm_shuffle_epi8(b, pairs), ones));
            const auto avg = _mm_srli_epi16(_mm_add_epi16(sums, _mm_set1_epi16(2)), 2);
            _mm_storel_epi64(reinterpret_cast<__m128i *>(row + j * 4), _mm_packus_epi16(avg, avg));
        }
    }
    for (; j < width; ++j) {
        const auto p = s + 3 * j * reduction;
        for (int c = 0; c < 3; c++)
            row[4 * j + c] = reduction == 1 ? p[c] : (p[c] + p[3 + c] + p[stride + c] + p[stride + 3 + c] + 2) / 4;
        row[4 * j + 3] = 0;
    }
}

// Only the source rows of the current output line need to be live at once.
RESIZE_AVX2 void resize(const unsigned char *src, int w, int h, unsigned char *out, int width, int height, int pitch = 0,
                        int reduction = 1) {
    const auto xs = filters(w, width), ys = filters(h, height);
    const int stride = 4 * width;
    // Padding lets the last vector load read 32 bytes even for narrow rows.
    std::vector<unsigned char> buf(ring * stride + 32);
    std::vector<unsigned char> expanded((pitch || h % group) ? group * 4 * w : 0);
    int loaded = 0;
    for (const auto &f : ys) {
        const unsigned char *lines[max_taps];
        while (loaded < f.start + f.count) {
            const auto *row = src + size_t(loaded) * (pitch ? pitch * reduction : 4 * w);
            if (pitch || loaded + group > h) {
                for (int k = 0; k < group && loaded + k < h; k++) {
                    auto *dst = expanded.data() + k * 4 * w;
                    if (pitch)
                        from_plane(row + size_t(k) * pitch * reduction, w, pitch, reduction, dst);
                    else
                        std::memcpy(dst, row + size_t(k) * 4 * w, 4 * w);
                }
                row = expanded.data();
            }
            horizontal(row, buf.data() + (loaded % ring) * stride, 4 * w, stride, xs);
            loaded += group;
        }
        for (int j = 0; j < f.count; j++)
            lines[j] = buf.data() + ((f.start + j) % ring) * stride;
        for (int x = 0; x < stride; x += 32) {
            auto a = _mm256_set1_epi32(1 << (bits - 1)), b = a, c = a, d = a;
            for (int j = 0; j < f.count; j++) {
                const auto p = lines[j] + x;
                const auto weight = _mm256_set1_epi32(f.weight[j]);
                a = _mm256_add_epi32(
                    a, _mm256_mullo_epi32(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p))), weight));
                b = _mm256_add_epi32(
                    b, _mm256_mullo_epi32(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p + 8))), weight));
                c = _mm256_add_epi32(
                    c, _mm256_mullo_epi32(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p + 16))), weight));
                d = _mm256_add_epi32(
                    d, _mm256_mullo_epi32(_mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i *>(p + 24))), weight));
            }
            const auto ab = _mm256_packs_epi32(_mm256_srai_epi32(a, bits), _mm256_srai_epi32(b, bits));
            const auto cd = _mm256_packs_epi32(_mm256_srai_epi32(c, bits), _mm256_srai_epi32(d, bits));
            const auto bytes = _mm256_permutevar8x32_epi32(_mm256_packus_epi16(ab, cd), _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7));
            std::memcpy(out + x, &bytes, std::min(32, stride - x));
        }
        out += stride;
    }
}

bool can_resize(int w, int h, int x, int y) {
    // Pillow reverses the filter order for tall images. Let it handle that case.
    return __builtin_cpu_supports("avx2") && x > 0 && y > 0 && x <= 4096 && y <= 4096 &&
           w > x && h > y && w < 4 * x && h < 4 * y && h - y <= 2 * (w - x);
}

PyObject *thumbnail_bytes(const unsigned char *pixels, int w, int h, int x, int y, int pitch = 0, int reduction = 1) {
    PyObject *data = PyBytes_FromStringAndSize(nullptr, 4 * x * y);
    if (!data)
        return nullptr;
    auto *dest = reinterpret_cast<unsigned char *>(PyBytes_AS_STRING(data));
    bool failed = false;
    Py_BEGIN_ALLOW_THREADS
    try {
        resize(pixels, w, h, dest, x, y, pitch, reduction);
    } catch (const std::bad_alloc &) {
        failed = true;
    }
    Py_END_ALLOW_THREADS
    if (failed) {
        Py_DECREF(data);
        Py_RETURN_NONE;
    }
#ifdef __GLIBC__
    resized = true;
#endif
    return data;
}
#endif

PyObject *thumbnail(PyObject *, PyObject *args) {
#ifdef RESIZE_AVX2
    PyObject *header, *capsule;
    int w, h, x, y;
    if (!PyArg_ParseTuple(args, "OOiiii", &header, &capsule, &w, &h, &x, &y))
        return nullptr;
    if (!can_resize(w, h, x, y))
        Py_RETURN_NONE;
    const auto *schema = static_cast<Schema *>(PyCapsule_GetPointer(header, "arrow_schema"));
    if (!schema)
        return nullptr;
    if (!rgb_layout(schema))
        Py_RETURN_NONE;
    const auto *arr = static_cast<Array *>(PyCapsule_GetPointer(capsule, "arrow_array"));
    if (!arr)
        return nullptr;
    const auto *src = pixels(arr, int64_t(w) * h);
    if (!src)
        Py_RETURN_NONE;
    return thumbnail_bytes(src, w, h, x, y);
#else
    Py_RETURN_NONE;
#endif
}

PyObject *tile(PyObject *, PyObject *args) {
#ifdef RESIZE_AVX2
    PyObject *plane;
    int w, h, pitch, x, y, f;
    if (!PyArg_ParseTuple(args, "Oiiiiii", &plane, &w, &h, &pitch, &x, &y, &f))
        return nullptr;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || pitch < 3 * w || pitch > (1 << 20) ||
        (f != 1 && f != 2) || w % f || h % f || !can_resize(w / f, h / f, x, y))
        Py_RETURN_NONE;
    Py_buffer view;
    if (PyObject_GetBuffer(plane, &view, PyBUF_SIMPLE) != 0)
        return nullptr;
    if (!view.buf || view.len < Py_ssize_t(pitch) * h) {
        PyBuffer_Release(&view);
        Py_RETURN_NONE;
    }
    PyObject *data = thumbnail_bytes(static_cast<const unsigned char *>(view.buf), w / f, h / f, x, y, pitch, f);
    PyBuffer_Release(&view);
    return data;
#else
    Py_RETURN_NONE;
#endif
}

PyMethodDef methods[] = {
    {"release_unused", release_unused, METH_NOARGS, nullptr},
    {"tile", tile, METH_VARARGS, nullptr},
    {"thumbnail", thumbnail, METH_VARARGS, nullptr},
    {nullptr, nullptr, 0, nullptr},
};
PyModuleDef module = {PyModuleDef_HEAD_INIT, "_preview", nullptr, -1, methods};
}  // namespace

PyMODINIT_FUNC PyInit__preview() {
    return PyModule_Create(&module);
}
