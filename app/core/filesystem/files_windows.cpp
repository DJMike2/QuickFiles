// The file system on Windows: system calls, answered the way Python's os and pathlib answer.
// A file's identity is the one os.stat gives, which the journals written so far hold.
#include "filesystem/files.h"
#include "text.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>

#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstring>
#include <cwchar>
#include <unordered_set>

namespace {

// A reparse point that stands for another name: a symbolic link or a junction.
constexpr DWORD NAME_SURROGATE = 0x20000000;
// What read_link answers for a reparse point that is neither.
constexpr DWORD NOT_A_LINK = ~0UL;

bool has_null(const Text &path) {
    return path.find('\0') != NONE;
}

// The path as the Windows functions take it.
std::wstring wide(const Text &path) {
    std::wstring units;
    for (const char32_t character : characters(path)) {
        if (character >= 0x10000) {
            units += static_cast<wchar_t>(0xD800 + ((character - 0x10000) >> 10));
            units += static_cast<wchar_t>(0xDC00 + ((character - 0x10000) & 0x3FF));
        } else {
            units += static_cast<wchar_t>(character);
        }
    }
    return units;
}

std::wstring system_path(const Text &path) {
    if (has_null(path))
        throw Failure::value("embedded null character in path");
    return wide(path);
}

// A name the Windows functions return. Half of a pair alone stays as it is.
Text narrow(const std::wstring &units) {
    Characters all;
    for (size_t at = 0; at < units.size(); ++at) {
        char32_t character = units[at];
        if (character >= 0xD800 && character < 0xDC00 && at + 1 < units.size() && units[at + 1] >= 0xDC00 && units[at + 1] < 0xE000)
            character = 0x10000 + ((character - 0xD800) << 10) + (units[++at] - 0xDC00);
        all += character;
    }
    return utf8(all);
}

// The errno Python gives an OSError for a Windows error, for the errors that files give.
int errno_of(DWORD error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DRIVE:
    case ERROR_NO_MORE_FILES:
    case ERROR_BAD_NETPATH:
    case ERROR_BAD_NET_NAME:
    case ERROR_BAD_PATHNAME:
    case ERROR_FILENAME_EXCED_RANGE:
        return ENOENT;
    case ERROR_INVALID_HANDLE:
    case ERROR_INVALID_TARGET_HANDLE:
    case ERROR_DIRECT_ACCESS_HANDLE:
        return EBADF;
    case ERROR_ARENA_TRASHED:
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_INVALID_BLOCK:
    case ERROR_NOT_ENOUGH_QUOTA:
        return ENOMEM;
    case ERROR_ACCESS_DENIED:
    case ERROR_CURRENT_DIRECTORY:
    case ERROR_NETWORK_ACCESS_DENIED:
    case ERROR_CANNOT_MAKE:
    case ERROR_FAIL_I24:
    case ERROR_DRIVE_LOCKED:
    case ERROR_SEEK_ON_DEVICE:
    case ERROR_NOT_LOCKED:
    case ERROR_LOCK_FAILED:
        return EACCES;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS:
        return EEXIST;
    case ERROR_NOT_SAME_DEVICE:
        return EXDEV;
    case ERROR_DIRECTORY:
        return ENOTDIR;
    case ERROR_TOO_MANY_OPEN_FILES:
        return EMFILE;
    case ERROR_DISK_FULL:
        return ENOSPC;
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA:
        return EPIPE;
    case ERROR_DIR_NOT_EMPTY:
        return ENOTEMPTY;
    case ERROR_NO_UNICODE_TRANSLATION:
        return EILSEQ;
    default:
        // Write protection, a drive that is not ready, a file in use and the errors around them.
        return error >= ERROR_WRITE_PROTECT && error <= ERROR_SHARING_BUFFER_EXCEEDED ? EACCES : EINVAL;
    }
}

[[noreturn]] void fail(DWORD error, const Text &path) {
    throw Failure::os(errno_of(error), path);
}

// An open file or folder that closes itself.
struct Handle {
    explicit Handle(HANDLE handle) : handle(handle) {}
    ~Handle() { close(); }
    Handle(const Handle &) = delete;
    Handle &operator=(const Handle &) = delete;

    explicit operator bool() const { return handle != INVALID_HANDLE_VALUE; }
    void close() {
        if (handle != INVALID_HANDLE_VALUE)
            ::CloseHandle(handle);
        handle = INVALID_HANDLE_VALUE;
    }

