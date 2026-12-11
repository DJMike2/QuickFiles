// Text as Python's str handles it: by character, with Unicode's rules for case and kinds.
#pragma once

#include "core.h"

#include <string_view>

class QRegularExpression;

using Characters = std::u32string;

// The characters of a text and back. A byte that is not UTF-8 stands as the lone surrogate Python
// gives it in a file name, so every name passes through unchanged.
Characters characters(const Text &text);
Text utf8(const Characters &characters);
// len(str)
size_t length(const Text &text);
// str[:count]
Text first(const Text &text, size_t count);
// bytes.decode("utf-8", "replace"): what is not UTF-8 becomes U+FFFD.
Text decoded(std::string_view bytes);
// UTF-16 units as text. Half of a pair alone becomes U+FFFD, or nothing when such halves are dropped.
Text from_utf16(std::u16string_view units, bool drop_lone_halves = false);
// bytes.decode("utf-16-le" or "utf-16-be", "replace")
Text utf16_decoded(std::string_view bytes, bool little_endian);
// bytes.decode(locale.getpreferredencoding(False), "replace"): the system's own code page.
Text locale_decoded(std::string_view bytes);

bool ascii(const Text &text);
// The ASCII letters lowered: lower() and casefold() for a text known to be ASCII.
Text lowered(Text text);
// str.lower(), str.upper(), str.casefold()
Text lower(const Text &text);
Text upper(const Text &text);
Text casefold(const Text &text);
// str.isspace() and str.isprintable() for one character
bool is_space(char32_t character);
bool is_printable(char32_t character);
// A character \w matches in Python's re: a letter, a number or "_".
bool is_word(char32_t character);
// A character \d matches: a decimal digit of any script.
bool is_digit(char32_t character);
// str.strip(), and str.strip(characters) for ASCII characters
Text strip(const Text &text);
Text strip(const Text &text, std::string_view characters);
// " ".join(text.split()): every run of whitespace as one space, none at the ends.
Text squeezed(const Text &text);
// separator.join(parts[:limit])
Text join(const std::vector<Text> &parts, std::string_view separator, size_t limit = NONE);
// str.splitlines()
std::vector<Text> lines_of(const Text &text);
// unicodedata.normalize("NFKC", text)
Text nfkc(const Text &text);
// f"{number:,}" for the digits given: those before the decimal point in groups of three.
Text grouped(Text number);
// "s" for any count but one: "1 file", "2 files".
const char *plural(long long count);
// repr(str)
Text repr(const Text &text);
// fnmatch.translate(pattern) without its "(?s:" and ")\Z" frame: the shell pattern as a regular
// expression.
Text glob_expression(const Text &pattern);
// fnmatch.fnmatchcase(name, pattern) for one pattern, read once.
class Glob {
public:
    explicit Glob(const Text &pattern);
    bool matches(const Text &name) const;

private:
    std::shared_ptr<const QRegularExpression> expression;
};

bool starts_with(const Text &text, std::string_view prefix);
bool ends_with(const Text &text, std::string_view suffix);
