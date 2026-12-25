// The file system on Linux and macOS: system calls, answered the way Python's os and pathlib answer.
#include "filesystem/files.h"
#include "text.h"

#include <dirent.h>
#include <fcntl.h>
#include <pwd.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <copyfile.h>
#include <stdio.h>
#else
#include <sys/xattr.h>
#endif
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <unordered_map>

namespace {

Info info_from(const struct stat &status) {
    Info info;
    info.mode = status.st_mode;
    info.device = status.st_dev;
    info.inode = status.st_ino;
    info.size = status.st_size;
#ifdef __APPLE__
    // A cloud placeholder must never be opened just to classify or compare it.
    if (status.st_flags & SF_DATALESS)
        info.mode = 0;
    const auto modified = status.st_mtimespec, changed = status.st_ctimespec;
#else
    const auto modified = status.st_mtim, changed = status.st_ctim;
#endif
    info.modified = static_cast<long long>(modified.tv_sec) * 1000000000LL + modified.tv_nsec;
    info.changed = static_cast<long long>(changed.tv_sec) * 1000000000LL + changed.tv_nsec;
    return info;
}

bool has_null(const Text &path) {
    return path.find('\0') != NONE;
}

// The path as a system call takes it.
const char *system_path(const Text &path) {
    if (has_null(path))
        throw Failure::value("embedded null byte");
    return path.c_str();
}

// An open directory that closes itself.
struct Directory {
    explicit Directory(const Text &path) : handle(::opendir(system_path(path))) {
        if (!handle)
            throw Failure::os(errno, path);
    }
    ~Directory() { ::closedir(handle); }
    Directory(const Directory &) = delete;
    Directory &operator=(const Directory &) = delete;

    // The next entry's name, or null at the end.
    const char *next(const Text &path) {
        while (true) {
            errno = 0;
            const dirent *entry = ::readdir(handle);
            if (!entry) {
                if (errno)
                    throw Failure::os(errno, path);
                return nullptr;
            }
            const char *name = entry->d_name;
            if (name[0] != '.' || (name[1] && (name[1] != '.' || name[2])))
                return name;
        }
    }

    DIR *handle;
};

// A new file opened to be written, never an existing item; it closes itself.
struct NewFile {
    explicit NewFile(const Text &path)
        : path(path), handle(::open(system_path(path), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0666)) {
        if (handle < 0)
            throw Failure::os(errno, path);
    }
    ~NewFile() { ::close(handle); }
    NewFile(const NewFile &) = delete;
    NewFile &operator=(const NewFile &) = delete;

    void write(const char *bytes, size_t size) {
        while (size) {
            const ssize_t count = ::write(handle, bytes, size);
            if (count < 0 && errno != EINTR)
                throw Failure::os(errno, path);
            if (count > 0) {
                bytes += count;
                size -= static_cast<size_t>(count);
            }
        }
    }

    // Everything written is on the disk once this returns.
    void save() {
        if (::fsync(handle) != 0)
            throw Failure::os(errno, path);
    }

