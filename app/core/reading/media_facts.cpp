#include "reading/media_facts.h"

#include "filesystem/file_kinds.h"
#include "filesystem/files.h"
#include "text.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <zlib.h>

namespace {

constexpr size_t TAG_CHARS = 80;
// A header that claims more pixels than this is not believed.
constexpr long long MOST_PIXELS = 178956970;
// The most bytes read of the block a camera wrote, or of the text it was kept as; none is nearly that long.
constexpr long long MOST_BLOCK = 1 << 20;
// EXIF: camera maker, camera model, last change, the directory of camera settings, and inside it the moment of exposure.
constexpr int MAKE = 0x010F, MODEL = 0x0110, CHANGED = 0x0132, SETTINGS = 0x8769, TAKEN = 0x9003;
// TIFF: a picture's width and height, and how it is turned.
constexpr int WIDTH = 0x0100, HEIGHT = 0x0101, ORIENTATION = 0x0112;
// The bytes one TIFF value of each type takes, by the type's number; 0 where no type has the number.
constexpr int VALUE_BYTES[] = {0, 1, 1, 2, 4, 8, 1, 1, 2, 4, 8, 4, 8, 4, 0, 0, 8};
constexpr int ASCII = 2;
// Which byte of a number a format stores first.
constexpr bool LOW_FIRST = true, HIGH_FIRST = false;
const Text PNG_START("\x89PNG\r\n\x1a\n", 8), CAMERA_LABEL("Exif\0\0", 6);

Failure unreadable() { return Failure::value("No picture header that is read here"); }

long long number(std::string_view bytes, bool low_first) {
    long long value = 0;
    for (size_t at = 0; at < bytes.size(); ++at)
        value = value << 8 | static_cast<unsigned char>(bytes[low_first ? bytes.size() - 1 - at : at]);
    return value;
}

// The bytes of a picture file, or of the block a camera wrote into one, by their place.
class Source {
public:
    explicit Source(Reader &opened) : size(opened.size()), file(&opened) {}
    explicit Source(Text block) : size(static_cast<long long>(block.size())), kept(std::move(block)) {}

    const long long size;

