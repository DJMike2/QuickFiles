// A JSON value, read and written exactly as Python's json module does.
#pragma once

#include "core.h"

#include <type_traits>

struct Json {
    enum Type { Null, Bool, Int, Float, String, Array, Object } type = Null;
    bool boolean = false;
    double number = 0;                           // Float
    Text text;                                   // String; Int: its digits, so a number of any size stays exact
    std::vector<Json> items;                     // Array
    std::vector<std::pair<Text, Json>> members;  // Object, in the order given

    Json() = default;
    Json(Text value) : type(String), text(std::move(value)) {}
    Json(const char *value) : type(String), text(value) {}
    template <typename Number, typename = std::enable_if_t<std::is_arithmetic_v<Number>>> Json(Number value) {
        if constexpr (std::is_same_v<Number, bool>) {
            type = Bool;
            boolean = value;
        } else if constexpr (std::is_integral_v<Number>) {
            type = Int;
            text = std::to_string(value);
        } else {
            type = Float;
            number = value;
        }
    }
    static Json integer(Text digits) {
        Json value(std::move(digits));
        value.type = Int;
        return value;
    }
    static Json array(std::vector<Json> items = {}) {
        Json value;
        value.type = Array;
        value.items = std::move(items);
        return value;
    }
    static Json object(std::vector<std::pair<Text, Json>> members = {}) {
        Json value;
        value.type = Object;
        value.members = std::move(members);
        return value;
    }

    // json.loads(text); a Failure when the text is not JSON.
    static Json parse(const Text &text);
    // json.dumps(value): ensure_ascii writes every other character as \uXXXX, sort_keys writes an
    // object's members by name.
    Text dump(bool ensure_ascii = true, bool sort_keys = false) const;

    bool null() const { return type == Null; }
    // An object's member of that name, or nothing.
    const Json *get(const Text &name) const;
    // As Python compares the lists and dicts json.loads gives; an object's members in any order.
    bool operator==(const Json &other) const;
    bool operator!=(const Json &other) const { return !(*this == other); }
};
