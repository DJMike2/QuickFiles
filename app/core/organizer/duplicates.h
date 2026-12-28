// Exact duplicates among the items directly inside the selected folder.
//
// Two files are duplicates when their bytes are equal; two folders when they hold the same
// relative paths with equal bytes. Versions that differ by one byte are different items. Sizes
// and folder layouts are compared first, so contents are only read for items that could be
// equal, and those are compared byte for byte.
#pragma once

#include "filesystem/files.h"

// SHA-256 of a file, or of a folder's relative paths and file hashes: what a duplicate is
// verified by when it is trashed and when that is undone.
Text content_hash(const Text &path, const Cancelled &cancelled = nullptr, bool for_trash = false);

// During a large comparison the caller can do one small job. False means no more work.
using IdleWork = std::function<bool()>;

// The items in groups of equal content, in the order given; an item equal to no other is in no
// group. The items have one size or one folder layout. They are read side by side and compared
// byte for byte, each only as far as it still equals another.
std::vector<std::vector<Text>> equal_items(const std::vector<Text> &alike, const Cancelled &cancelled, const Text &scanner = "",
                                          const IdleWork &idle = nullptr);

// equal_items, or a caller's version of it that remembers unchanged files.
using EqualItems = std::function<std::vector<std::vector<Text>>(const std::vector<Text> &alike, const Cancelled &cancelled)>;
// [(duplicate, the item kept in its place)] among the given files and folders. Of equal items the
// one with the shortest name is kept ("report.pdf" over "report (1).pdf").
std::vector<std::pair<Text, Text>> find_duplicates(const std::vector<Text> &paths, const Cancelled &cancelled = nullptr,
                                                   const EqualItems &equal = nullptr, const Included &include = nullptr);

// Send a file or folder to the system Trash / Recycle Bin, where the user can restore it.
void move_to_trash(const Text &path);
// Undo of a trashed duplicate: its bytes are those of the kept item, so it is copied back.
void restore_copy(const Text &kept, const Text &original);
