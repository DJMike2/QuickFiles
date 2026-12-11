#include "core.h"

#include "text.h"

#include <chrono>
#include <cstring>

Text Failure::text() const {
    if (origin)
        return message;
    if (kind == Os && error)
        return "[Errno " + std::to_string(error) + "] " + std::strerror(error) + ": " + repr(message);
    return kind == Key ? repr(message) : message;
}

Text describe(const std::exception &error) {
    const Failure *failure = dynamic_cast<const Failure *>(&error);
    return failure ? failure->text() : error.what();
}

namespace {
std::function<void(Level, const char *, const Text &)> log_writer;
}

void log(Level level, const char *part, const Text &message) {
    if (log_writer)
        log_writer(level, part, message);
}

void write_log_to(std::function<void(Level, const char *, const Text &)> writer) {
    log_writer = std::move(writer);
}

double monotonic() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
