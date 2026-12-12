// The directory of a ZIP archive and the first bytes of its members, read as Python's zipfile reads
// them. Nothing is ever unpacked to disk.
#pragma once

#include "filesystem/files.h"

struct ZipMember {
    Text name;      // with "/" between its folders
    Text original;  // the name as the archive's directory spells it
    unsigned flags = 0, method = 0;
    unsigned long crc = 0;
    unsigned long long packed_size = 0, size = 0;
    long long header_offset = 0;  // where the member starts in the file
    long long end_offset = 0;     // where the next member or the directory starts

    bool is_folder() const { return !name.empty() && name.back() == '/'; }
};

class ZipArchive {
public:
    // A Failure when the file is no ZIP archive or its directory is damaged.
    explicit ZipArchive(const Text &path);

    // The member of that name, the last one when the name repeats; a Failure when there is none.
    const ZipMember &member(const Text &name) const;
    // The first bytes of a member's contents, up to limit of them.
    Text read(const ZipMember &member, size_t limit);

    std::vector<ZipMember> members;  // in the archive's order

private:
    Reader file;
    unsigned long long file_size;
};