    HANDLE handle;
};

// A new file opened to be written, never an existing item; it closes itself.
struct NewFile {
    explicit NewFile(const Text &path)
        : path(path), handle(::_wopen(system_path(path).c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT,
                                      _S_IREAD | _S_IWRITE)) {
        if (handle < 0)
            throw Failure::os(errno, path);
    }
    ~NewFile() { ::_close(handle); }
    NewFile(const NewFile &) = delete;
    NewFile &operator=(const NewFile &) = delete;

    void write(const char *bytes, size_t size) {
        if (::_write(handle, bytes, static_cast<unsigned>(size)) != static_cast<int>(size))
            throw Failure::os(errno, path);
    }

    // Everything written is on the disk once this returns.
    void save() {
        if (::_commit(handle) != 0)
            throw Failure::os(errno, path);
    }

    Text path;
    int handle;
};

// ---- os.stat and os.lstat

// What is read of a file: its facts, and its times as Windows counts them.
struct Facts {
    Info info;
    long long accessed = 0, written = 0;  // 100 ns since 1601
};

long long ticks(const FILETIME &time) {
    return static_cast<long long>(time.dwHighDateTime) << 32 | time.dwLowDateTime;
}

// A Windows time as nanoseconds since 1970.
long long nanoseconds(long long ticks) {
    return (ticks / 10000000 - 11644473600LL) * 1000000000LL + ticks % 10000000 * 100;
}

// st_mode: Windows keeps one permission, read-only, and Python takes a file with a program's
// extension for one that can be run.
unsigned long long mode_of(DWORD attributes, DWORD tag, const std::wstring &path) {
    const bool folder = attributes & FILE_ATTRIBUTE_DIRECTORY;
    unsigned long long mode = (folder ? 0040000 | 0111 : 0100000) | (attributes & FILE_ATTRIBUTE_READONLY ? 0444 : 0666);
    if (attributes & FILE_ATTRIBUTE_REPARSE_POINT && tag == IO_REPARSE_TAG_SYMLINK)
        mode = (mode & ~0170000ULL) | 0120000;
    const size_t dot = path.rfind(L'.');
    if (!folder && dot != std::wstring::npos)
        for (const wchar_t *program : {L".exe", L".bat", L".cmd", L".com"})
            if (::_wcsicmp(path.c_str() + dot, program) == 0)
                mode |= 0111;
    return mode;
}

// What a folder's listing tells of an entry: no identity, and times as the folder holds them.
Facts facts_from(const WIN32_FIND_DATAW &found, const std::wstring &path) {
    const DWORD tag = found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT ? found.dwReserved0 : 0;
    Facts facts;
    facts.accessed = ticks(found.ftLastAccessTime);
    facts.written = ticks(found.ftLastWriteTime);
    facts.info.mode = mode_of(found.dwFileAttributes, tag, path);
    facts.info.size = static_cast<long long>(found.nFileSizeHigh) << 32 | found.nFileSizeLow;
    facts.info.modified = nanoseconds(facts.written);
    facts.info.changed = nanoseconds(ticks(found.ftCreationTime));
    facts.info.attributes = found.dwFileAttributes;
    facts.info.junction = tag == IO_REPARSE_TAG_MOUNT_POINT;
    return facts;
}

// The entry of the folder above that names the path; false with the Windows error set.
bool listed(std::wstring path, WIN32_FIND_DATAW &found) {
    const auto separator = [&] { return path.back() == L'\\' || path.back() == L'/'; };
    if (!path.empty() && separator()) {
        while (path.size() > 1 && separator())
            path.pop_back();
        if (path.size() == 1 || (path.size() == 2 && path[1] == L':'))
            return false;
    }
    const HANDLE search = ::FindFirstFileW(path.c_str(), &found);
    if (search == INVALID_HANDLE_VALUE)
        return false;
    ::FindClose(search);
    return true;
}

