// Shared by the files of app.core.checks, the backend's per-file checks.
#pragma once

#include <pybind11/pybind11.h>

#include <string>
#include <utility>

namespace py = pybind11;

// A path or a name: the file system's bytes on Linux, UTF-8 on Windows.
using Text = std::string;
constexpr size_t NONE = Text::npos;

#ifdef _WIN32
constexpr bool WINDOWS = true;
constexpr char SEPARATOR = '\\';
#else
constexpr bool WINDOWS = false;
constexpr char SEPARATOR = '/';
#endif

// An error for the Python caller, with the type and message the Python code gave.
struct Failure {
    enum Kind { Value, Os, Runtime } kind;
    Text message;       // Os: the path the system call was given
    int error = 0;      // Os: errno
    py::object raised;  // the exception itself, when Python code raised it

    static Failure value(Text message) { return {Value, std::move(message), 0, {}}; }
    static Failure os(int error, Text path) { return {Os, std::move(path), error, {}}; }
    static Failure runtime(Text message) { return {Runtime, std::move(message), 0, {}}; }
};

// The exception a Failure stands for, and the Failure for an OSError, RuntimeError or ValueError
// that Python code raised (any other exception is thrown on as it is).
py::object exception_of(const Failure &failure);
[[noreturn]] void fail(py::error_already_set &error);

// ---- names (naming.cpp)

bool is_valid_filename(py::handle name);
py::tuple relative_parts(py::handle value);

// ---- the file system (files_posix.cpp, files_windows.cpp)

// What os.stat tells about a file, as far as the checks use it.
struct Info {
    unsigned long long mode = 0;
    unsigned long attributes = 0;  // Windows file attributes
    bool junction = false;         // Windows: a junction
    bool directory() const { return (mode & 0170000) == 0040000; }
    bool symlink() const { return (mode & 0170000) == 0120000; }
};

// A str or path object as Text, and back.
Text fs(py::handle path);
py::str text(const Text &value);
// Whether the item is there, as pathlib's exists() and is_file() see it: false for a missing item
// or an impossible name, a Failure for any other error. follow=false looks at a link itself.
bool find(const Text &path, Info &info, bool follow = true);
// Path(path).resolve()
Text resolve(const Text &path);
