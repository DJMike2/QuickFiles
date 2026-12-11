// Where the user's own folders are, as the operating system reports them.
#pragma once

#include "core.h"

// The standard folders the core knows by name.
inline const std::vector<Text> STANDARD_FOLDERS = {"Desktop", "Documents", "Downloads", "Pictures", "Music", "Videos"};

// The user's standard folder of that name; empty when the system reports none.
Text standard_folder(const Text &name);