// os.stat(path), or os.lstat(path) when links are not followed. The Windows error when it fails.
DWORD read_facts(const std::wstring &path, bool follow, Facts &facts) {
    const DWORD flags = FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT);
    Handle file(::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, 0, nullptr, OPEN_EXISTING, flags, nullptr));
    bool unfollowed = false;  // a link the system could not follow, opened itself in its place
    if (!file) {
        const DWORD error = ::GetLastError();
        if (error == ERROR_ACCESS_DENIED || error == ERROR_SHARING_VIOLATION) {
            // The file itself cannot be opened; the folder above still lists it.
            WIN32_FIND_DATAW found;
            if (!listed(path, found)) {
                const DWORD missing = ::GetLastError();
                return missing == ERROR_FILE_NOT_FOUND || missing == ERROR_PATH_NOT_FOUND || missing == ERROR_NOT_READY
                               || missing == ERROR_BAD_NET_NAME
                           ? missing
                           : error;
            }
            if (found.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT && (follow || !(found.dwReserved0 & NAME_SURROGATE)))
                return error;
            facts = facts_from(found, path);
            return 0;
        }
        if (error == ERROR_INVALID_PARAMETER) {
            // The console is opened to be read or not at all.
            file.handle = ::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES | GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                        OPEN_EXISTING, flags, nullptr);
        } else if (error == ERROR_CANT_ACCESS_FILE && follow) {
            file.handle = ::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, 0, nullptr, OPEN_EXISTING,
                                        flags | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            follow = false;
            unfollowed = true;
        }
        if (!file)
            return error;
    }

    const DWORD type = ::GetFileType(file.handle);
    if (type != FILE_TYPE_DISK) {
        if (type == FILE_TYPE_UNKNOWN && ::GetLastError() != 0)
            return ::GetLastError();
        // A device or a pipe has a kind and nothing else.
        const DWORD attributes = ::GetFileAttributesW(path.c_str());
        facts = Facts();
        if (attributes != INVALID_FILE_ATTRIBUTES && attributes & FILE_ATTRIBUTE_DIRECTORY)
            facts.info.mode = 0040000;
        else if (type == FILE_TYPE_CHAR)
            facts.info.mode = 0020000;
        else if (type == FILE_TYPE_PIPE)
            facts.info.mode = 0010000;
        return 0;
    }

    DWORD tag = 0;
    if (!follow) {
        FILE_ATTRIBUTE_TAG_INFO tagged = {};
        if (!::GetFileInformationByHandleEx(file.handle, FileAttributeTagInfo, &tagged, sizeof tagged)) {
            const DWORD error = ::GetLastError();
            if (error != ERROR_INVALID_PARAMETER && error != ERROR_INVALID_FUNCTION && error != ERROR_NOT_SUPPORTED)
                return error;
        } else if (tagged.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            tag = tagged.ReparseTag;
            if (tag & NAME_SURROGATE) {
                if (unfollowed)
                    return ERROR_CANT_ACCESS_FILE;
            } else if (!unfollowed) {
                // Not a link: what it stands for is read, as for any other file.
                file.close();
                return read_facts(path, true, facts);
            }
        }
    }

    BY_HANDLE_FILE_INFORMATION held;
    FILE_BASIC_INFO basic;
    if (!::GetFileInformationByHandle(file.handle, &held)
        || !::GetFileInformationByHandleEx(file.handle, FileBasicInfo, &basic, sizeof basic)) {
        const DWORD error = ::GetLastError();
        if (error != ERROR_INVALID_PARAMETER && error != ERROR_INVALID_FUNCTION && error != ERROR_NOT_SUPPORTED)
            return error;
        // A volume or a whole disk.
        facts = Facts();
        facts.info.mode = 0060000;
        return 0;
    }
    FILE_ID_INFO id;
    const bool identified = ::GetFileInformationByHandleEx(file.handle, FileIdInfo, &id, sizeof id);

    facts = Facts();
    facts.accessed = basic.LastAccessTime.QuadPart;
    facts.written = basic.LastWriteTime.QuadPart;
    Info &info = facts.info;
    info.mode = mode_of(held.dwFileAttributes, tag, path);
    info.size = static_cast<long long>(held.nFileSizeHigh) << 32 | held.nFileSizeLow;
    info.device = identified ? id.VolumeSerialNumber : held.dwVolumeSerialNumber;
    if (identified) {
        std::memcpy(&info.inode, id.FileId.Identifier, 8);
        std::memcpy(&info.inode_high, id.FileId.Identifier + 8, 8);
    }
    if (!info.inode && !info.inode_high)
        info.inode = static_cast<unsigned long long>(held.nFileIndexHigh) << 32 | held.nFileIndexLow;
    info.modified = nanoseconds(facts.written);
    info.changed = nanoseconds(basic.CreationTime.QuadPart);  // Python 3.12 still gives the creation time as st_ctime
    info.attributes = held.dwFileAttributes;
    info.junction = tag == IO_REPARSE_TAG_MOUNT_POINT;
    return 0;
}

