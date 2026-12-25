#include "json.h"

#include "text.h"

#include <QByteArray>

#include <algorithm>
#include <charconv>
#include <cmath>

namespace {

struct Parser {
    const Text &text;
    size_t at = 0;

    [[noreturn]] void fail(const char *problem) const {
        throw Failure::value(Text(problem) + ": char " + std::to_string(at));
    }

    void skip_spaces() {
        while (at < text.size() && (text[at] == ' ' || text[at] == '\t' || text[at] == '\n' || text[at] == '\r'))
            ++at;
    }

    bool take(std::string_view word) {
        if (text.compare(at, word.size(), word) != 0)
            return false;
        at += word.size();
        return true;
    }

    // The four hexadecimal digits of a \u escape.
    char32_t unit() {
        unsigned value = 0;
        if (at + 4 > text.size() || std::from_chars(text.data() + at, text.data() + at + 4, value, 16).ptr != text.data() + at + 4)
            fail("Invalid \\uXXXX escape");
        at += 4;
        return value;
    }

    Text string() {
        Text result;
        for (++at;; ++at) {
            if (at >= text.size())
                fail("Unterminated string starting at");
            const unsigned char byte = static_cast<unsigned char>(text[at]);
            if (byte == '"') {
                ++at;
                return result;
            }
            if (byte < 0x20)
                fail("Invalid control character at");
            if (byte != '\\') {
                result += text[at];
                continue;
            }
            if (++at >= text.size())
                fail("Unterminated string starting at");
            static const std::string_view NAMED = "\"\\/bfnrt", MEANING = "\"\\/\b\f\n\r\t";
            const size_t named = NAMED.find(text[at]);
            if (named != NONE) {
                result += MEANING[named];
            } else if (text[at] == 'u') {
                ++at;
                char32_t character = unit();
                // Two escapes can spell one character as a surrogate pair.
                if (character >= 0xD800 && character < 0xDC00 && take("\\u")) {
                    const char32_t low = unit();
                    if (low >= 0xDC00 && low < 0xE000)
                        character = 0x10000 + ((character - 0xD800) << 10) + (low - 0xDC00);
                    else
                        at -= 6;
                }
                result += utf8(Characters(1, character));
                --at;
            } else {
                fail("Invalid \\escape");
            }
        }
    }

    Json number() {
        const size_t begin = at;
        if (text[at] == '-')
            ++at;
        const auto digits = [&] {
            const size_t first = at;
            while (at < text.size() && text[at] >= '0' && text[at] <= '9')
                ++at;
            return at - first;
        };
        const size_t whole = digits();
        if (!whole || (whole > 1 && text[at - whole] == '0'))
            fail("Expecting value");
        bool real = false;
        if (at + 1 < text.size() && text[at] == '.' && text[at + 1] >= '0' && text[at + 1] <= '9') {
            ++at;
            digits();
            real = true;
        }
        if (at < text.size() && (text[at] == 'e' || text[at] == 'E')) {
            const size_t mark = at++;
            if (at < text.size() && (text[at] == '+' || text[at] == '-'))
                ++at;
            if (digits())
                real = true;
            else
                at = mark;
        }
        if (!real) {
            const Text written = text.substr(begin, at - begin);
            return Json::integer(written == "-0" ? "0" : written);
        }
#ifdef __APPLE__
        // Apple's libc++ lacks the floating-point from_chars overload on our deployment target.
        return QByteArray::fromRawData(text.data() + begin, at - begin).toDouble();
#else
        double value = 0;
        std::from_chars(text.data() + begin, text.data() + at, value);
        return value;
#endif
    }

