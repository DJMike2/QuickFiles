// Shared by every file of the core.
#pragma once

#include <exception>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Text is UTF-8. A path or a name is the file system's bytes on Linux, UTF-8 on Windows.
using Text = std::string;
constexpr size_t NONE = Text::npos;

#ifdef _WIN32
constexpr bool WINDOWS = true;
constexpr char SEPARATOR = '\\';
#else
constexpr bool WINDOWS = false;
constexpr char SEPARATOR = '/';
#endif

// An error the caller can act on: what Python code raises as ValueError, OSError, RuntimeError or
// KeyError.
struct Failure : std::exception {
    enum Kind { Value, Os, Runtime, Key } kind;
    Text message;                  // Os: the path the system call was given
    int error = 0;                 // Os: errno
    std::shared_ptr<void> origin;  // the exception itself when Python code raised it; message is then its text

    Failure(Kind kind, Text message, int error = 0, std::shared_ptr<void> origin = nullptr)
        : kind(kind), message(std::move(message)), error(error), origin(std::move(origin)) {}
    static Failure value(Text message) { return {Value, std::move(message)}; }
    static Failure os(int error, Text path) { return {Os, std::move(path), error}; }
    static Failure runtime(Text message) { return {Runtime, std::move(message)}; }
    static Failure key(Text name) { return {Key, std::move(name)}; }

    // The error as a person reads it: "[Errno 2] No such file or directory: '/a/b'".
    Text text() const;
    const char *what() const noexcept override { return message.c_str(); }
};

// Seconds on a clock that only moves forward.
double monotonic();