// ---- os.listdir and os.scandir

// Each entry of a folder but "." and "..", until one is refused. A folder that cannot be listed
// is a Failure; with none_when_missing, a listing that finds nothing has no entries instead.
template <typename Entry>
void each_entry(const Text &path, bool none_when_missing, Entry entry) {
    std::wstring pattern = system_path(path);
    if (!pattern.empty()) {
        if (pattern.back() != L'\\' && pattern.back() != L'/' && pattern.back() != L':')
            pattern += L'\\';
        pattern += L"*.*";
    }
    WIN32_FIND_DATAW found;
    const HANDLE search = ::FindFirstFileW(pattern.c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) {
        if (none_when_missing && ::GetLastError() == ERROR_FILE_NOT_FOUND)
            return;
        fail(::GetLastError(), path);
    }
    DWORD error = 0;
    while (true) {
        const bool dots = std::wcscmp(found.cFileName, L".") == 0 || std::wcscmp(found.cFileName, L"..") == 0;
        if (!dots && !entry(found))
            break;
        if (!::FindNextFileW(search, &found)) {
            if (::GetLastError() != ERROR_NO_MORE_FILES)
                error = ::GetLastError();
            break;
        }
    }
    ::FindClose(search);
    if (error)
        fail(error, path);
}

// ---- Path.resolve(), after ntpath.realpath

struct Parts {
    Text drive, root, rest;
};

// ntpath.splitroot(path): "C:" or "\\server\share", the separator after it, and what follows.
Parts split_root(const Text &path) {
    Text plain = path;
    std::replace(plain.begin(), plain.end(), '/', '\\');
    const auto at = [&](size_t index, char character) { return index < plain.size() && plain[index] == character; };
    if (at(0, '\\')) {
        if (!at(1, '\\'))
            return {"", path.substr(0, 1), path.substr(1)};
        const size_t server = lowered(plain.substr(0, 8)) == "\\\\?\\unc\\" ? 8 : 2;
        const size_t share = plain.find('\\', server);
        const size_t end = share == NONE ? NONE : plain.find('\\', share + 1);
        if (end == NONE)
            return {path, "", ""};
        return {path.substr(0, end), path.substr(end, 1), path.substr(end + 1)};
    }
    if (at(1, ':'))
        return at(2, '\\') ? Parts{path.substr(0, 2), path.substr(2, 1), path.substr(3)} : Parts{path.substr(0, 2), "", path.substr(2)};
    return {"", "", path};
}

bool is_separator(char character) {
    return character == '\\' || character == '/';
}

// ntpath.join(first, second)
Text nt_join(const Text &first, const Text &second) {
    Parts result = split_root(first);
    const Parts added = split_root(second);
    const bool other_drive = !added.drive.empty() && lower(added.drive) != lower(result.drive);
    if (!added.root.empty() || other_drive) {
        // The second path starts again from a root or from another drive.
        if (other_drive || !added.drive.empty() || result.drive.empty())
            result.drive = added.drive;
        result.root = added.root;
        result.rest = added.rest;
    } else {
        if (!added.drive.empty())
            result.drive = added.drive;  // the same drive, written in another case
        if (!result.rest.empty() && !is_separator(result.rest.back()))
            result.rest += '\\';
        result.rest += added.rest;
    }
    // A share is followed by a separator.
    if (!result.rest.empty() && result.root.empty() && !result.drive.empty() && result.drive.back() != ':'
        && !is_separator(result.drive.back()))
        return result.drive + '\\' + result.rest;
    return result.drive + result.root + result.rest;
}

// ntpath.split(path): the folder and the last name.
std::pair<Text, Text> nt_split(const Text &path) {
    const Parts parts = split_root(path);
    size_t cut = parts.rest.size();
    while (cut && !is_separator(parts.rest[cut - 1]))
        --cut;
    Text head = parts.rest.substr(0, cut);
    head.erase(head.find_last_not_of("\\/") + 1);
    return {parts.drive + parts.root + head, parts.rest.substr(cut)};
}