    Json value() {
        skip_spaces();
        if (at >= text.size())
            fail("Expecting value");
        const char first = text[at];
        if (first == '"')
            return string();
        if (first == '{') {
            Json object = Json::object();
            ++at;
            skip_spaces();
            if (take("}"))
                return object;
            while (true) {
                skip_spaces();
                if (at >= text.size() || text[at] != '"')
                    fail("Expecting property name enclosed in double quotes");
                Text name = string();
                skip_spaces();
                if (!take(":"))
                    fail("Expecting ':' delimiter");
                Json member = value();
                // A name given twice keeps its place and takes the later value, as a dict does.
                const auto known = std::find_if(object.members.begin(), object.members.end(),
                                                [&](const std::pair<Text, Json> &other) { return other.first == name; });
                if (known == object.members.end())
                    object.members.emplace_back(std::move(name), std::move(member));
                else
                    known->second = std::move(member);
                skip_spaces();
                if (take("}"))
                    return object;
                if (!take(","))
                    fail("Expecting ',' delimiter");
            }
        }
        if (first == '[') {
            Json array = Json::array();
            ++at;
            skip_spaces();
            if (take("]"))
                return array;
            while (true) {
                array.items.push_back(value());
                skip_spaces();
                if (take("]"))
                    return array;
                if (!take(","))
                    fail("Expecting ',' delimiter");
            }
        }
        if (take("null"))
            return {};
        if (take("true"))
            return true;
        if (take("false"))
            return false;
        if (take("NaN"))
            return std::nan("");
        if (take("Infinity"))
            return HUGE_VAL;
        if (take("-Infinity"))
            return -HUGE_VAL;
        if (first == '-' || (first >= '0' && first <= '9'))
            return number();
        fail("Expecting value");
    }
};

// repr(float): the fewest digits that read back as the same number.
Text float_text(double value) {
    if (std::isnan(value))
        return "NaN";
    if (std::isinf(value))
        return value < 0 ? "-Infinity" : "Infinity";
    char written[32];  // "-d.ddddddddddddddde-XXX"
    const char *end = std::to_chars(written, written + sizeof written, value, std::chars_format::scientific).ptr;
    const std::string_view all(written, static_cast<size_t>(end - written));
    const size_t mark = all.find('e');
    const Text sign = all[0] == '-' ? "-" : "";
    Text digits(all.substr(sign.size(), mark - sign.size()));
    digits.erase(std::remove(digits.begin(), digits.end(), '.'), digits.end());
    int exponent = 0;
    std::from_chars(all.data() + mark + (all[mark + 1] == '+' ? 2 : 1), all.data() + all.size(), exponent);
    if (exponent < -4 || exponent >= 16) {
        const Text power = std::to_string(std::abs(exponent));
        return sign + digits[0] + (digits.size() > 1 ? "." + digits.substr(1) : "") + "e" + (exponent < 0 ? "-" : "+")
               + (power.size() < 2 ? "0" : "") + power;
    }
    if (exponent < 0)
        return sign + "0." + Text(static_cast<size_t>(-exponent - 1), '0') + digits;
    const size_t whole = static_cast<size_t>(exponent) + 1;
    if (digits.size() <= whole)
        return sign + digits + Text(whole - digits.size(), '0') + ".0";
    return sign + digits.substr(0, whole) + "." + digits.substr(whole);
}

void escape(char32_t unit, Text &out) {
    out += "\\u";
    for (int shift = 12; shift >= 0; shift -= 4)
        out += "0123456789abcdef"[unit >> shift & 0xF];
}

// A character below 128 inside a string.
void write_plain(char character, bool ensure_ascii, Text &out) {
    static const std::string_view NAMED = "\"\\\b\f\n\r\t", WRITTEN = "\"\\bfnrt";
    const size_t named = NAMED.find(character);
    if (named != NONE) {
        out += '\\';
        out += WRITTEN[named];
    } else if (character < 0x20 || (character == 0x7F && ensure_ascii)) {
        escape(static_cast<unsigned char>(character), out);
    } else {
        out += character;
    }
}

void write_string(const Text &text, bool ensure_ascii, Text &out) {
    out += '"';
    if (!ensure_ascii || ascii(text)) {
        for (const char byte : text) {
            if (static_cast<unsigned char>(byte) < 128)
                write_plain(byte, ensure_ascii, out);
            else
                out += byte;
        }
    } else {
        for (const char32_t character : characters(text)) {
            if (character < 128) {
                write_plain(static_cast<char>(character), ensure_ascii, out);
            } else if (character < 0x10000) {
                escape(character, out);
            } else {
                escape(0xD800 + ((character - 0x10000) >> 10), out);
                escape(0xDC00 + ((character - 0x10000) & 0x3FF), out);
            }
        }
    }
    out += '"';
}

void write(const Json &value, bool ensure_ascii, bool sort_keys, Text &out) {
    switch (value.type) {
    case Json::Null:
        out += "null";
        break;
    case Json::Bool:
        out += value.boolean ? "true" : "false";
        break;
    case Json::Int:
        out += value.text;
        break;
    case Json::Float:
        out += float_text(value.number);
        break;
    case Json::String:
        write_string(value.text, ensure_ascii, out);
        break;
    case Json::Array:
        out += '[';
        for (size_t index = 0; index < value.items.size(); ++index) {
            out += index ? ", " : "";
            write(value.items[index], ensure_ascii, sort_keys, out);
        }
        out += ']';
        break;
    case Json::Object: {
        std::vector<const std::pair<Text, Json> *> members;
        for (const std::pair<Text, Json> &member : value.members)
            members.push_back(&member);
        if (sort_keys)
            std::stable_sort(members.begin(), members.end(), [](const auto *first, const auto *second) { return first->first < second->first; });
        out += '{';
        for (size_t index = 0; index < members.size(); ++index) {
            out += index ? ", " : "";
            write_string(members[index]->first, ensure_ascii, out);
            out += ": ";
            write(members[index]->second, ensure_ascii, sort_keys, out);
        }
        out += '}';
        break;
    }
    }
}

}  // namespace

Json Json::parse(const Text &text) {
    Parser parser{text};
    Json value = parser.value();
    parser.skip_spaces();
    if (parser.at != text.size())
        parser.fail("Extra data");
    return value;
}

Text Json::dump(bool ensure_ascii, bool sort_keys) const {
    Text out;
    write(*this, ensure_ascii, sort_keys, out);
    return out;
}

const Json *Json::get(const Text &name) const {
    for (const std::pair<Text, Json> &member : members)
        if (member.first == name)
            return &member.second;
    return nullptr;
}

bool Json::operator==(const Json &other) const {
    if (type != other.type)
        return false;
    switch (type) {
    case Bool:
        return boolean == other.boolean;
    case Float:
        return number == other.number;
    case Int:
    case String:
        return text == other.text;
    case Array:
        return items == other.items;
    case Object:
        return members.size() == other.members.size()
               && std::all_of(members.begin(), members.end(), [&](const std::pair<Text, Json> &member) {
                      return std::find(other.members.begin(), other.members.end(), member) != other.members.end();
                  });
    default:
        return true;
    }
}
