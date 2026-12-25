// File categories and defaults shared by scanning and planning.
#pragma once

#include "core.h"

#include <algorithm>
#include <initializer_list>
#include <unordered_set>

using Extensions = std::unordered_set<Text>;

// The extensions of a list such as ".lnk .url".
inline Extensions extensions(const Text &list) {
    Extensions found;
    for (size_t begin = 0; begin < list.size();) {
        const size_t end = std::min(list.find(' ', begin), list.size());
        found.insert(list.substr(begin, end - begin));
        begin = end + 1;
    }
    return found;
}

inline Extensions merged(std::initializer_list<Extensions> sets) {
    Extensions all;
    for (const Extensions &set : sets)
        all.insert(set.begin(), set.end());
    return all;
}

constexpr const char *APP_DATA_DIR_NAME = "DesktopOrganizerAI";

// Broad kinds that search can filter by; a file may belong to more than one.
inline const std::vector<std::pair<Text, Extensions>> SEARCH_KINDS = {
    {"image", extensions(".jpg .jpeg .png .gif .bmp .webp .tiff .tif .svg .ico .heic .raw .cr2 .nef .arw")},
    {"video", extensions(".mp4 .mkv .avi .mov .wmv .flv .webm .m4v .mpg .mpeg .3gp")},
    {"audio", extensions(".mp3 .wav .flac .aac .ogg .wma .m4a .opus")},
    {"document", extensions(".txt .md .doc .docx .rtf .odt .pages .pdf .tex .epub")},
    {"spreadsheet", extensions(".xls .xlsx .csv .ods .numbers .tsv")},
    {"presentation", extensions(".ppt .pptx .odp .key")},
    {"archive", extensions(".zip .tar .gz .7z .rar .bz2 .xz .tgz")},
    {"code", extensions(".py .js .ts .html .htm .css .java .c .cpp .h .cs .go .rs .rb .php .sh .json .yaml "
                        ".yml .xml .toml .ini .cfg .sql .r .kt .swift .m .ipynb .ps1 .bat .cmd")},
    {"installer", extensions(".exe .msi .dmg .pkg .deb .rpm .appimage")},
    {"disk image", extensions(".iso .img .vhd .vhdx .vmdk")},
    {"shortcut", extensions(".lnk .url .desktop")},
    {"ai model", extensions(".gguf .safetensors .onnx .pt .pth .ckpt")},
};
inline const Extensions SHORTCUT_EXTENSIONS = extensions(".lnk .url");
inline const Extensions EXECUTABLE_EXTENSIONS = extensions(
    ".exe .msi .bat .cmd .ps1 .vbs .com .pif .psm1 .psd1 .wsf .hta .msc .cpl .scr "
    ".dmg .pkg .deb .rpm .appimage .command");
inline const Extensions LIBRARY_EXTENSIONS = extensions(".dll .sys .drv .ocx");
inline const Extensions LIVE_DATA_EXTENSIONS = extensions(".pst .ost .sqlite .sqlite3 .vhd .vhdx .vmdk");
// A download in progress belongs to the browser or client writing it; moving it breaks the resume.
inline const Extensions PARTIAL_DOWNLOAD_EXTENSIONS = extensions(".part .partial .crdownload .download .opdownload .filepart");
inline const Extensions CONSERVATIVE_EXTENSIONS = merged(
    {SHORTCUT_EXTENSIONS, EXECUTABLE_EXTENSIONS, LIBRARY_EXTENSIONS, LIVE_DATA_EXTENSIONS, PARTIAL_DOWNLOAD_EXTENSIONS});
inline const Extensions READABLE_EXTENSIONS = extensions(
    ".txt .md .json .yaml .yml .csv .ini .log .cfg .toml .xml .py .js .ts .html .htm .css .java .c .cpp .h .cs .go "
    ".rs .rb .php .sh .r .sql");
