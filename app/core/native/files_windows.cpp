// The file system on Windows, through Python's os module. A file's identity is then the one the
// Python code reads with os.stat (apply and undo compare the two), and a path resolves as
// pathlib resolves it.
#include "checks.h"

#include <cerrno>

namespace {

constexpr unsigned long JUNCTION = 0xA0000003;  // IO_REPARSE_TAG_MOUNT_POINT
// Windows errors pathlib takes to mean "not there": device not ready, invalid name, and a name
// that cannot be resolved (a link that leads to itself).
constexpr int NOT_READY = 21, INVALID_NAME = 123, CANT_RESOLVE = 1921;

py::module_ os() {
    return py::module_::import("os");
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

Text fs(py::handle path) {
    const py::object name = py::reinterpret_steal<py::object>(PyOS_FSPath(path.ptr()));
    if (!name)
        throw py::error_already_set();
    if (!PyUnicode_Check(name.ptr()))
        throw py::type_error("A path must be a str");
    // A name that is not valid text holds lone surrogates; they are kept.
    const py::object bytes = py::reinterpret_steal<py::object>(PyUnicode_AsEncodedString(name.ptr(), "utf-8", "surrogatepass"));
    if (!bytes)
        throw py::error_already_set();
    return {PyBytes_AS_STRING(bytes.ptr()), static_cast<size_t>(PyBytes_GET_SIZE(bytes.ptr()))};
}

py::str text(const Text &value) {
    PyObject *decoded = PyUnicode_DecodeUTF8(value.data(), static_cast<Py_ssize_t>(value.size()), "surrogatepass");
    if (!decoded)
        throw py::error_already_set();
    return py::reinterpret_steal<py::str>(decoded);
}

bool find(const Text &path, Info &info, bool follow) {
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
    try {
        return info_from(os().attr("stat")(text(path)));
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

Text resolve(const Text &path) {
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
    try {
        std::vector<Text> names;
        for (const py::handle name : os().attr("listdir")(text(path)))
            names.push_back(fs(name));
        return names;
    } catch (py::error_already_set &error) {
        fail(error);
    }
}

std::vector<std::pair<Text, Info>> list_entries(const Text &path) {
    try {
        std::vector<std::pair<Text, Info>> entries;
        for (const py::handle entry : os().attr("scandir")(text(path)))
            entries.emplace_back(fs(entry.attr("name")), info_from(entry.attr("stat")(py::arg("follow_symlinks") = false)));
        return entries;
    } catch (py::error_already_set &error) {
        fail(error);
    }
}
