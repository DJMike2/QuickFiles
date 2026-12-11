// The file system on Windows, through Python's os module. A file's identity is then the one the
// Python code reads with os.stat (apply and undo compare the two), and a path resolves as
// pathlib resolves it. Every function takes hold of Python itself: its caller may have let go.
#include "binding.h"
#include "files.h"
#include "text.h"

#include <fcntl.h>
#include <io.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <climits>

namespace {

constexpr unsigned long JUNCTION = 0xA0000003;  // IO_REPARSE_TAG_MOUNT_POINT
// Windows errors pathlib takes to mean "not there": device not ready, invalid name, and a name
// that cannot be resolved (a link that leads to itself).
constexpr int NOT_READY = 21, INVALID_NAME = 123, CANT_RESOLVE = 1921;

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

// A new file opened to be written, never an existing item; it closes itself.
struct NewFile {
    explicit NewFile(const Text &path)
        : path(path), handle(::_wopen(wide(path).c_str(), _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY | _O_NOINHERIT,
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

py::module_ os() {
    return py::module_::import("os");
}

// os.<function>(path, ...), for the functions that only change something.
template <typename... Paths>
void change(const char *function, const Paths &...paths) {
    const py::gil_scoped_acquire python;
    try {
        os().attr(function)(text(paths)...);
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

py::object pathlib_path(const Text &path) {
    return py::module_::import("pathlib").attr("Path")(text(path));
}

Info info_from(py::handle status) {
    Info info;
    info.mode = status.attr("st_mode").cast<unsigned long long>();
    info.device = status.attr("st_dev").cast<unsigned long long>();
    halves(status.attr("st_ino").ptr(), info.inode, info.inode_high);
    info.size = status.attr("st_size").cast<long long>();
    info.modified = status.attr("st_mtime_ns").cast<long long>();
    info.changed = status.attr("st_ctime_ns").cast<long long>();
    info.attributes = status.attr("st_file_attributes").cast<unsigned long>();
    info.junction = status.attr("st_reparse_tag").cast<unsigned long>() == JUNCTION;
    return info;
}

// An error number of an OSError, 0 when it has none.
int number(py::error_already_set &error, const char *name) {
    const py::object value = py::getattr(error.value(), name, py::none());
    return value.is_none() ? 0 : value.cast<int>();
}

bool link_loop(py::error_already_set &error) {
    return error.matches(PyExc_OSError) && (number(error, "errno") == ELOOP || number(error, "winerror") == CANT_RESOLVE);
}

[[noreturn]] void fail_loop(py::error_already_set &error) {
    throw Failure::runtime(fs(py::str("Symlink loop from {!r}").format(error.value().attr("filename"))));
}

}  // namespace

bool find(const Text &path, Info &info, bool follow) {
    const py::gil_scoped_acquire python;
    try {
        info = info_from(os().attr(follow ? "stat" : "lstat")(text(path)));
        return true;
    } catch (py::error_already_set &error) {
        if (error.matches(PyExc_ValueError))
            return false;
        if (error.matches(PyExc_OSError)) {
            const int code = number(error, "errno"), windows = number(error, "winerror");
            if (code == ENOENT || code == ENOTDIR || code == EBADF || code == ELOOP || windows == NOT_READY
                || windows == INVALID_NAME || windows == CANT_RESOLVE)
                return false;
        }
        fail(error);
    }
}

Info info_of(const Text &path) {
    const py::gil_scoped_acquire python;
    try {
        return info_from(os().attr("stat")(text(path)));
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

Text resolve(const Text &path) {
    const py::gil_scoped_acquire python;
    py::object real;
    try {
        real = os().attr("path").attr("realpath")(text(path));
    } catch (py::error_already_set &error) {
        if (link_loop(error))
            fail_loop(error);
        fail(error);
    }
    // realpath does not report a link that leads to itself; reading the result does.
    try {
        os().attr("stat")(real);
    } catch (py::error_already_set &error) {
        if (link_loop(error))
            fail_loop(error);
        if (!error.matches(PyExc_OSError))
            fail(error);
    }
    return fs(real);
}

std::vector<Text> list_names(const Text &path) {
    const py::gil_scoped_acquire python;
    try {
        std::vector<Text> names;
        for (const py::handle name : os().attr("listdir")(text(path)))
            names.push_back(fs(name));
        return names;
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

std::vector<std::pair<Text, Info>> list_entries(const Text &path, size_t limit) {
    const py::gil_scoped_acquire python;
    try {
        std::vector<std::pair<Text, Info>> entries;
        for (const py::handle entry : os().attr("scandir")(text(path))) {
            if (entries.size() >= limit)
                break;
            entries.emplace_back(fs(entry.attr("name")), info_from(entry.attr("stat")(py::arg("follow_symlinks") = false)));
        }
        return entries;
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

void make_private_file(const Text &path) {
    const int handle = ::_wopen(wide(path).c_str(), _O_RDWR | _O_CREAT | _O_BINARY | _O_NOINHERIT, _S_IREAD | _S_IWRITE);
    if (handle < 0)
        throw Failure::os(errno, path);
    ::_close(handle);
}

void make_folders(const Text &path) {
    const py::gil_scoped_acquire python;
    try {
        os().attr("makedirs")(text(path), py::arg("exist_ok") = true);
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

void make_folder(const Text &path) {
    change("mkdir", path);
}

void remove_folder(const Text &path) {
    change("rmdir", path);
}

void remove_file(const Text &path) {
    change("unlink", path);
}

void move_file(const Text &source, const Text &destination) {
    // A rename on Windows refuses an occupied destination.
    change("rename", source, destination);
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
    const py::gil_scoped_acquire python;
    try {
        py::module_::import("shutil").attr("copystat")(text(source), text(destination));
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

Text home() {
    const py::gil_scoped_acquire python;
    try {
        return fs(py::module_::import("pathlib").attr("Path").attr("home")());
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

Text expand_user(const Text &path) {
    const py::gil_scoped_acquire python;
    try {
        return fs(pathlib_path(path).attr("expanduser")());
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

Text environment(const char *name) {
    const py::gil_scoped_acquire python;
    return fs(os().attr("environ").attr("get")(name, ""));
}

Text normcase(const Text &value) {
    if (!ascii(value)) {
        const py::gil_scoped_acquire python;
        return fs(os().attr("path").attr("normcase")(text(value)));
    }
    Text plain = lowered(value);
    std::replace(plain.begin(), plain.end(), '/', '\\');
    return plain;
}

bool join_given(const Text &root, const Text &given, Text &path) {
    const py::gil_scoped_acquire python;
    const py::object relative = pathlib_path(given);
    if (relative.attr("is_absolute")().cast<bool>() || relative.attr("parts").contains(".."))
        return false;
    path = fs(pathlib_path(root) / relative);
    return true;
}

Reader::Reader(const Text &path) : path(path), handle(::_wopen(wide(path).c_str(), _O_RDONLY | _O_BINARY | _O_NOINHERIT)) {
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
