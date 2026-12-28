// SPDX-License-Identifier: GPL-2.0-only OR GPL-3.0-only
// Optional search hints for the standalone InkSkim PDF1 worker.
#pragma once

#include <Lexer.h>
#include <Stream.h>
#include <algorithm>
#include <cmath>
#include <string_view>

namespace {
struct LayoutHint {
    bool enabled = false, no_images = true, painted = false;
    int remaining = 0;

    // Report a shape only for a paths-only document with an actual filled
    // rectangle. Whitespace, clipping alone, and unpainted paths do not count.
    static bool filled_box(std::string_view bytes) {
        Lexer lexer(nullptr, new MemStream(bytes.data(), 0, std::min<size_t>(bytes.size(), 512), Object(objNull)));
        int operands = 0, depth = 0;
        double args[4]{};
        bool named = false, rectangle = false;
        for (int i = 0; i < 40; ++i) {
            const Object token = lexer.getObj();
            if (token.isNum() && !named && operands < 4 && std::abs(token.getNum()) < 1e6) {
                args[operands++] = token.getNum();
                continue;
            }
            if (token.isName() && !named && !operands) {
                named = true;
                continue;
            }
            if (!token.isCmd() || named != token.isCmd("cs"))
                return false;
            if (token.isCmd("f"))
                return rectangle && !operands && lexer.getPos() < 512;
            rectangle = token.isCmd("re") && operands == 4 && args[2] >= .01 && args[3] >= .01;
            if (!rectangle && !(token.isCmd("sc") && operands)) {
                if (operands)
                    return false;
                if (token.isCmd("q"))
                    ++depth;
                else if (token.isCmd("Q")) {
                    if (--depth < 0)
                        return false;
                } else if (!named && !token.isCmd("W") && !token.isCmd("n")) {
                    return false;
                }
            }
            operands = 0;
            named = false;
        }
        return false;
    }

    void inspect(std::string_view commands, bool only_paths) {
        --remaining;
        // Only fully decoded, single, plain Flate streams arrive here. A form
        // or external image requires Do, and inline image data requires BI.
        // Even a match inside a string conservatively keeps PDFium in use.
        if (commands.empty() || commands.find("Do") != commands.npos || commands.find("BI") != commands.npos)
            no_images = false;
        if (!painted && only_paths)
            painted = filled_box(commands);
    }
};
}  // namespace