    bool holds(long long at, long long count) const { return at >= 0 && count >= 0 && at <= size && count <= size - at; }
    // A Failure when the source ends before these bytes.
    Text bytes(long long at, long long count) {
        const auto kept_end = [&] { return kept_at + static_cast<long long>(kept.size()); };
        if (file && holds(at, count) && (at < kept_at || at + count > kept_end())) {
            // Headers are read in many small pieces, so more is fetched than asked for.
            file->seek(at);
            kept = file->read(static_cast<size_t>(std::max(count, 16384LL)));
            kept_at = at;
        }
        if (!holds(at, count) || at + count > kept_end())
            throw Failure::value("The picture is cut off");
        return kept.substr(static_cast<size_t>(at - kept_at), static_cast<size_t>(count));
    }
    long long number(long long at, long long count, bool low_first) { return ::number(bytes(at, count), low_first); }

private:
    Reader *file = nullptr;  // none behind a block, which is kept whole
    Text kept;
    long long kept_at = 0;
};

// What a camera wrote, as it wrote it: its maker and model, the moment of exposure and of the last change.
struct Camera {
    Text make, model, taken, changed;
};

struct Header {
    long long width = 0, height = 0;
    Camera camera;
};

// ---- TIFF directories, which TIFF pictures and every camera's block are made of

// Where a value of a directory is in the source.
struct Entry {
    int type = 0;
    long long at = 0, size = 0;
};
using Directory = std::map<int, Entry>;

// The entries of the directory at that place, each tag's first. A directory that is cut off keeps
// the entries before the cut.
Directory directory(Source &source, long long at, bool low_first) {
    Directory entries;
    if (!source.holds(at, 2))
        return entries;
    const long long count = source.number(at, 2, low_first);
    long long outside = 0;  // the bytes of all values too long to stand in their entries
    for (long long index = 0; index < count; ++index) {
        const long long entry_at = at + 2 + index * 12;
        if (!source.holds(entry_at, 12))
            break;
        const int tag = static_cast<int>(source.number(entry_at, 2, low_first));
        const int type = static_cast<int>(source.number(entry_at + 2, 2, low_first));
        if (entries.count(tag) || type > 16 || !VALUE_BYTES[type])
            continue;
        Entry entry{type, entry_at + 8, source.number(entry_at + 4, 4, low_first) * VALUE_BYTES[type]};
        if (entry.size > 4) {
            entry.at = source.number(entry_at + 8, 4, low_first);
            outside += entry.size;
            if (outside > source.size)
                continue;
            if (!source.holds(entry.at, entry.size))
                break;
        }
        if (entry.size)
            entries[tag] = entry;
    }
    return entries;
}

// The text of an entry, every byte one character; "" when the directory has no such text.
Text words(Source &source, const Directory &entries, int tag) {
    const auto entry = entries.find(tag);
    if (entry == entries.end() || entry->second.type != ASCII)
        return "";
    Text bytes = source.bytes(entry->second.at, std::min(entry->second.size, MOST_BLOCK));
    if (bytes.back() == '\0')
        bytes.pop_back();
    Characters characters;
    for (const unsigned char byte : bytes)
        characters += byte;
    return utf8(characters);
}

// The first whole number of an entry; -1 when the directory has no such number.
long long whole(Source &source, const Directory &entries, int tag, bool low_first) {
    const auto entry = entries.find(tag);
    if (entry == entries.end())
        return -1;
    // Whole numbers of two or four bytes: plain, signed, and the place of another directory.
    const int type = entry->second.type;
    const bool is_whole = type == 3 || type == 4 || type == 8 || type == 9 || type == 13;
    return is_whole ? source.number(entry->second.at, VALUE_BYTES[type], low_first) : -1;
}

// The byte order of a TIFF source and the place of its first directory; false for any other source.
bool tiff_start(Source &source, bool &low_first, long long &first) {
    if (!source.holds(0, 8))
        return false;
    const Text order = source.bytes(0, 2), version = source.bytes(2, 2);
    low_first = order == "II";
    first = source.number(4, 4, low_first);
    // Some writers store the version's two bytes the wrong way round.
    return (low_first || order == "MM") && (version == Text("*\0", 2) || version == Text("\0*", 2));
}

// What the camera wrote in a directory, and in the directory of settings that one points to.
Camera camera_in(Source &source, const Directory &entries, bool low_first) {
    Camera camera{words(source, entries, MAKE), words(source, entries, MODEL), "", words(source, entries, CHANGED)};
    const long long settings = whole(source, entries, SETTINGS, low_first);
    if (settings >= 0)
        camera.taken = words(source, directory(source, settings, low_first), TAKEN);
    return camera;
}

// What the camera wrote into the block another format carries for it.
Camera camera_of(Text block) {
    for (int labels = 0; labels < 2 && starts_with(block, CAMERA_LABEL); ++labels)
        block.erase(0, CAMERA_LABEL.size());
    Source source(std::move(block));
    bool low_first = false;
    long long first = 0;
    if (!tiff_start(source, low_first, first))
        return {};
    return camera_in(source, directory(source, first, low_first), low_first);
}

Header tiff(Source &source) {
    bool low_first = false;
    long long first = 0;
    if (!tiff_start(source, low_first, first) || !first)
        throw unreadable();
    const Directory entries = directory(source, first, low_first);
    Header header{whole(source, entries, WIDTH, low_first), whole(source, entries, HEIGHT, low_first),
                  camera_in(source, entries, low_first)};
    // Turned on its side, a picture is as wide as it is stored high.
    const long long turned = whole(source, entries, ORIENTATION, low_first);
    if (turned >= 5 && turned <= 8)
        std::swap(header.width, header.height);
    return header;
}

// ---- the other formats

// JPEG: segments, each behind a marker. A frame segment holds the size, and a camera's block has
// segments of its own.
Header jpeg(Source &source) {
    Header header;
    Text block;
    for (long long at = 2; source.holds(at, 2);) {
        const int code = static_cast<int>(source.number(at + 1, 1, HIGH_FIRST));
        // Anything else between two segments is filler.
        if (source.number(at, 1, HIGH_FIRST) != 0xFF || code == 0xFF) {
            ++at;
            continue;
        }
        at += 2;
        // Some markers stand alone, with no segment behind them.
        const bool alone = !code || code == 0xC8 || (code >= 0xD0 && code <= 0xD9) || (code >= 0xF0 && code <= 0xFD);
        if (alone)
            continue;
        if (code < 0xC0)
            throw unreadable();
        const long long length = std::max(source.number(at, 2, HIGH_FIRST), 2LL);
        if (!source.holds(at, length))
            throw unreadable();
        const bool frame = (code <= 0xCF && code != 0xC4 && code != 0xCC) || code == 0xDE;
        if (frame) {
            const Text facts = source.bytes(at + 2, length - 2);
            const bool known = facts.size() >= 6 && facts[0] == 8 && (facts[5] == 1 || facts[5] == 3 || facts[5] == 4);
            if (!known)
                throw unreadable();
            header.height = number(facts.substr(1, 2), HIGH_FIRST);
            header.width = number(facts.substr(3, 2), HIGH_FIRST);
        } else if (code == 0xE1) {
            const Text segment = source.bytes(at + 2, length - 2);
            // A block too long for one segment goes on in the next.
            if (starts_with(segment, CAMERA_LABEL))
                block += block.empty() ? segment : segment.substr(CAMERA_LABEL.size());
        } else if (code == 0xDA) {
            break;  // the picture itself begins
        }
        at += length;
    }
    header.camera = camera_of(std::move(block));
    return header;
}

// zlib.decompress(packed); "" when the bytes are damaged or unpack to more than is read of a block.
Text unpacked(const Text &packed) {
    Text plain(static_cast<size_t>(MOST_BLOCK), '\0');
    uLongf size = static_cast<uLongf>(plain.size());
    const int status = uncompress(reinterpret_cast<Bytef *>(plain.data()), &size, reinterpret_cast<const Bytef *>(packed.data()),
                                  static_cast<uLong>(packed.size()));
    plain.resize(status == Z_OK ? size : 0);
    return plain;
}

// The camera's block from an editor's note of it: a name, a length, then hexadecimal digits in lines.
Text block_in(const Text &note) {
    size_t at = 0;
    for (int line = 0; line < 3; ++line) {
        at = note.find('\n', at);
        if (at == NONE)
            return "";
        ++at;
    }
    Text digits, block;
    for (; at < note.size(); ++at) {
        const unsigned char character = static_cast<unsigned char>(note[at]);
        if (std::isxdigit(character))
            digits += note[at];
        else if (!std::isspace(character))
            return "";
    }
    for (size_t pair = 0; pair + 1 < digits.size(); pair += 2)
        block += static_cast<char>(std::stoi(digits.substr(pair, 2), nullptr, 16));
    return digits.size() % 2 ? "" : block;
}

// PNG: chunks, the first with the size. A camera's block is a chunk of its own, or a note an
// editor kept of it as text, plain or packed. The picture begins at that place of the source.
Header png(Source &source, long long at = 0) {
    static const Text keyword("Raw profile type exif\0", 22);
    Header header;
    Text block, note;
    for (at += 8; source.holds(at, 8);) {
        const long long length = source.number(at, 4, HIGH_FIRST), data = at + 8;
        const Text kind = source.bytes(at + 4, 4);
        // A block found before the picture itself is the one that counts; the rest need not be walked.
        if (kind == "IEND" || (kind == "IDAT" && !block.empty()) || !source.holds(data, length))
            break;
        if (kind == "IHDR" && length == 13) {
            // The chunk's checksum tells a damaged size from a true one.
            const Text checked = source.bytes(at + 4, 4 + length);
            if (crc32(0, reinterpret_cast<const Bytef *>(checked.data()), static_cast<uInt>(checked.size()))
                != static_cast<uLong>(source.number(data + length, 4, HIGH_FIRST)))
                throw unreadable();
            header.width = source.number(data, 4, HIGH_FIRST);
            header.height = source.number(data + 4, 4, HIGH_FIRST);
        } else if (kind == "eXIf") {
            block = source.bytes(data, std::min(length, MOST_BLOCK));
        } else if ((kind == "tEXt" || kind == "zTXt") && length > 22 && source.bytes(data, 22) == keyword) {
            const Text text = source.bytes(data + 22, std::min(length - 22, MOST_BLOCK));
            // Packed text begins with a byte for how it is packed; only one way is known.
            note = kind == "tEXt" ? text : text[0] ? "" : unpacked(text.substr(1));
        }
        at = data + length + 4;
    }
    header.camera = camera_of(block.empty() ? block_in(note) : block);
    return header;
}

// GIF: the size of the screen comes first; the first frame may reach beyond it.
Header gif(Source &source) {
    Header header{source.number(6, 2, LOW_FIRST), source.number(8, 2, LOW_FIRST)};
    // The colors of the screen, when it has its own, come before everything else.
    const long long flags = source.number(10, 1, LOW_FIRST);
    long long at = 13 + (flags & 0x80 ? 3LL << ((flags & 7) + 1) : 0);
    // Until the first frame come blocks of other kinds, each in pieces that end with an empty one.
    for (;;) {
        const long long kind = source.number(at, 1, LOW_FIRST);
        if (kind == ',')
            break;
        if (kind == ';')
            throw unreadable();
        ++at;
        if (kind != '!')
            continue;
        ++at;
        while (const long long piece = source.number(at, 1, LOW_FIRST))
            at += 1 + piece;
        ++at;
    }
    header.width = std::max(header.width, source.number(at + 1, 2, LOW_FIRST) + source.number(at + 5, 2, LOW_FIRST));
    header.height = std::max(header.height, source.number(at + 3, 2, LOW_FIRST) + source.number(at + 7, 2, LOW_FIRST));
    return header;
}

// The size in a Windows bitmap's header, which a BMP file and an icon carry.
Header bitmap(Source &source, long long at) {
    const long long header_size = source.number(at, 4, LOW_FIRST);
    if (!source.holds(at, header_size))
        throw unreadable();
    if (header_size == 12)
        return {source.number(at + 4, 2, LOW_FIRST), source.number(at + 6, 2, LOW_FIRST)};
    static const long long later_sizes[] = {40, 52, 56, 64, 108, 124};
    if (std::find(std::begin(later_sizes), std::end(later_sizes), header_size) == std::end(later_sizes))
        throw unreadable();
    Header header{source.number(at + 4, 4, LOW_FIRST), source.number(at + 8, 4, LOW_FIRST)};
    // Rows stored from the top down are counted with a negative height.
    if (source.number(at + 11, 1, LOW_FIRST) == 0xFF)
        header.height = (1LL << 32) - header.height;
    return header;
}

// ICO: a list of pictures. The largest counts, and of two as large the one with fewer colors.
Header icon(Source &source) {
    long long largest = 0, fewest_colors = 0, picture_at = 0;
    for (long long index = 0, count = source.number(4, 2, LOW_FIRST); index < count; ++index) {
        const Text entry = source.bytes(6 + index * 16, 16);
        // A side of 0 stands for 256.
        const long long width = entry[0] ? static_cast<unsigned char>(entry[0]) : 256;
        const long long height = entry[1] ? static_cast<unsigned char>(entry[1]) : 256;
        const long long bits = number(entry.substr(6, 2), LOW_FIRST), palette = static_cast<unsigned char>(entry[2]);
        const long long colors = bits ? bits : palette > 1 ? static_cast<long long>(std::ceil(std::log2(palette))) : 256;
        if (width * height > largest || (width * height == largest && colors < fewest_colors)) {
            largest = width * height;
            fewest_colors = colors;
            picture_at = number(entry.substr(12, 4), LOW_FIRST);
        }
    }
    if (!largest)
        throw unreadable();
    // The picture's own header has the last word on its size.
    Header header;
    if (source.bytes(picture_at, 8) == PNG_START) {
        header = png(source, picture_at);
        header.camera = {};
    } else {
        // A bitmap in an icon counts its mask as more rows of the same height.
        header = bitmap(source, picture_at);
        header.height /= 2;
    }
    return header;
}

// WebP: the first chunk is one of three kinds, each with the size at its own place. Only the
// extended kind can carry a camera's block.
Header webp(Source &source) {
    const Text start = source.bytes(0, std::min(30LL, source.size)), kind = start.substr(12, 4);
    if (kind == "VP8 " && start.size() == 30 && start.substr(23, 3) == "\x9d\x01\x2a")
        return {number(start.substr(26, 2), LOW_FIRST) & 0x3FFF, number(start.substr(28, 2), LOW_FIRST) & 0x3FFF};
    if (kind == "VP8L" && start.size() >= 25 && start[20] == 0x2F) {
        const long long sizes = number(start.substr(21, 4), LOW_FIRST);
        return {(sizes & 0x3FFF) + 1, (sizes >> 14 & 0x3FFF) + 1};
    }
    if (kind != "VP8X" || start.size() < 30)
        throw unreadable();
    Header header{number(start.substr(24, 3), LOW_FIRST) + 1, number(start.substr(27, 3), LOW_FIRST) + 1};
    const bool has_camera_block = start[20] & 0x08;
    for (long long at = 12; has_camera_block && source.holds(at, 8);) {
        const long long length = source.number(at + 4, 4, LOW_FIRST);
        if (source.bytes(at, 4) == "EXIF") {
            header.camera = camera_of(source.bytes(at + 8, std::min(length, MOST_BLOCK)));
            break;
        }
        at += 8 + length + (length & 1);
    }
    return header;
}

// A picture is known by how it begins, whatever its name says.
Header header_of(Source &source) {
    const Text start = source.bytes(0, std::min(16LL, source.size));
    if (starts_with(start, "\xff\xd8\xff"))
        return jpeg(source);
    if (starts_with(start, PNG_START))
        return png(source);
    if (starts_with(start, "GIF87a") || starts_with(start, "GIF89a"))
        return gif(source);
    if (starts_with(start, "BM"))
        return bitmap(source, 14);
    if (starts_with(start, "RIFF") && start.size() == 16 && start.compare(8, 4, "WEBP") == 0)
        return webp(source);
    if (starts_with(start, Text("\0\0\1\0", 4)))
        return icon(source);
    return tiff(source);
}

// A value on one line, without the padding cameras add.
Text cleaned(Text value) {
    std::replace(value.begin(), value.end(), '\0', ' ');
    return first(squeezed(value), TAG_CHARS);
}

Text picture_facts(const Text &path) {
    Reader file(path);
    Source source(file);
    const Header header = header_of(source);
    if (header.width <= 0 || header.height <= 0 || header.width > MOST_PIXELS / header.height)
        throw unreadable();
    Text facts = std::to_string(header.width) + "x" + std::to_string(header.height) + " pixels";
    const Camera &camera = header.camera;
    const Text &taken = camera.taken.empty() ? camera.changed : camera.taken;
    if (!taken.empty()) {
        // "2024:06:01 10:20:33" reads as "2024-06-01 10:20".
        Text moment = first(cleaned(taken), 16);
        for (size_t colons = 0, at = moment.find(':'); colons < 2 && at != NONE; ++colons, at = moment.find(':', at))
            moment[at] = '-';
        facts += ", taken " + moment;
    }
    const Text make = cleaned(camera.make), model = cleaned(camera.model);
    // "NIKON CORPORATION" and "NIKON D3500": the model already says the maker.
    const bool model_names_maker = !make.empty() && starts_with(casefold(model), casefold(make.substr(0, make.find(' '))));
    const Text name = model_names_maker ? model : strip(make + " " + model);
    return facts + (name.empty() ? ", no camera data" : ", camera: " + name);
}

}  // namespace

Text media_facts(const Text &path, const Text &extension, const RecordingFacts &recording_facts) {
    const Text kind = lower(extension);
    if (extensions_of("image").count(kind)) {
        try {
            return picture_facts(path);
        } catch (const Failure &error) {
            // Any reader error only means the file says nothing about itself.
            log(Level::Debug, "app.core.media_facts", "No media facts: " + path + ": " + describe(error));
            return "";
        }
    }
    const bool video = extensions_of("video").count(kind);
    return recording_facts && (video || extensions_of("audio").count(kind)) ? recording_facts(path, video) : "";
}

Text camera_named(const Text &facts) {
    static const Text lead = "camera: ";
    for (size_t at = facts.find(lead); at != NONE; at = facts.find(lead, at + 1)) {
        const size_t begin = at + lead.size(), end = std::min(facts.find(',', begin), facts.size());
        if (end > begin)
            return facts.substr(begin, end - begin);
    }
    return "";
}
