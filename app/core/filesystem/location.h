// Plain facts about where a selected folder is, so the model judges folders and files in context.
//
// Only facts the operating system reports are used: the user's standard folders (Windows known
// folders, Linux XDG user directories) and the kind of drive that holds the folder.
#pragma once

#include "core.h"

#include <map>

// The standard folders the core knows by name.
inline const std::vector<Text> STANDARD_FOLDERS = {"Desktop", "Documents", "Downloads", "Pictures", "Music", "Videos"};

// The user's standard folder of that name; empty when the system reports none.
Text standard_folder(const Text &name);
// The name of each standard folder by its resolved path, in the form paths are compared in. A
// standard folder that is the home folder itself is left out.
std::map<Text, Text> standard_folders();
// "~/Downloads (the user's Downloads folder)" or "E:\ (the top folder of a removable drive E:)".
Text describe_location(const Text &root, const std::map<Text, Text> &standard);
