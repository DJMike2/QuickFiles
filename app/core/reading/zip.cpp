#include "reading/zip.h"

#include "text.h"

#include <zlib.h>
#undef WINDOWS  // zlib's own macro on Windows, which would hide the core's constant

#include <algorithm>

namespace {

// The sizes of the archive's records: its end, the ZIP64 locator and end, a directory entry and a
// member's own header.
constexpr size_t END = 22, LOCATOR = 20, WIDE_END = 56, ENTRY = 46, HEADER = 30;
constexpr size_t COMMENT = 65536;  // the most that may follow the end record
// Flag bits: the contents are encrypted, patched or strongly encrypted; the name is UTF-8.
constexpr unsigned ENCRYPTED = 0x1, PATCHED = 0x20, STRONGLY_ENCRYPTED = 0x40, UTF8_NAME = 0x800;
constexpr unsigned STORED = 0, DEFLATED = 8;
constexpr unsigned NEWEST_VERSION = 63;
constexpr unsigned long long UNKNOWN_32 = 0xFFFFFFFF, UNKNOWN_64 = 0xFFFFFFFFFFFFFFFF;

// Bytes 0x80 to 0xFF in code page 437, the encoding of a name that is not marked as UTF-8.
const char16_t CP437[] =
    u"ÇüéâäàåçêëèïîìÄÅÉæÆôöòûùÿÖÜ¢£¥₧ƒ"
    u"áíóúñÑªº¿⌐¬½¼¡«»░▒▓│┤╡╢╖╕╣║╗╝╜╛┐"
    u"└┴┬├─┼╞╟╚╔╩╦╠═╬╧╨╤╥╙╘╒╓╫╪┘┌█▄▌▐▀"
    u"αßΓπΣσµτΦΘΩδ∞φε∩≡±≥≤⌠⌡÷≈°∙·√ⁿ²■\u00a0";

Failure damaged(const Text &message) {
    return Failure::value(message);
}

// A little-endian number of size bytes; a record that ends before it is damaged.
unsigned long long number(const Text &bytes, size_t at, size_t size) {
    if (at + size > bytes.size())
        throw damaged("Truncated record");
    unsigned long long value = 0;
    for (size_t index = size; index-- > 0;)
        value = value << 8 | static_cast<unsigned char>(bytes[at + index]);
    return value;
}

// A name as text: UTF-8 when the archive marks it so, code page 437 otherwise.
Text name_text(const Text &written, unsigned flags) {
    if (flags & UTF8_NAME) {
        if (decoded(written) != written)
            throw damaged("File name is not UTF-8: " + repr(written));
        return written;
    }
    std::u16string units;
    for (const unsigned char byte : written)
        units += byte < 0x80 ? static_cast<char16_t>(byte) : CP437[byte - 0x80];
    return from_utf16(units);
}

// A name ends at its first null byte, a trick of viruses in archives, and uses "/" between folders.
Text sanitized(Text name) {
    name.resize(std::min(name.find('\0'), name.size()));
    if (WINDOWS)
        std::replace(name.begin(), name.end(), '\\', '/');
    return name;
}

// What an entry's extra data adds: sizes and an offset that do not fit their 32 bits (ZIP64), and a
// Unicode name, valid while it carries the sum of the written name it replaces.
void read_extra(const Text &extra, unsigned long name_sum, unsigned long long &header_offset, ZipMember &member) {
    for (size_t at = 0; at + 4 <= extra.size();) {
        const size_t kind = number(extra, at, 2), size = number(extra, at + 2, 2);
        if (at + 4 + size > extra.size())
            throw damaged("Corrupt extra field");
        if (kind == 0x0001) {
            size_t field = at + 4;
            const auto next = [&](const char *name) {
                if (field + 8 > at + 4 + size)
                    throw damaged(Text("Corrupt zip64 extra field. ") + name + " not found.");
                field += 8;
                return number(extra, field - 8, 8);
            };
            if (member.size == UNKNOWN_32 || member.size == UNKNOWN_64)
                member.size = next("File size");
            if (member.packed_size == UNKNOWN_32)
                member.packed_size = next("Compress size");
            if (header_offset == UNKNOWN_32)
                header_offset = next("Header offset");
        } else if (kind == 0x7075) {
            if (size < 5)
                throw damaged("Corrupt unicode path extra field (0x7075)");
            if (extra[at + 4] == 1 && number(extra, at + 5, 4) == name_sum) {
                const Text name = extra.substr(at + 9, size - 5);
                if (decoded(name) != name)
                    throw damaged("Corrupt unicode path extra field (0x7075): invalid utf-8 bytes");
                if (!name.empty())
                    member.name = sanitized(name);
            }
        }
        at += 4 + size;
    }
}

// Closes zlib's state when a read ends, however it ends.
struct Inflater {
    z_stream stream{};
    Inflater() {
        if (inflateInit2(&stream, -MAX_WBITS) != Z_OK)
            throw Failure::runtime("Could not start decompressing");
    }
    ~Inflater() { inflateEnd(&stream); }
};

}  // namespace