    Text path;
    int handle;
};

// The extended attributes a file system keeps with a file, where both sides have them.
void copy_attributes(const Text &source, const Text &destination) {
#ifdef __APPLE__
    if (::copyfile(source.c_str(), destination.c_str(), nullptr, COPYFILE_XATTR) != 0 && errno != ENOTSUP)
        throw Failure::os(errno, destination);
#else
    const auto unsupported = [](int error) { return error == ENOTSUP || error == ENODATA || error == EINVAL; };
    Text names(4096, '\0');
    ssize_t listed;
    while ((listed = ::listxattr(source.c_str(), names.data(), names.size())) < 0 && errno == ERANGE)
        names.resize(names.size() * 2);
    if (listed < 0) {
        if (unsupported(errno))
            return;
        throw Failure::os(errno, source);
    }
    Text value(4096, '\0');
    for (const char *name = names.data(); name < names.data() + listed; name += std::strlen(name) + 1) {
        ssize_t size;
        while ((size = ::getxattr(source.c_str(), name, value.data(), value.size())) < 0 && errno == ERANGE)
            value.resize(value.size() * 2);
        if (size >= 0 && ::setxattr(destination.c_str(), name, value.data(), static_cast<size_t>(size), 0) == 0)
            continue;
        // An attribute the destination does not take is left out.
        if (!unsupported(errno) && errno != EPERM && errno != EACCES)
            throw Failure::os(errno, size < 0 ? source : destination);
    }
#endif
}

// ---- Path.resolve(), after posixpath.realpath

Text posix_join(const Text &first, const Text &second) {
    if (!second.empty() && second[0] == '/')
        return second;
    if (first.empty() || first.back() == '/')
        return first + second;
    return first + "/" + second;
}

std::pair<Text, Text> posix_split(const Text &path) {
    const size_t cut = path.rfind('/') + 1;  // 0 when there is no slash
    Text head = path.substr(0, cut), tail = path.substr(cut);
    if (!head.empty() && head.find_first_not_of('/') != NONE)
        head.erase(head.find_last_not_of('/') + 1);
    return {head, tail};
}

Text normpath(const Text &path) {
    if (path.empty())
        return ".";
    size_t slashes = 0;
    while (slashes < path.size() && path[slashes] == '/')
        ++slashes;
    const Text initial = slashes == 0 ? "" : slashes == 2 ? "//" : "/";
    std::vector<Text> parts;
    size_t start = slashes;
    while (start <= path.size()) {
        size_t end = path.find('/', start);
        if (end == NONE)
            end = path.size();
        const Text part = path.substr(start, end - start);
        start = end + 1;
        if (part.empty() || part == ".")
            continue;
        if (part != ".." || (initial.empty() && parts.empty()) || (!parts.empty() && parts.back() == ".."))
            parts.push_back(part);
        else if (!parts.empty())
            parts.pop_back();
    }
    Text result = initial;
    for (size_t index = 0; index < parts.size(); ++index)
        result += (index ? "/" : "") + parts[index];
    return result.empty() ? "." : result;
}

// Each link met so far and where it led; nothing yet for a link that is still being followed.
using Seen = std::unordered_map<Text, std::optional<Text>>;

// path with the names of rest added one by one, every link among them followed. The second value
// is false when a link leads back to itself.
std::pair<Text, bool> join_real(Text path, Text rest, Seen &seen) {
    if (!rest.empty() && rest[0] == '/') {
        rest.erase(0, 1);
        path = "/";
    }
    while (!rest.empty()) {
        const size_t slash = rest.find('/');
        Text name = rest.substr(0, slash);
        rest = slash == NONE ? "" : rest.substr(slash + 1);
        if (name.empty() || name == ".")
            continue;
        if (name == "..") {
            if (path.empty()) {
                path = "..";
            } else {
                auto [head, tail] = posix_split(path);
                path = tail == ".." ? posix_join(posix_join(head, ".."), "..") : head;
            }
            continue;
        }
        const Text next = posix_join(path, name);
        struct stat status;
        if (::lstat(next.c_str(), &status) != 0 || !S_ISLNK(status.st_mode)) {
            path = next;
            continue;
        }
        const auto known = seen.find(next);
        if (known != seen.end()) {
            if (known->second) {
                path = *known->second;
                continue;
            }
            return {posix_join(next, rest), false};
        }
        seen[next] = std::nullopt;
        Text target(4096, '\0');
        ssize_t length;
        while ((length = ::readlink(next.c_str(), target.data(), target.size())) == static_cast<ssize_t>(target.size()))
            target.resize(target.size() * 2);
        if (length < 0)
            throw Failure::os(errno, next);
        target.resize(static_cast<size_t>(length));
        auto [resolved, complete] = join_real(path, target, seen);
        if (!complete)
            return {posix_join(resolved, rest), false};
        path = resolved;
        seen[next] = path;
    }
    return {path, true};
}

// A home folder as pathlib writes it.
Text home_folder(Text folder) {
    folder.erase(folder.find_last_not_of('/') + 1);
    return folder.empty() ? "/" : folder;
}

}  // namespace

bool find(const Text &path, Info &info, bool follow) {
    if (has_null(path))
        return false;
    struct stat status;
    if ((follow ? ::stat(path.c_str(), &status) : ::lstat(path.c_str(), &status)) == 0) {
        info = info_from(status);
        return true;
    }
    // The errors pathlib takes to mean "not there".
    if (errno == ENOENT || errno == ENOTDIR || errno == EBADF || errno == ELOOP)
        return false;
    throw Failure::os(errno, path);
}

Info info_of(const Text &path) {
    struct stat status;
    if (::stat(system_path(path), &status) != 0)
        throw Failure::os(errno, path);
    return info_from(status);
}

Text resolve(const Text &path) {
    if (has_null(path))
        throw Failure::value("embedded null byte");
    Seen seen;
    Text real = join_real("", path, seen).first;
    if (real.empty() || real[0] != '/') {
        Text current(4096, '\0');
        while (!::getcwd(current.data(), current.size())) {
            if (errno != ERANGE)
                throw Failure::os(errno, path);
            current.resize(current.size() * 2);
        }
        real = posix_join(current.c_str(), real);
    }
    real = normpath(real);
    struct stat status;
    if (::stat(real.c_str(), &status) != 0 && errno == ELOOP)
        throw Failure::runtime("Symlink loop from " + repr(real));
    return real;
}

std::vector<Text> list_names(const Text &path) {
    Directory directory(path);
    std::vector<Text> names;
    while (const char *name = directory.next(path))
        names.emplace_back(name);
    return names;
}

