// Shared by the standalone scanner and the organizer. Pass one case-folded component.
#pragma once

#include <initializer_list>
#include <string_view>

inline bool protected_mac_name(std::string_view name, bool directory) {
    const auto dot = name.rfind('.');
    if (dot == std::string_view::npos)
        return false;
    const auto suffix = name.substr(dot);
    if (name == ".ds_store" || suffix == ".icloud" || suffix == ".download" || suffix == ".app"
        || suffix == ".photoslibrary" || suffix == ".photolibrary" || suffix == ".bundle")
        return true;
    // iWork documents can also be ordinary single files. Only their folders are packages.
    if (!directory)
        return false;
    for (const char *package : {".pages", ".numbers", ".key", ".rtfd", ".sparsebundle", ".band", ".logicx",
                                ".imovielibrary", ".fcpbundle", ".xcodeproj", ".xcworkspace", ".framework"})
        if (suffix == package)
            return true;
    return false;
}