ZipArchive::ZipArchive(const Text &path) : file(path), file_size(static_cast<unsigned long long>(file.size())) {
    const auto bytes_at = [&](unsigned long long at, size_t size) {
        file.seek(static_cast<long long>(at));
        return file.read(size);
    };
    // The end record is the last thing in the file, unless a comment follows it.
    if (file_size < END)
        throw damaged("File is not a zip file");
    unsigned long long end_at = file_size - END;
    Text end = bytes_at(end_at, END);
    if (!starts_with(end, "PK\x05\x06") || number(end, 20, 2) != 0) {
        const unsigned long long tail_at = file_size > COMMENT + END ? file_size - COMMENT - END : 0;
        const Text tail = bytes_at(tail_at, COMMENT + END);
        const size_t found = tail.rfind("PK\x05\x06");
        if (found == NONE || tail.size() - found < END)
            throw damaged("File is not a zip file");
        end = tail.substr(found, END);
        end_at = tail_at + found;
    }
    unsigned long long directory_size = number(end, 12, 4), directory_offset = number(end, 16, 4);
    unsigned long long directory_end = end_at;
    // A large archive keeps wider numbers in a second end record, found through a locator.
    const Text locator = end_at >= LOCATOR ? bytes_at(end_at - LOCATOR, LOCATOR) : "";
    if (starts_with(locator, "PK\x06\x07")) {
        if (number(locator, 4, 4) != 0 || number(locator, 16, 4) > 1)
            throw damaged("zipfiles that span multiple disks are not supported");
        const unsigned long long said_at = number(locator, 8, 8);
        if (end_at < LOCATOR + WIDE_END || said_at > end_at - LOCATOR - WIDE_END)
            throw damaged("Corrupt zip64 end of central directory locator");
        const unsigned long long before_locator = end_at - LOCATOR - WIDE_END;
        Text wide = bytes_at(said_at, WIDE_END);
        unsigned long long extension = before_locator - said_at;  // data of its own after the record
        // Data in front of the archive moves the record from where the locator says it is.
        if (!starts_with(wide, "PK\x06\x06") && said_at != before_locator) {
            wide = bytes_at(before_locator, WIDE_END);
            extension = 0;
        }
        if (!starts_with(wide, "PK\x06\x06"))
            throw damaged("Zip64 end of central directory record not found");
        directory_size = number(wide, 40, 8);
        directory_offset = number(wide, 48, 8);
        if (directory_size > said_at || directory_offset != said_at - directory_size
            || number(wide, 4, 8) != WIDE_END - 12 + extension)
            throw damaged("Corrupt zip64 end of central directory record");
        directory_end = before_locator - extension;
    }
    if (directory_size > directory_end)
        throw damaged("Bad offset for central directory");
    // Data in front of the archive shifts every offset it records.
    const unsigned long long directory_at = directory_end - directory_size, shift = directory_at - directory_offset;
    const Text directory = bytes_at(directory_at, static_cast<size_t>(directory_size));
    for (size_t at = 0; at < directory_size;) {
        if (at + ENTRY > directory.size())
            throw damaged("Truncated central directory");
        if (directory.compare(at, 4, "PK\x01\x02") != 0)
            throw damaged("Bad magic number for central directory");
        const size_t name_size = number(directory, at + 28, 2), extra_size = number(directory, at + 30, 2);
        const Text written = directory.substr(at + ENTRY, name_size);
        ZipMember member;
        member.flags = static_cast<unsigned>(number(directory, at + 8, 2));
        member.original = name_text(written, member.flags);
        member.name = sanitized(member.original);
        const unsigned version = static_cast<unsigned char>(directory[at + 6]);
        if (version > NEWEST_VERSION)
            throw Failure::runtime("zip file version " + std::to_string(version / 10) + "." + std::to_string(version % 10));
        member.method = static_cast<unsigned>(number(directory, at + 10, 2));
        member.crc = static_cast<unsigned long>(number(directory, at + 16, 4));
        member.packed_size = number(directory, at + 20, 4);
        member.size = number(directory, at + 24, 4);
        unsigned long long header_offset = number(directory, at + 42, 4);
        const unsigned long name_sum = crc32(0, reinterpret_cast<const Bytef *>(written.data()), static_cast<uInt>(written.size()));
        read_extra(directory.substr(std::min(at + ENTRY + name_size, directory.size()), extra_size), name_sum, header_offset, member);
        member.header_offset = static_cast<long long>(header_offset + shift);
        members.push_back(std::move(member));
        at += ENTRY + name_size + extra_size + number(directory, at + 32, 2);
    }
    // A member's data ends before the next member starts, or the directory after the last one.
    std::vector<ZipMember *> last_first;
    for (ZipMember &member : members)
        last_first.push_back(&member);
    std::stable_sort(last_first.begin(), last_first.end(),
                     [](const ZipMember *one, const ZipMember *other) { return one->header_offset > other->header_offset; });
    long long next_start = static_cast<long long>(directory_at);
    for (ZipMember *member : last_first) {
        member->end_offset = next_start;
        next_start = member->header_offset;
    }
}

