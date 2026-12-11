#include "text.h"

#include <QChar>
#include <QList>
#include <QString>

#include <algorithm>

namespace {

constexpr char32_t ESCAPED = 0xDC00;  // plus the byte: how Python keeps a byte that is not UTF-8
constexpr char32_t CAPITAL_SIGMA = 0x3A3, FINAL_SIGMA = 0x3C2, CAPITAL_SHARP_S = 0x1E9E;

// The character that starts at text[at]; the number of its bytes, 0 when they are not UTF-8.
size_t decode(const Text &text, size_t at, char32_t &character) {
    const unsigned char lead = static_cast<unsigned char>(text[at]);
    if (lead < 0x80) {
        character = lead;
        return 1;
    }
    const size_t count = lead < 0xC2 || lead > 0xF4 ? 0 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    if (!count || at + count > text.size())
        return 0;
    char32_t value = lead & (0xFF >> (count + 1));
    for (size_t index = at + 1; index < at + count; ++index) {
        const unsigned char next = static_cast<unsigned char>(text[index]);
        if ((next & 0xC0) != 0x80)
            return 0;
        value = value << 6 | (next & 0x3F);
    }
    // Not the shortest form, past the last character, or (in a Linux name) half of a pair.
    if ((count == 3 && value < 0x800) || (count == 4 && (value < 0x10000 || value > 0x10FFFF))
        || (!WINDOWS && QChar::isSurrogate(value)))
        return 0;
    character = value;
    return count;
}

void encode(char32_t character, Text &text) {
    if (character < 0x80) {
        text += static_cast<char>(character);
    } else if (!WINDOWS && character >= ESCAPED + 0x80 && character <= ESCAPED + 0xFF) {
        text += static_cast<char>(character - ESCAPED);
    } else if (character < 0x800) {
        text += static_cast<char>(0xC0 | character >> 6);
        text += static_cast<char>(0x80 | (character & 0x3F));
    } else if (character < 0x10000) {
        text += static_cast<char>(0xE0 | character >> 12);
        text += static_cast<char>(0x80 | (character >> 6 & 0x3F));
        text += static_cast<char>(0x80 | (character & 0x3F));
    } else {
        text += static_cast<char>(0xF0 | character >> 18);
        text += static_cast<char>(0x80 | (character >> 12 & 0x3F));
        text += static_cast<char>(0x80 | (character >> 6 & 0x3F));
        text += static_cast<char>(0x80 | (character & 0x3F));
    }
}

// Qt's own conversion would take a leading U+FEFF for a byte-order mark and drop it.
QString wide(const char32_t *characters, size_t count) {
    QString text;
    text.reserve(static_cast<qsizetype>(count));
    for (size_t index = 0; index < count; ++index) {
        if (QChar::requiresSurrogates(characters[index]))
            text += QChar(QChar::highSurrogate(characters[index]));
        text += QChar(QChar::requiresSurrogates(characters[index]) ? QChar::lowSurrogate(characters[index])
                                                                    : static_cast<char16_t>(characters[index]));
    }
    return text;
}

// Qt's mapping of every run of real characters; a lone surrogate stays as it is.
template <typename Mapping> Characters mapped(const Characters &all, Mapping mapping) {
    Characters result;
    size_t begin = 0;
    for (size_t at = 0; at <= all.size(); ++at) {
        if (at < all.size() && !QChar::isSurrogate(all[at]))
            continue;
        const QList<uint> run = mapping(wide(all.data() + begin, at - begin)).toUcs4();
        result.append(run.begin(), run.end());
        if (at < all.size())
            result += all[at];
        begin = at + 1;
    }
    return result;
}

// Besides the letters: ª and º, Roman numerals, circled and squared letters.
bool cased(char32_t character) {
    const auto within = [&](char32_t first, char32_t last) { return character >= first && character <= last; };
    const QChar::Category category = QChar::category(character);
    return category == QChar::Letter_Uppercase || category == QChar::Letter_Lowercase || category == QChar::Letter_Titlecase
           || character == 0xAA || character == 0xBA || within(0x2160, 0x217F) || within(0x24B6, 0x24E9)
           || within(0x1F130, 0x1F149) || within(0x1F150, 0x1F169) || within(0x1F170, 0x1F189);
}

// Characters a word's case reads across: marks, modifiers, and the punctuation inside words.
bool case_ignorable(char32_t character) {
    static const Characters IN_WORDS = U"'.:··՟״‘’․‧︓﹒﹕＇．：";
    const QChar::Category category = QChar::category(character);
    return category == QChar::Mark_NonSpacing || category == QChar::Mark_Enclosing || category == QChar::Other_Format
           || category == QChar::Letter_Modifier || category == QChar::Symbol_Modifier || IN_WORDS.find(character) != NONE;
}

// Whether the capital sigma at all[at] ends a word: it then lowers to the final form.
bool ends_word(const Characters &all, size_t at) {
    size_t before = at;
    while (before > 0 && case_ignorable(all[before - 1]))
        --before;
    if (before == 0 || !cased(all[before - 1]))
        return false;
    size_t after = at + 1;
    while (after < all.size() && case_ignorable(all[after]))
        ++after;
    return after == all.size() || !cased(all[after]);
}

// Qt folds a character to one character; Python to all of them ("ß" to "ss"), which is what
// upper-then-lower gives wherever that is more than one.
Characters folded(char32_t character) {
    if (character == CAPITAL_SHARP_S)
        return U"ss";
    if (QChar::isSurrogate(character))
        return {character};
    const QList<uint> full = wide(&character, 1).toUpper().toLower().toUcs4();
    return full.size() > 1 ? Characters(full.begin(), full.end()) : Characters{QChar::toCaseFolded(character)};
}

// str.isprintable() for one character
bool printable(char32_t character) {
    switch (QChar::category(character)) {
    case QChar::Separator_Space:
        return character == ' ';
    case QChar::Separator_Line:
    case QChar::Separator_Paragraph:
    case QChar::Other_Control:
    case QChar::Other_Format:
    case QChar::Other_Surrogate:
    case QChar::Other_PrivateUse:
    case QChar::Other_NotAssigned:
        return false;
    default:
        return true;
    }
}

void escape(char32_t character, Text &text) {
    const int digits = character <= 0xFF ? 2 : character <= 0xFFFF ? 4 : 8;
    text += digits == 2 ? "\\x" : digits == 4 ? "\\u" : "\\U";
    for (int shift = (digits - 1) * 4; shift >= 0; shift -= 4)
        text += "0123456789abcdef"[character >> shift & 0xF];
}

}  // namespace

