#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "filesystem/location.h"

#include "filesystem/files.h"
#include "text.h"

#include <QStandardPaths>
#include <QString>

#include <algorithm>

namespace {

constexpr const char *LOG = "app.core.location";

// In the order of STANDARD_FOLDERS.
constexpr QStandardPaths::StandardLocation LOCATIONS[] = {
    QStandardPaths::DesktopLocation,  QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation,
    QStandardPaths::PicturesLocation, QStandardPaths::MusicLocation,     QStandardPaths::MoviesLocation};

#ifdef _WIN32

// "a removable drive E:" for the drive of a resolved path; nothing for a path without a drive.
Text drive_of(const Text &path) {
    Text drive = path.substr(0, names_begin(path)), system = environment("SystemDrive");
    drive.erase(drive.find_last_not_of('\\') + 1);
    system.erase(system.find_last_not_of("\\/") + 1);
    if (drive.empty())
        return "";
    const bool holds_system = casefold(system.empty() ? "C:" : system) == casefold(drive);
    const char *kind = "a drive";
    switch (GetDriveTypeW(reinterpret_cast<const wchar_t *>(QString::fromStdString(drive + "\\").utf16()))) {
    case DRIVE_REMOVABLE:
        kind = "a removable drive";
        break;
    case DRIVE_FIXED:
        kind = holds_system ? "the system drive" : "a separate internal drive";
        break;
    case DRIVE_REMOTE:
        kind = "a network drive";
        break;
    case DRIVE_CDROM:
        kind = "an optical disc";
        break;
    }
    return Text(kind) + " " + drive;
}

bool top_of_drive(const Text &path) {
    return names_begin(path) == path.size();
}

#else

// os.path.ismount(path) for a resolved path
bool mount_point(const Text &path) {
    Info own, above;
    if (!find(path, own, false) || own.symlink() || !find(parent_of(path), above, false))
        return false;
    return own.device != above.device || own.inode == above.inode;
}

Text read_all(const Text &path) {
    Reader file(path);
    Text all;
    for (Text part = file.read(4096); !part.empty(); part = file.read(4096))
        all += part;
    return all;
}

#ifndef __APPLE__
// The device mounted there, as the system's table of mounts names it.
Text mounted_device(const Text &mount) {
    Text device;
    for (const Text &line : lines_of(read_all("/proc/self/mounts"))) {
        const Text fields = squeezed(line);
        const size_t first = fields.find(' '), second = fields.find(' ', first + 1);
        if (first == NONE)
            continue;
        // The table writes a space in a path as \040.
        Text where = fields.substr(first + 1, second == NONE ? NONE : second - first - 1);
        for (size_t at = where.find("\\040"); at != NONE; at = where.find("\\040", at + 1))
            where.replace(at, 4, " ");
        if (clean(where) == mount)
            device = fields.substr(0, first);
    }
    return device;
}

// Whether the system says the device can be taken out: a USB stick, a memory card.
bool removable(const Text &device) {
    if (!starts_with(device, "/dev/"))
        return false;
    const Text block = "/sys/class/block/" + name_of(resolve(device));
    // A partition has no such note of its own; the disk it is part of has.
    for (const Text &note : {block + "/removable", parent_of(resolve(block)) + "/removable"}) {
        try {
            return strip(read_all(note)) == "1";
        } catch (const Failure &) {
            // No such note; the next one is read.
        }
    }
    return false;
}

#endif

// "a removable drive mounted at /media/usb" for a resolved path on a drive that is not the
// system's own; nothing for any other path.
Text drive_of(const Text &path) {
    Text mount = path;
    while (!mount_point(mount) && parent_of(mount) != mount)
        mount = parent_of(mount);
    if (mount == "/")
        return "";
#ifndef __APPLE__
    if (removable(mounted_device(mount)))
        return "a removable drive mounted at " + mount;
#endif
    if (within(mount, home()) || starts_with(mount, "/home") || starts_with(mount, "/root"))
        return "";
    return "a separate drive mounted at " + mount;
}

bool top_of_drive(const Text &path) {
    return parent_of(path) == path || mount_point(path);
}

#endif

Text drive_note(const Text &path) {
    try {
        return drive_of(path);
    } catch (const Failure &failure) {
        log(Level::Debug, LOG, "Drive facts unavailable for " + path + ": " + failure.text());
        return "";
    }
}

// The path as a person reads it: inside the home folder it starts with ~.
Text shown(const Text &path, const Text &home_folder) {
    if (path == home_folder)
        return "~";
    return within(path, home_folder) ? "~/" + relative_to(path, home_folder) : path;
}

}  // namespace

Text standard_folder(const Text &name) {
    const auto known = std::find(STANDARD_FOLDERS.begin(), STANDARD_FOLDERS.end(), name);
    if (known == STANDARD_FOLDERS.end())
        return "";
    // Qt reads Windows known-folder redirection and the Linux desktop settings.
    const QString folder = QStandardPaths::writableLocation(LOCATIONS[known - STANDARD_FOLDERS.begin()]);
    return folder.isEmpty() ? "" : clean(folder.toStdString());
}

std::map<Text, Text> standard_folders() {
    const Text home_folder = comparable(resolve(home()));
    std::map<Text, Text> found;
    for (const Text &name : STANDARD_FOLDERS) {
        try {
            const Text folder = standard_folder(name);
            const Text resolved = folder.empty() ? "" : comparable(resolve(folder));
            if (!resolved.empty() && resolved != home_folder)
                found[resolved] = name;
        } catch (const Failure &) {
            // A standard folder that cannot be resolved is not known.
        }
    }
    return found;
}

Text describe_location(const Text &root, const std::map<Text, Text> &standard) {
    const Text folder = resolve(root), home_folder = resolve(home());
    std::vector<Text> notes;
    const auto known = standard.find(comparable(folder));
    if (folder == home_folder)
        notes.push_back("the user's home folder");
    else if (known != standard.end())
        notes.push_back("the user's " + known->second + " folder");
    const Text drive = drive_note(folder);
    if (!drive.empty())
        notes.push_back((top_of_drive(folder) ? "the top folder of " : "on ") + drive);
    Text text = shown(folder, home_folder);
    for (size_t index = 0; index < notes.size(); ++index)
        text += (index ? ", " : " (") + notes[index];
    return notes.empty() ? text : text + ")";
}