std::vector<std::pair<Text, Info>> list_entries(const Text &path, size_t limit) {
    Directory directory(path);
    std::vector<std::pair<Text, Info>> entries;
    while (const char *name = entries.size() < limit ? directory.next(path) : nullptr) {
        struct stat status;
        if (::fstatat(::dirfd(directory.handle), name, &status, AT_SYMLINK_NOFOLLOW) != 0)
            throw Failure::os(errno, joined(path, name));
        entries.emplace_back(name, info_from(status));
    }
    return entries;
}

Info entry_info(const Text &path) {
    struct stat status;
    if (::lstat(system_path(path), &status) != 0)
        throw Failure::os(errno, path);
    return info_from(status);
}

void make_private_file(const Text &path) {
    const int handle = ::open(system_path(path), O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (handle < 0)
        throw Failure::os(errno, path);
    ::close(handle);
}

void make_folders(const Text &path) {
    const char *folder = system_path(path);
    if (::mkdir(folder, 0777) == 0)
        return;
    if (errno == ENOENT && parent_of(path) != path) {
        try {
            make_folders(parent_of(path));
        } catch (const Failure &failure) {
            // As os.makedirs: what is in the way above shows in the error of the folder itself.
            if (failure.error != EEXIST)
                throw;
        }
        if (::mkdir(folder, 0777) == 0)
            return;
    }
    const int error = errno;
    if (!is_folder(path))
        throw Failure::os(error, path);
}

void make_folder(const Text &path) {
    if (::mkdir(system_path(path), 0777) != 0)
        throw Failure::os(errno, path);
}

void remove_folder(const Text &path) {
    if (::rmdir(system_path(path)) != 0)
        throw Failure::os(errno, path);
}

void remove_file(const Text &path) {
    if (::unlink(system_path(path)) != 0)
        throw Failure::os(errno, path);
}

void move_file(const Text &source, const Text &destination) {
#ifdef __APPLE__
    // Refuse collisions atomically, including on volumes that do not support hard links.
    if (::renamex_np(system_path(source), system_path(destination), RENAME_EXCL) != 0)
        throw Failure::os(errno, source);
#else
    // A rename would replace what is at the destination; a new link never does.
    if (::link(system_path(source), system_path(destination)) != 0)
        throw Failure::os(errno, source);
    if (::unlink(source.c_str()) != 0) {
        const int error = errno;
        ::unlink(destination.c_str());
        throw Failure::os(error, source);
    }
#endif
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
            ::unlink(destination.c_str());
        throw;
    }
}

void copy_facts(const Text &source, const Text &destination) {
    struct stat status;
    if (::stat(system_path(source), &status) != 0)
        throw Failure::os(errno, source);
#ifdef __APPLE__
    const timespec times[2] = {status.st_atimespec, status.st_mtimespec};
#else
    const timespec times[2] = {status.st_atim, status.st_mtim};
#endif
    if (::utimensat(AT_FDCWD, system_path(destination), times, 0) != 0)
        throw Failure::os(errno, destination);
    copy_attributes(source, destination);
    if (::chmod(destination.c_str(), status.st_mode & 07777) != 0)
        throw Failure::os(errno, destination);
}

Text home() {
    return expand_user("~");
}

Text expand_user(const Text &path) {
    if (path.empty() || path[0] != '~')
        return path;
    const size_t end = std::min(path.find('/'), path.size());
    const Text user = path.substr(1, end - 1);
    const char *folder = user.empty() ? std::getenv("HOME") : nullptr;
    if (!folder) {
        const passwd *account = user.empty() ? ::getpwuid(::getuid()) : ::getpwnam(user.c_str());
        if (!account)
            throw Failure::runtime("Could not determine home directory.");
        folder = account->pw_dir;
    }
    const Text expanded = home_folder(folder);
    return end == path.size() ? expanded : joined(expanded, path.substr(end + 1));
}

Text environment(const char *name) {
    const char *value = std::getenv(name);
    return value ? value : "";
}

Text normcase(const Text &value) {
    return value;
}

Reader::Reader(const Text &path, bool sequential) : path(path), handle(::open(system_path(path), O_RDONLY | O_CLOEXEC)) {
    if (handle < 0)
        throw Failure::os(errno, path);
#ifdef __APPLE__
    if (sequential)
        ::fcntl(handle, F_RDAHEAD, 1);
#else
    if (sequential)
        ::posix_fadvise(handle, 0, 0, POSIX_FADV_SEQUENTIAL);
#endif
}

Reader::~Reader() {
    ::close(handle);
}

size_t Reader::read(char *buffer, size_t size) {
    ssize_t count;
    while ((count = ::read(handle, buffer, size)) < 0)
        if (errno != EINTR)
            throw Failure::os(errno, path);
    return static_cast<size_t>(count);
}

long long Reader::size() {
    struct stat status;
    if (::fstat(handle, &status) != 0)
        throw Failure::os(errno, path);
    return status.st_size;
}

void Reader::seek(long long offset) {
    if (::lseek(handle, offset, SEEK_SET) < 0)
        throw Failure::os(errno, path);
}