Characters characters(const Text &text) {
    Characters all;
    all.reserve(text.size());
    for (size_t at = 0; at < text.size();) {
        char32_t character;
        const size_t count = decode(text, at, character);
        all += count ? character : ESCAPED + static_cast<unsigned char>(text[at]);
        at += std::max<size_t>(count, 1);
    }
    return all;
}

Text utf8(const Characters &characters) {
    Text text;
    text.reserve(characters.size());
    for (const char32_t character : characters)
        encode(character, text);
    return text;
}

size_t length(const Text &text) {
    return ascii(text) ? text.size() : characters(text).size();
}

bool ascii(const Text &text) {
    return std::all_of(text.begin(), text.end(), [](unsigned char byte) { return byte < 128; });
}

Text lowered(Text text) {
    for (char &byte : text)
        if (byte >= 'A' && byte <= 'Z')
            byte = static_cast<char>(byte - 'A' + 'a');
    return text;
}

Text lower(const Text &text) {
    if (ascii(text))
        return lowered(text);
    Characters all = characters(text);
    for (size_t at = 0; at < all.size(); ++at)
        if (all[at] == CAPITAL_SIGMA && ends_word(all, at))
            all[at] = FINAL_SIGMA;
    return utf8(mapped(all, [](const QString &run) { return run.toLower(); }));
}

Text upper(const Text &text) {
    if (!ascii(text))
        return utf8(mapped(characters(text), [](const QString &run) { return run.toUpper(); }));
    Text result = text;
    for (char &byte : result)
        if (byte >= 'a' && byte <= 'z')
            byte = static_cast<char>(byte - 'a' + 'A');
    return result;
}

Text casefold(const Text &text) {
    if (ascii(text))
        return lowered(text);
    Characters result;
    for (const char32_t character : characters(text))
        result += character < 128 ? Characters{QChar::toLower(character)} : folded(character);
    return utf8(result);
}

bool is_space(char32_t character) {
    if (character == ' ' || (character >= 0x9 && character <= 0xD) || (character >= 0x1C && character <= 0x1F) || character == 0x85)
        return true;
    const QChar::Category category = QChar::category(character);
    return character >= 128
           && (category == QChar::Separator_Space || category == QChar::Separator_Line || category == QChar::Separator_Paragraph);
}

Text repr(const Text &text) {
    const char quote = text.find('\'') != NONE && text.find('"') == NONE ? '"' : '\'';
    Text result(1, quote);
    for (const char32_t character : characters(text)) {
        if (character == static_cast<unsigned char>(quote) || character == '\\') {
            result += '\\';
            result += static_cast<char>(character);
        } else if (character == '\t') {
            result += "\\t";
        } else if (character == '\n') {
            result += "\\n";
        } else if (character == '\r') {
            result += "\\r";
        } else if (character < ' ' || character == 0x7F || (character > 0x7F && !printable(character))) {
            escape(character, result);
        } else {
            encode(character, result);
        }
    }
    return result + quote;
}

bool starts_with(const Text &text, std::string_view prefix) {
    return text.compare(0, prefix.size(), prefix) == 0;
}

bool ends_with(const Text &text, std::string_view suffix) {
    return text.size() >= suffix.size() && text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}
