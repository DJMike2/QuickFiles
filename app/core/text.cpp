#include "text.h"

#include <QChar>
#include <QList>
#include <QRegularExpression>
#include <QString>
#include <QStringDecoder>

#include <algorithm>

namespace {

constexpr char32_t ESCAPED = 0xDC00;  // plus the byte: how Python keeps a byte that is not UTF-8
constexpr char32_t CAPITAL_SIGMA = 0x3A3, FINAL_SIGMA = 0x3C2, CAPITAL_SHARP_S = 0x1E9E;

// The character that starts at text[at]; the number of its bytes, 0 when they are not UTF-8.
// halves: half of a surrogate pair counts as a character, as it does in a Windows name.
size_t decode(std::string_view text, size_t at, char32_t &character, bool halves = WINDOWS) {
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
    // Not the shortest form, past the last character, or half of a pair.
    if ((count == 3 && value < 0x800) || (count == 4 && (value < 0x10000 || value > 0x10FFFF))
        || (!halves && QChar::isSurrogate(value)))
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

// The bytes Python's decoder replaces by one U+FFFD where text[at] starts no character: the lead
// byte and the bytes after it that could still have belonged to its character.
size_t ill_formed(std::string_view text, size_t at) {
    const unsigned char lead = static_cast<unsigned char>(text[at]);
    const size_t count = lead < 0xC2 || lead > 0xF4 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
    size_t size = 1;
    for (; size < count && at + size < text.size(); ++size) {
        // The lead byte narrows what its first follower may be.
        const unsigned char lowest = size > 1 ? 0x80 : lead == 0xE0 ? 0xA0 : lead == 0xF0 ? 0x90 : 0x80;
        const unsigned char highest = size > 1 ? 0xBF : lead == 0xED ? 0x9F : lead == 0xF4 ? 0x8F : 0xBF;
        const unsigned char next = static_cast<unsigned char>(text[at + size]);
        if (next < lowest || next > highest)
            break;
    }
    return size;
}

// One character class of a shell pattern, the text between its brackets, as the expression's.
Characters glob_class(const Characters &pattern, size_t begin, size_t end) {
    const auto escaped = [](const Characters &part, bool hyphens) {
        Characters result;
        for (const char32_t character : part) {
            if (character == U'\\' || (hyphens && character == U'-'))
                result += U'\\';
            result += character;
        }
        return result;
    };
    Characters stuff;
    if (pattern.find(U'-', begin) >= end) {
        stuff = escaped(pattern.substr(begin, end - begin), false);
    } else {
        // The hyphens that make ranges split the class; any other hyphen is a character.
        std::vector<Characters> chunks;
        size_t from = begin;
        for (size_t hyphen = pattern[begin] == U'!' ? begin + 2 : begin + 1;
             (hyphen = pattern.find(U'-', hyphen)) < end; hyphen += 3) {
            chunks.push_back(pattern.substr(from, hyphen - from));
            from = hyphen + 1;
        }
        if (from < end)
            chunks.push_back(pattern.substr(from, end - from));
        else
            chunks.back() += U'-';
        // A range that runs backwards is empty, and an expression may not hold one.
        for (size_t index = chunks.size() - 1; index > 0; --index)
            if (chunks[index - 1].back() > chunks[index].front()) {
                chunks[index - 1] = chunks[index - 1].substr(0, chunks[index - 1].size() - 1) + chunks[index].substr(1);
                chunks.erase(chunks.begin() + static_cast<std::ptrdiff_t>(index));
            }
        for (size_t index = 0; index < chunks.size(); ++index)
            stuff += (index ? U"-" : U"") + escaped(chunks[index], true);
    }
    Characters result;
    for (const char32_t character : stuff) {
        // What would otherwise read as a set operation: &&, ~~ and ||.
        if (character == U'&' || character == U'~' || character == U'|')
            result += U'\\';
        result += character;
    }
    if (result.empty())
        return U"(?!)";  // matches nothing
    if (result == U"!")
        return U".";
    if (result[0] == U'!')
        result[0] = U'^';
    else if (result[0] == U'^' || result[0] == U'[')
        result.insert(0, 1, U'\\');
    return U"[" + result + U"]";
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

Text first(const Text &text, size_t count) {
    if (text.size() <= count)
        return text;
    return utf8(characters(text).substr(0, count));
}

Text decoded(std::string_view bytes) {
    Text text;
    text.reserve(bytes.size());
    for (size_t at = 0; at < bytes.size();) {
        char32_t character;
        const size_t count = decode(bytes, at, character, false);
        if (count)
            text.append(bytes, at, count);
        else
            text += "\xEF\xBF\xBD";
        at += count ? count : ill_formed(bytes, at);
    }
    return text;
}

Text from_utf16(std::u16string_view units, bool drop_lone_halves) {
    Text text;
    for (size_t at = 0; at < units.size(); ++at) {
        char32_t character = units[at];
        if (QChar::isHighSurrogate(character) && at + 1 < units.size() && QChar::isLowSurrogate(units[at + 1])) {
            character = QChar::surrogateToUcs4(units[at], units[at + 1]);
            ++at;
        } else if (QChar::isSurrogate(character)) {
            if (drop_lone_halves)
                continue;
            character = 0xFFFD;
        }
        encode(character, text);
    }
    return text;
}

Text utf16_decoded(std::string_view bytes, bool little_endian) {
    std::u16string units;
    for (size_t at = 0; at + 1 < bytes.size(); at += 2)
        units += static_cast<char16_t>(static_cast<unsigned char>(bytes[at + little_endian]) << 8
                                       | static_cast<unsigned char>(bytes[at + !little_endian]));
    // A stray last byte is replaced, as one with half a pair before it.
    const bool stray = bytes.size() % 2 && (units.empty() || !QChar::isHighSurrogate(units.back()));
    return from_utf16(units) + (stray ? "\xEF\xBF\xBD" : "");
}

Text locale_decoded(std::string_view bytes) {
    // Linux text is UTF-8; Windows has a code page per language.
    if (!WINDOWS)
        return decoded(bytes);
    QStringDecoder decoder(QStringDecoder::System);
    const QString text = decoder(QByteArrayView(bytes.data(), static_cast<qsizetype>(bytes.size())));
    return text.toStdString();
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

bool is_word(char32_t character) {
    return character == '_' || QChar::isLetterOrNumber(character);
}

bool is_digit(char32_t character) {
    return QChar::category(character) == QChar::Number_DecimalDigit;
}

Text strip(const Text &text) {
    const Characters all = characters(text);
    size_t begin = 0, end = all.size();
    while (begin < end && is_space(all[begin]))
        ++begin;
    while (end > begin && is_space(all[end - 1]))
        --end;
    return utf8(all.substr(begin, end - begin));
}

Text strip(const Text &text, std::string_view characters) {
    const size_t begin = text.find_first_not_of(characters);
    return begin == NONE ? "" : text.substr(begin, text.find_last_not_of(characters) + 1 - begin);
}

Text squeezed(const Text &text) {
    Characters result;
    bool gap = false;
    for (const char32_t character : characters(text)) {
        if (is_space(character)) {
            gap = !result.empty();
            continue;
        }
        if (gap)
            result += U' ';
        gap = false;
        result += character;
    }
    return utf8(result);
}

Text join(const std::vector<Text> &parts, std::string_view separator, size_t limit) {
    Text joined;
    for (size_t index = 0; index < std::min(limit, parts.size()); ++index)
        joined.append(index ? separator : "").append(parts[index]);
    return joined;
}

std::vector<Text> lines_of(const Text &text) {
    const Characters all = characters(text);
    std::vector<Text> lines;
    size_t begin = 0;
    for (size_t at = 0; at < all.size(); ++at) {
        const char32_t character = all[at];
        const bool ends_line = (character >= 0xA && character <= 0xD) || (character >= 0x1C && character <= 0x1E)
                               || character == 0x85 || character == 0x2028 || character == 0x2029;
        if (!ends_line)
            continue;
        lines.push_back(utf8(all.substr(begin, at - begin)));
        if (character == '\r' && at + 1 < all.size() && all[at + 1] == '\n')
            ++at;
        begin = at + 1;
    }
    if (begin < all.size())
        lines.push_back(utf8(all.substr(begin)));
    return lines;
}

Text nfkc(const Text &text) {
    if (ascii(text))
        return text;
    // The Unicode version of Python 3.12, so a character added since stays as it is there.
    return utf8(mapped(characters(text), [](const QString &run) {
        return run.normalized(QString::NormalizationForm_KC, QChar::Unicode_15_0);
    }));
}

Text grouped(Text number) {
    for (size_t at = std::min(number.find('.'), number.size()); at > 3; at -= 3)
        number.insert(at - 3, ",");
    return number;
}

const char *plural(long long count) {
    return count == 1 ? "" : "s";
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

Text glob_expression(const Text &pattern) {
    const Characters all = characters(pattern);
    // The pieces between the stars; a run of stars counts once.
    std::vector<Characters> fixed(1);
    for (size_t at = 0; at < all.size(); ++at) {
        const char32_t character = all[at];
        if (character == U'*') {
            if (at == 0 || all[at - 1] != U'*')
                fixed.emplace_back();
        } else if (character == U'?') {
            fixed.back() += U'.';
        } else if (character == U'[') {
            // The class ends at the first "]" that is not its first character.
            size_t end = at + 1;
            if (end < all.size() && all[end] == U'!')
                ++end;
            if (end < all.size() && all[end] == U']')
                ++end;
            end = all.find(U']', end);
            if (end == Characters::npos) {
                fixed.back() += U"\\[";
            } else {
                fixed.back() += glob_class(all, at + 1, end);
                at = end;
            }
        } else {
            if (Characters(U"()[]{}?*+-|^$\\.&~# \t\n\r\v\f").find(character) != Characters::npos)
                fixed.back() += U'\\';
            fixed.back() += character;
        }
    }
    // A star between two pieces takes as little as it can and is never tried again.
    Characters expression = fixed[0];
    for (size_t index = 1; index < fixed.size(); ++index)
        expression += index + 1 == fixed.size() ? U".*" + fixed[index] : U"(?>.*?" + fixed[index] + U")";
    return utf8(expression);
}

Glob::Glob(const Text &pattern)
    : expression(std::make_shared<const QRegularExpression>(
          QStringLiteral("\\A(?s:") + QString::fromStdString(glob_expression(pattern)) + QStringLiteral(")\\z"))) {}

bool Glob::matches(const Text &name) const {
    return expression->match(QString::fromStdString(name)).hasMatch();
}
