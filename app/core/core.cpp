#include "core.h"

#include "text.h"

#include <chrono>
#include <cstring>

Text Failure::text() const {
    if (origin)
        return message;
    if (kind == Os)
        return "[Errno " + std::to_string(error) + "] " + std::strerror(error) + ": " + repr(message);
    return kind == Key ? repr(message) : message;
}

double monotonic() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