// ntpath.isabs(path)
bool nt_isabs(const Text &path) {
    Text start = path.substr(0, 3);
    std::replace(start.begin(), start.end(), '/', '\\');
    return starts_with(start, "\\") || (start.size() == 3 && start[1] == ':' && start[2] == '\\');
}

// ntpath.normpath(path): one kind of separator, no empty or "." names, ".." taken with the name before it.
Text nt_normpath(const Text &path) {
    Text plain = path;
    std::replace(plain.begin(), plain.end(), '/', '\\');
    const Parts parts = split_root(plain);
    std::vector<Text> names;
    for (size_t start = 0, end = 0; start <= parts.rest.size(); start = end + 1) {
        end = std::min(parts.rest.find('\\', start), parts.rest.size());
        const Text name = parts.rest.substr(start, end - start);
        if (name.empty() || name == ".")
            continue;
        if (name != "..")
            names.push_back(name);
        else if (!names.empty() && names.back() != "..")
            names.pop_back();
        else if (parts.root.empty())
            names.push_back(name);
    }
    Text result = parts.drive + parts.root;
    if (result.empty() && names.empty())
        return ".";
    for (size_t index = 0; index < names.size(); ++index)
        result += (index ? "\\" : "") + names[index];
    return result;
}

// os.path._getfinalpathname(path): the path of what the system opens, every link followed. The
// Windows error when it cannot be opened.
DWORD final_path(const Text &path, Text &final) {
    const Handle file(::CreateFileW(wide(path).c_str(), 0, 0, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!file)
        return ::GetLastError();
    std::wstring name(MAX_PATH, L'\0');
    while (true) {
        const DWORD length = ::GetFinalPathNameByHandleW(file.handle, name.data(), static_cast<DWORD>(name.size()), VOLUME_NAME_DOS);
        if (!length)
            return ::GetLastError();
        const bool fits = length < name.size();
        name.resize(length);
        if (fits)
            break;
    }
    final = narrow(name);
    return 0;
}

// os.readlink(path): where a link or a junction leads. The Windows error when it cannot be read,
// NOT_A_LINK for a reparse point of another kind.
DWORD read_link(const Text &path, Text &target) {
    // What the system returns: the tag, two lengths, then where the names are, and the names.
    // A symbolic link has four more bytes before its names.
    struct Header {
        ULONG tag;
        USHORT length, reserved, target_offset, target_length, shown_offset, shown_length;
    };
    char data[MAXIMUM_REPARSE_DATA_BUFFER_SIZE];
    DWORD size = 0;
    {
        const Handle link(::CreateFileW(wide(path).c_str(), 0, 0, nullptr, OPEN_EXISTING,
                                        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr));
        if (!link || !::DeviceIoControl(link.handle, FSCTL_GET_REPARSE_POINT, nullptr, 0, data, sizeof data, &size, nullptr))
            return ::GetLastError();
    }
    Header header;
    std::memcpy(&header, data, sizeof header);
    if (header.tag != IO_REPARSE_TAG_SYMLINK && header.tag != IO_REPARSE_TAG_MOUNT_POINT)
        return NOT_A_LINK;
    const char *names = data + sizeof header + (header.tag == IO_REPARSE_TAG_SYMLINK ? sizeof(ULONG) : 0);
    std::wstring name(header.target_length / sizeof(wchar_t), L'\0');
    std::memcpy(name.data(), names + header.target_offset, name.size() * sizeof(wchar_t));
    // The system's own form of a full path, as programs write it.
    if (name.size() > 4 && name.compare(0, 4, L"\\??\\") == 0)
        name[1] = L'\\';
    target = narrow(name);
    return 0;
}

bool one_of(DWORD error, std::initializer_list<DWORD> errors) {
    return std::find(errors.begin(), errors.end(), error) != errors.end();
}

// Where a chain of links leads, as far as it can be read; false when reading one fails for a
// reason that is not expected of a path.
bool follow_links(Text &path) {
    std::unordered_set<Text> seen;
    while (seen.insert(normcase(path)).second) {
        Text target;
        const DWORD error = read_link(path, target);
        if (error == NOT_A_LINK
            || one_of(error, {ERROR_INVALID_FUNCTION, ERROR_FILE_NOT_FOUND, ERROR_PATH_NOT_FOUND, ERROR_ACCESS_DENIED, ERROR_NOT_READY,
                              ERROR_SHARING_VIOLATION, ERROR_NOT_SUPPORTED, ERROR_BAD_NET_NAME, ERROR_INVALID_PARAMETER,
                              ERROR_NOT_A_REPARSE_POINT, ERROR_INVALID_REPARSE_DATA, ERROR_REPARSE_TAG_INVALID}))
            break;
        if (error)
            return false;
        if (!nt_isabs(target)) {
            // A relative target starts at the link's own folder; only a symbolic link is known to mean that.
            Facts facts;
            if (read_facts(wide(path), false, facts) != 0 || !facts.info.symlink())
                break;
            target = nt_normpath(nt_join(nt_split(path).first, target));
        }
        path = target;
    }
    return true;
}

// The final path of as much of the path as there is, and the rest of it added as written.
Text final_path_of_existing(Text path) {
    Text tail;
    while (!path.empty()) {
        Text final;
        const DWORD error = final_path(path, final);
        if (!error)
            return tail.empty() ? final : nt_join(final, tail);
        if (!one_of(error, {ERROR_INVALID_FUNCTION, ERROR_FILE_NOT_FOUND, ERROR_PATH_NOT_FOUND, ERROR_ACCESS_DENIED, ERROR_NOT_READY,
                            ERROR_SHARING_VIOLATION, ERROR_NOT_SUPPORTED, ERROR_BAD_NETPATH, ERROR_NETWORK_ACCESS_DENIED,
                            ERROR_BAD_NET_NAME, ERROR_INVALID_PARAMETER, ERROR_INVALID_NAME, ERROR_BAD_PATHNAME,
                            ERROR_CANT_ACCESS_FILE, ERROR_CANT_RESOLVE_FILENAME}))
            fail(error, path);
        // The system could not follow a link here; it is followed by reading it.
        Text followed = path;
        if (follow_links(followed) && followed != path)
            return tail.empty() ? followed : nt_join(followed, tail);
        const auto [head, name] = nt_split(path);
        if (!head.empty() && name.empty())
            return head + tail;
        tail = tail.empty() ? name : nt_join(name, tail);
        path = head;
    }
    return tail;
}

// ---- the user's folders

// os.environ[name], or nothing.
std::optional<Text> variable(const char *name) {
    const std::wstring wanted = wide(name);
    std::wstring value(256, L'\0');
    while (true) {
        ::SetLastError(0);
        const DWORD length = ::GetEnvironmentVariableW(wanted.c_str(), value.data(), static_cast<DWORD>(value.size()));
        if (!length && ::GetLastError() == ERROR_ENVVAR_NOT_FOUND)
            return std::nullopt;
        const bool fits = length < value.size();
        value.resize(length);
        if (fits)
            return narrow(value);
    }
}

// ntpath.expanduser("~" + user): the home folder of this user, or of another one beside it.
Text home_of(const Text &user) {
    std::optional<Text> folder = variable("USERPROFILE");
    if (!folder)
        if (const std::optional<Text> path = variable("HOMEPATH"))
            folder = nt_join(variable("HOMEDRIVE").value_or(""), *path);
    if (folder && !user.empty() && user != variable("USERNAME")) {
        // Profiles lie side by side, each under its user's name; anything else is not guessed.
        const auto [profiles, name] = nt_split(*folder);
        if (variable("USERNAME") == name)
            folder = nt_join(profiles, user);
        else
            folder.reset();
    }
    if (!folder || starts_with(*folder, "~"))
        throw Failure::runtime("Could not determine home directory.");
    return *folder;
}

}  // namespace

