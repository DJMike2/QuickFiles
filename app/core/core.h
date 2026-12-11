// Shared by every file of the core.
#pragma once

#include <exception>
#include <functional>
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
    int error = 0;                 // Os: errno; 0 when the message says what went wrong instead
    std::shared_ptr<void> origin;  // the exception itself when Python code raised it; message is then its text

    Failure(Kind kind, Text message, int error = 0, std::shared_ptr<void> origin = nullptr)
        : kind(kind), message(std::move(message)), error(error), origin(std::move(origin)) {}
    static Failure value(Text message) { return {Value, std::move(message)}; }
    static Failure os(int error, Text path) { return {Os, std::move(path), error}; }
    static Failure io(Text message) { return {Os, std::move(message)}; }
    static Failure runtime(Text message) { return {Runtime, std::move(message)}; }
    static Failure key(Text name) { return {Key, std::move(name)}; }

    // The error as a person reads it: "[Errno 2] No such file or directory: '/a/b'".
    Text text() const;
    const char *what() const noexcept override { return message.c_str(); }
};

// str(exception): what went wrong, as a person reads it.
Text describe(const std::exception &error);

// The user stopped the operation. Not a Failure, so no error handling swallows it.
struct Interrupted : std::exception {
    Text message;
    explicit Interrupted(Text message) : message(std::move(message)) {}
    const char *what() const noexcept override { return message.c_str(); }
};

// What a running operation is given: whether the user stopped it, and how far it is.
using Cancelled = std::function<bool()>;
using Progress = std::function<void(size_t current, size_t total, const Text &name)>;
// What a running operation is doing now, in words for the person waiting.
using Status = std::function<void(const Text &message)>;

// One line for the application log, under the name of the part that writes it.
enum class Level { Debug = 10, Info = 20, Warning = 30, Error = 40 };
void log(Level level, const char *part, const Text &message);
// Where the lines go; nowhere until the program says.
void write_log_to(std::function<void(Level, const char *, const Text &)> writer);

// datetime.fromtimestamp(seconds).strftime("%Y-%m-%d"): the day of a moment, in local time.
Text local_date(double seconds);
// Seconds on a clock that only moves forward.
double monotonic();
// The work as one stage in the log: that it started, and how long it took or how it ended.
void staged(const char *part, const Text &name, const std::function<void()> &work);