const ZipMember &ZipArchive::member(const Text &name) const {
    const auto found = std::find_if(members.rbegin(), members.rend(), [&](const ZipMember &member) { return member.name == name; });
    if (found == members.rend())
        throw Failure::key("There is no item named " + repr(name) + " in the archive");
    return *found;
}

Text ZipArchive::read(const ZipMember &member, size_t limit) {
    if (member.header_offset < 0 || static_cast<unsigned long long>(member.header_offset) > file_size)
        throw damaged("Truncated file header");
    file.seek(member.header_offset);
    const Text header = file.read(HEADER);
    if (header.size() != HEADER)
        throw damaged("Truncated file header");
    if (!starts_with(header, "PK\x03\x04"))
        throw damaged("Bad magic number for file header");
    const size_t name_size = number(header, 26, 2), extra_size = number(header, 28, 2);
    const Text written = file.read(name_size);
    if (member.flags & PATCHED)
        throw Failure::runtime("compressed patched data (flag bit 5)");
    if (member.flags & STRONGLY_ENCRYPTED)
        throw Failure::runtime("strong encryption (flag bit 6)");
    if (name_text(written, static_cast<unsigned>(number(header, 6, 2))) != member.original)
        throw damaged("File name in directory " + repr(member.original) + " and header " + repr(written) + " differ.");
    const long long data_at = member.header_offset + static_cast<long long>(HEADER + name_size + extra_size);
    if (member.end_offset < data_at || member.packed_size > static_cast<unsigned long long>(member.end_offset - data_at))
        throw damaged("Overlapped entries: " + repr(member.original) + " (possible zip bomb)");
    if (member.flags & ENCRYPTED)
        throw Failure::runtime("File " + repr(member.name) + " is encrypted, password required for extraction");
    if (member.method != STORED && member.method != DEFLATED)
        throw Failure::runtime("That compression method is not supported");
    file.seek(data_at);

    const size_t wanted = static_cast<size_t>(std::min<unsigned long long>(limit, member.size));
    if (!wanted)
        return "";
    Text contents;
    bool ended = false;  // the packed data said so itself
    if (member.method == STORED) {
        contents = file.read(wanted);
        if (contents.size() != wanted)
            throw damaged("Truncated file " + repr(member.name));
    } else {
        Inflater inflater;
        z_stream &stream = inflater.stream;
        contents.resize(wanted);
        stream.next_out = reinterpret_cast<Bytef *>(contents.data());
        stream.avail_out = static_cast<uInt>(wanted);
        Text packed;
        for (unsigned long long left = member.packed_size; stream.avail_out && !ended;) {
            if (!stream.avail_in) {
                packed = file.read(static_cast<size_t>(std::min<unsigned long long>(left, 64 * 1024)));
                if (packed.empty())
                    throw damaged("Truncated file " + repr(member.name));
                left -= packed.size();
                stream.next_in = reinterpret_cast<Bytef *>(packed.data());
                stream.avail_in = static_cast<uInt>(packed.size());
            }
            const int status = inflate(&stream, Z_NO_FLUSH);
            if (status != Z_OK && status != Z_STREAM_END)
                throw damaged("Error " + std::to_string(status) + " while decompressing data"
                              + (stream.msg ? Text(": ") + stream.msg : ""));
            ended = status == Z_STREAM_END;
        }
        contents.resize(wanted - stream.avail_out);
    }
    // A member read to its end is checked against the sum the archive keeps of it.
    const bool whole = ended || contents.size() == member.size;
    if (whole && crc32(0, reinterpret_cast<const Bytef *>(contents.data()), static_cast<uInt>(contents.size())) != member.crc)
        throw damaged("Bad CRC-32 for file " + repr(member.name));
    return contents;
}