bool find(const Text &path, Info &info, bool follow) {
    if (has_null(path))
        return false;
    Facts facts;
    const DWORD error = read_facts(wide(path), follow, facts);
    if (!error) {
        info = facts.info;
        return true;
    }
    // The errors pathlib takes to mean "not there".
    const int number = errno_of(error);
    if (number == ENOENT || number == ENOTDIR || number == EBADF || error == ERROR_NOT_READY || error == ERROR_INVALID_NAME
        || error == ERROR_CANT_RESOLVE_FILENAME)
        return false;
    fail(error, path);
}

Info info_of(const Text &path) {
    Facts facts;
    if (const DWORD error = read_facts(system_path(path), true, facts))
        fail(error, path);
    return facts.info;
}

Text resolve(const Text &given) {
    if (has_null(given))
        throw Failure::value("embedded null character in path");
    const Text prefix = "\\\\?\\", share_prefix = "\\\\?\\UNC\\";
    Text path = nt_normpath(given);
    if (normcase(path) == "nul")
        return "\\\\.\\NUL";
    const bool had_prefix = starts_with(path, prefix);
    if (!had_prefix && !nt_isabs(path)) {
        std::wstring current(::GetCurrentDirectoryW(0, nullptr), L'\0');
        current.resize(::GetCurrentDirectoryW(static_cast<DWORD>(current.size()), current.data()));
        path = nt_join(narrow(current), path);
    }
    Text final;
    const DWORD unopened = final_path(path, final);
    path = unopened ? final_path_of_existing(path) : final;
    // The system answers in the long form; the usual form is given back when it names the same item.
    if (!had_prefix && starts_with(path, prefix)) {
        const Text usual = starts_with(path, share_prefix) ? "\\\\" + path.substr(share_prefix.size()) : path.substr(prefix.size());
        const DWORD error = final_path(usual, final);
        if (error ? error == unopened : final == path)
            path = usual;
    }
    // A link that leads back to itself resolves, but cannot be read.
    Facts facts;
    if (read_facts(wide(path), true, facts) == ERROR_CANT_RESOLVE_FILENAME)
        throw Failure::runtime("Symlink loop from " + repr(path));
    return path;
}

