// One set of portable filename rules for validation and inline editing.
#include "checks.h"

#include <algorithm>
#include <string>
#include <unordered_set>

namespace {

// Names Windows keeps for devices, with or without an extension.
const std::unordered_set<std::string> RESERVED = {
    "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$",
    "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
    "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
constexpr Py_ssize_t LONGEST_RESERVED = 7;

bool forbidden(Py_UCS4 ch) {
    return ch < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '/' || ch == '\\' || ch == '|'
           || ch == '?' || ch == '*';
}

// The rules for the characters [begin, end) of a str.
bool valid(PyObject *value, Py_ssize_t begin, Py_ssize_t end) {
    const Py_ssize_t length = end - begin;
    if (length <= 0 || length > 255)
        return false;
    const int kind = PyUnicode_KIND(value);
    const void *data = PyUnicode_DATA(value);
    const Py_UCS4 first = PyUnicode_READ(kind, data, begin), last = PyUnicode_READ(kind, data, end - 1);
    if (Py_UNICODE_ISSPACE(first) || Py_UNICODE_ISSPACE(last) || last == '.')
        return false;
    // The stem is what stands before the first dot.
    Py_ssize_t stem_end = end;
    bool plain_stem = true;
    for (Py_ssize_t index = begin; index < end; ++index) {
        const Py_UCS4 ch = PyUnicode_READ(kind, data, index);
        if (forbidden(ch))
            return false;
        if (stem_end == end) {
            if (ch == '.')
                stem_end = index;
            else if (ch >= 128)
                plain_stem = false;
        }
    }
    if (plain_stem) {
        if (stem_end - begin > LONGEST_RESERVED)
            return true;
        std::string stem;
        for (Py_ssize_t index = begin; index < stem_end; ++index) {
            const char ch = static_cast<char>(PyUnicode_READ(kind, data, index));
            stem += ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 'a' + 'A') : ch;
        }
        return !RESERVED.count(stem);
    }
    // Other letters: Python's own upper() decides (a dotless i becomes I).
    const py::object stem = py::reinterpret_steal<py::object>(PyUnicode_Substring(value, begin, stem_end));
    if (!stem)
        throw py::error_already_set();
    return !RESERVED.count(stem.attr("upper")().attr("encode")("utf-8", "replace").cast<std::string>());
}

// Calls part(begin, end) for each part of a relative path; false as soon as one answers false.
template <typename Part> bool each_part(PyObject *value, Part &&part) {
    const Py_ssize_t length = PyUnicode_GET_LENGTH(value);
    const int kind = PyUnicode_KIND(value);
    const void *data = PyUnicode_DATA(value);
    Py_ssize_t begin = 0;
    for (Py_ssize_t index = 0; index <= length; ++index) {
        if (index < length) {
            const Py_UCS4 ch = PyUnicode_READ(kind, data, index);
            if (ch != '/' && ch != '\\')
                continue;
        }
        if (!part(begin, index))
            return false;
        begin = index + 1;
    }
    return true;
}

// A relative path whose every part is a valid name.
PyObject *checked_relative(py::handle value) {
    PyObject *object = value.ptr();
    if (!PyUnicode_Check(object))
        throw py::type_error("A relative path must be a str");
    if (!each_part(object, [&](Py_ssize_t begin, Py_ssize_t end) { return valid(object, begin, end); }))
        throw Failure::value(fs(py::str("Invalid relative path: {!r}").format(value)));
    return object;
}

}  // namespace

bool is_valid_filename(py::handle name) {
    if (!PyUnicode_Check(name.ptr())) {
        if (PyObject_IsTrue(name.ptr()) != 1)
            return false;
        throw py::type_error("A filename must be a str");
    }
    return valid(name.ptr(), 0, PyUnicode_GET_LENGTH(name.ptr()));
}

py::tuple relative_parts(py::handle value) {
    PyObject *object = checked_relative(value);
    py::list parts;
    each_part(object, [&](Py_ssize_t begin, Py_ssize_t end) {
        parts.append(py::reinterpret_steal<py::object>(PyUnicode_Substring(object, begin, end)));
        return true;
    });
    return py::tuple(parts);
}

Text relative(py::handle value) {
    checked_relative(value);
    Text normalized = fs(value);
    std::replace(normalized.begin(), normalized.end(), '\\', '/');
    return normalized;
}
