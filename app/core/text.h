// Text as Python's str handles it: by character, with Unicode's rules for case and kinds.
#pragma once

#include "core.h"

#include <string_view>

using Characters = std::u32string;

// The characters of a text and back. A byte that is not UTF-8 stands as the lone surrogate Python
// gives it in a file name, so every name passes through unchanged.
Characters characters(const Text &text);
Text utf8(const Characters &characters);
// len(str)
size_t length(const Text &text);
// bytes.decode("utf-8", "replace"): what is not UTF-8 becomes U+FFFD.
Text decoded(std::string_view bytes);

bool ascii(const Text &text);
// The ASCII letters lowered: lower() and casefold() for a text known to be ASCII.
Text lowered(Text text);
// str.lower(), str.upper(), str.casefold()
Text lower(const Text &text);
Text upper(const Text &text);
Text casefold(const Text &text);
// str.isspace() for one character
bool is_space(char32_t character);
// str.strip()
Text strip(const Text &text);
// repr(str)
Text repr(const Text &text);
// fnmatch.translate(pattern) without its "(?s:" and ")\Z" frame: the shell pattern as a regular
// expression.
Text glob_expression(const Text &pattern);

bool starts_with(const Text &text, std::string_view prefix);
bool ends_with(const Text &text, std::string_view suffix);
