#include "json.h"

#include <algorithm>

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