std::vector<Text> list_names(const Text &path) {
    std::vector<Text> names;
    each_entry(path, true, [&](const WIN32_FIND_DATAW &found) {
        names.push_back(narrow(found.cFileName));
        return true;
    });
    return names;
}

std::vector<std::pair<Text, Info>> list_entries(const Text &path, size_t limit) {
    std::vector<std::pair<Text, Info>> entries;
    each_entry(path, false, [&](const WIN32_FIND_DATAW &found) {
        if (entries.size() >= limit)
            return false;
        // An entry is not taken for a program by its name: that is told of a file read by itself.
        entries.emplace_back(narrow(found.cFileName), facts_from(found, L"").info);
        return true;
    });
    return entries;
}

Info entry_info(const Text &path) {
    WIN32_FIND_DATAW found;
    if (!listed(system_path(path), found))
        fail(::GetLastError(), path);
    return facts_from(found, L"").info;
}

void make_private_file(const Text &path) {
    const int handle = ::_wopen(system_path(path).c_str(), _O_RDWR | _O_CREAT | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
    if (handle < 0)
        throw Failure::os(errno, path);
    ::_close(handle);
}

void make_folders(const Text &path) {
    const std::wstring folder = system_path(path);
    const Text above = parent_of(path);
    if (above != path && !exists(above)) {
        try {
            make_folders(above);
        } catch (const Failure &failure) {
            // As os.makedirs: what is in the way above shows in the error of the folder itself.
            if (failure.error != EEXIST)
                throw;
        }
    }
    if (::CreateDirectoryW(folder.c_str(), nullptr))
        return;
    const DWORD error = ::GetLastError();
    if (!is_folder(path))
        fail(error, path);
}

void make_folder(const Text &path) {
    if (!::CreateDirectoryW(system_path(path).c_str(), nullptr))
        fail(::GetLastError(), path);
}

void remove_folder(const Text &path) {
    if (!::RemoveDirectoryW(system_path(path).c_str()))
        fail(::GetLastError(), path);
}

void remove_file(const Text &path) {
    const std::wstring file = system_path(path);
    // A link to a folder, or a junction, is removed as the link it is.
    WIN32_FILE_ATTRIBUTE_DATA held;
    WIN32_FIND_DATAW found;
    const bool folder_link = ::GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &held)
                             && held.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY && held.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT
                             && listed(file, found)
                             && (found.dwReserved0 == IO_REPARSE_TAG_SYMLINK || found.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT);
    if (!(folder_link ? ::RemoveDirectoryW(file.c_str()) : ::DeleteFileW(file.c_str())))
        fail(::GetLastError(), path);
}

void move_file(const Text &source, const Text &destination) {
    // Without leave to replace or to copy, a move refuses an occupied destination and another volume.
    if (!::MoveFileExW(system_path(source).c_str(), system_path(destination).c_str(), 0))
        fail(::GetLastError(), source);
}

