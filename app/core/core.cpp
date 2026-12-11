#include "core.h"

#include "text.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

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

Text local_date(double seconds) {
    const std::time_t moment = static_cast<std::time_t>(std::floor(seconds));
    std::tm day{};
#ifdef _WIN32
    localtime_s(&day, &moment);
#else
    localtime_r(&moment, &day);
#endif
    char date[32];
    std::snprintf(date, sizeof date, "%04d-%02d-%02d", day.tm_year + 1900, day.tm_mon + 1, day.tm_mday);
    return date;
}

double monotonic() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void staged(const char *part, const Text &name, const std::function<void()> &work) {
    const double started = monotonic();
    const auto ended = [&](Level level, const char *how) {
        char seconds[32];
        std::snprintf(seconds, sizeof seconds, "%.3f", monotonic() - started);
        log(level, part, name + how + seconds + " s");
    };
    log(Level::Info, part, name + " started");
    try {
        work();
    } catch (const Interrupted &) {
        ended(Level::Info, " cancelled after ");
        throw;
    } catch (...) {
        ended(Level::Error, " failed after ");
        throw;
    }
    ended(Level::Info, " completed in ");
}