void copy_file(const Text &source, const Text &destination) {
    Reader original(source);
    bool created = false;
    try {
        {
            NewFile copied(destination);
            created = true;
            std::vector<char> bytes(1024 * 1024);
            while (const size_t count = original.read(bytes.data(), bytes.size()))
                copied.write(bytes.data(), count);
            copied.save();
        }
        copy_facts(source, destination);
    } catch (...) {
        if (created)
            ::_wunlink(wide(destination).c_str());
        throw;
    }
}

void copy_facts(const Text &source, const Text &destination) {
    Facts facts;
    if (const DWORD error = read_facts(system_path(source), true, facts))
        fail(error, source);
    // The times and the one permission Windows keeps, set on what the destination leads to.
    const Handle file(::CreateFileW(system_path(destination).c_str(), FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, 0, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    FILE_BASIC_INFO basic;
    if (!file || !::GetFileInformationByHandleEx(file.handle, FileBasicInfo, &basic, sizeof basic))
        fail(::GetLastError(), destination);
    basic.CreationTime.QuadPart = basic.ChangeTime.QuadPart = 0;  // left as they are
    basic.LastAccessTime.QuadPart = facts.accessed;
    basic.LastWriteTime.QuadPart = facts.written;
    basic.FileAttributes = (basic.FileAttributes & ~FILE_ATTRIBUTE_READONLY) | (facts.info.attributes & FILE_ATTRIBUTE_READONLY);
    if (!basic.FileAttributes)
        basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
    if (!::SetFileInformationByHandle(file.handle, FileBasicInfo, &basic, sizeof basic))
        fail(::GetLastError(), destination);
}

Text home() {
    return clean(home_of(""));
}

Text expand_user(const Text &path) {
    const Text given = clean(path);
    if (names_begin(given) != 0 || given[0] != '~')
        return given;
    const size_t end = std::min(given.find('\\'), given.size());
    const Text folder = clean(home_of(given.substr(1, end - 1)));
    return end == given.size() ? folder : joined(folder, given.substr(end + 1));
}

Text environment(const char *name) {
    return variable(name).value_or("");
}

Text normcase(const Text &value) {
    if (ascii(value)) {
        Text plain = lowered(value);
        std::replace(plain.begin(), plain.end(), '/', '\\');
        return plain;
    }
    std::wstring units = wide(value);
    std::replace(units.begin(), units.end(), L'/', L'\\');
    const int given = static_cast<int>(units.size());
    std::wstring result(::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, units.data(), given, nullptr, 0, nullptr, nullptr, 0),
                        L'\0');
    ::LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, units.data(), given, result.data(), static_cast<int>(result.size()),
                    nullptr, nullptr, 0);
    return narrow(result);
}

bool join_given(const Text &root, const Text &given, Text &path) {
    const Text relative = clean(given);
    const Parts parts = split_root(relative);
    // Absolute: a drive with a separator after it, or a whole share.
    if (!parts.drive.empty() && (!parts.root.empty() || whole_share(parts.drive)))
        return false;
    for (size_t start = names_begin(relative), end = 0; start <= relative.size(); start = end + 1) {
        end = std::min(relative.find('\\', start), relative.size());
        if (relative.compare(start, end - start, "..") == 0)
            return false;
    }
    path = clean(nt_join(root, given));
    return true;
}

Reader::Reader(const Text &path, bool sequential)
    : path(path),
      handle(::_wopen(system_path(path).c_str(), _O_RDONLY | _O_BINARY | _O_NOINHERIT | (sequential ? _O_SEQUENTIAL : 0))) {
    if (handle < 0)
        throw Failure::os(errno, path);
}

Reader::~Reader() {
    ::_close(handle);
}

size_t Reader::read(char *buffer, size_t size) {
    const int count = ::_read(handle, buffer, static_cast<unsigned>(std::min<size_t>(size, INT_MAX)));
    if (count < 0)
        throw Failure::os(errno, path);
    return static_cast<size_t>(count);
}

long long Reader::size() {
    const long long size = ::_filelengthi64(handle);
    if (size < 0)
        throw Failure::os(errno, path);
    return size;
}

void Reader::seek(long long offset) {
    if (::_lseeki64(handle, offset, SEEK_SET) < 0)
        throw Failure::os(errno, path);
}
