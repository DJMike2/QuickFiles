// Shared by the files of app.core.checks, the backend's per-file checks.
#pragma once

#include <pybind11/pybind11.h>

#include <list>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace py = pybind11;

// A path or a name: the file system's bytes on Linux, UTF-8 on Windows.
using Text = std::string;
constexpr size_t NONE = Text::npos;

#ifdef _WIN32
constexpr bool WINDOWS = true;
constexpr char SEPARATOR = '\\';
#else
constexpr bool WINDOWS = false;
constexpr char SEPARATOR = '/';
#endif

// An error for the Python caller, with the type and message the Python code gave.
struct Failure {
    enum Kind { Value, Os, Runtime, Key } kind;
    Text message;       // Os: the path the system call was given
    int error = 0;      // Os: errno
    py::object raised;  // the exception itself, when Python code raised it

    static Failure value(Text message) { return {Value, std::move(message), 0, {}}; }
    static Failure os(int error, Text path) { return {Os, std::move(path), error, {}}; }
    static Failure runtime(Text message) { return {Runtime, std::move(message), 0, {}}; }
    static Failure key(Text name) { return {Key, std::move(name), 0, {}}; }
};

// The exception a Failure stands for, and the Failure for an OSError, RuntimeError or ValueError
// that Python code raised (any other exception is thrown on as it is).
py::object exception_of(const Failure &failure);
[[noreturn]] void fail(py::error_already_set &error);

// app.core.blocked_paths: the protected locations and resolve_safe.
py::module_ blocked_paths();

// Seconds on a clock that only moves forward.
double monotonic();

// A Python int of up to 128 bits as its low and high halves; false when it is no such number.
bool halves(PyObject *integer, unsigned long long &low, unsigned long long &high);

// ---- names (naming.cpp)

bool is_valid_filename(py::handle name);
py::tuple relative_parts(py::handle value);
// "/".join(relative_parts(value))
Text relative(py::handle value);

// ---- the file system (files_posix.cpp, files_windows.cpp)

// What os.stat tells about a file, as far as the checks use it.
struct Info {
    unsigned long long mode = 0, device = 0;
    unsigned long long inode = 0, inode_high = 0;  // a Windows file identifier can take 128 bits
    long long size = 0, modified = 0, changed = 0; // bytes; nanoseconds
    unsigned long attributes = 0;                  // Windows file attributes
    bool junction = false;                         // Windows: a junction
    bool directory() const { return (mode & 0170000) == 0040000; }
    bool regular() const { return (mode & 0170000) == 0100000; }
    bool symlink() const { return (mode & 0170000) == 0120000; }
};

// A str or path object as Text, and back.
Text fs(py::handle path);
py::str text(const Text &value);
// Whether the item is there, as pathlib's exists() and is_file() see it: false for a missing item
// or an impossible name, a Failure for any other error. follow=false looks at a link itself.
bool find(const Text &path, Info &info, bool follow = true);
// os.stat(path)
Info info_of(const Text &path);
// Path(path).resolve()
Text resolve(const Text &path);
// os.listdir(path), and each entry with its own facts as os.scandir reports them.
std::vector<Text> list_names(const Text &path);
std::vector<std::pair<Text, Info>> list_entries(const Text &path);

// ---- paths (paths.cpp)

Text lowered(Text value);
bool ascii(const Text &value);
Text name_of(const Text &path);
Text parent_of(const Text &path);
Text joined(const Text &folder, const Text &name);
// The path of an item below the selected folder, from its relative path.
Text item_path(const Text &root, const Text &relative);
// Whether path is root or below it, for paths written the same way.
bool within(const Text &path, const Text &root);
// os.path.normcase(relative).replace("\\", "/"): the key of an item below the selected folder.
Text item_key(const Text &relative);
bool is_link(const Text &path);

bool is_blocked(py::handle path);
// The item's path once it may be moved (checked_path) or read (checked_read_path).
Text checked_path(const Text &root, const Text &relative);
Text checked_read_path(const Text &root, const Text &given);

// walk_read_check(root): allowed(relative, path) for the entries of a top-down walk.
class WalkCheck {
public:
    explicit WalkCheck(const Text &root);
    bool allowed(const Text &relative, const Text &path) const;

private:
    std::vector<Text> prefixes;  // the protected locations inside the root, as "folder/"
};

// ---- folders (folders.cpp)

// The integers of a recorded state, each as its low and high 64 bits.
using State = std::vector<unsigned long long>;
py::list identity_list(const Info &info);
py::dict directory_state(const Text &path);

// What is recorded of one folder.
struct FolderRecord {
    py::object identity;         // the list as recorded: what journal_state hands back
    std::optional<State> state;  // its integers
    std::unordered_map<Text, std::optional<State>> entries;
    bool complete = false;       // holds exactly 'identity' and 'entries': only then can a fresh reading equal it
};

// The folders already confirmed in one pass: a set the caller keeps, or none.
struct Checked {
    std::unordered_set<Text> *own = nullptr;
    py::object given;
    bool has(const Text &key) const;
    void add(const Text &key);
};

class FolderAuthorization {
public:
    // root is already resolved.
    FolderAuthorization(Text root, py::handle records);
    FolderAuthorization(const FolderAuthorization &) = delete;
    FolderAuthorization &operator=(const FolderAuthorization &) = delete;

    py::object journal_state() const;
    void journal_saved() { journal_current = true; }
    void begin_moves() { moving = true; }
    void check(const Text &path, bool fresh, Checked &checked);
    void created(const Text &path);
    void removed(const Text &source);
    void moved(const Text &source, const Text &destination);

private:
    using Records = std::list<std::pair<Text, FolderRecord>>;  // in the order given, as a dict keeps them

    Text key(const Text &path) const;
    void put(const Text &record_key, FolderRecord record);
    FolderRecord &at(const Text &record_key);
    void forget(const Text &path);
    const std::vector<std::pair<Text, Text>> &folders_above(const Text &path);
    bool unchanged(const Text &folder, const Text &folder_key, const FolderRecord &record);

    Text root;
    Records order;
    std::unordered_map<Text, Records::iterator> index;
    std::unordered_map<Text, std::vector<std::pair<Text, Text>>> chains;
    std::unordered_map<Text, double> read_at;
    bool journal_current = false, moving = false;
};

// ---- plans (validator.cpp)

struct ValidationReport {
    py::list valid_actions, rejected_actions, warnings;
};

class Validator {
public:
    Validator(py::object root, bool shortcuts_movable, bool executables_movable);
    ValidationReport validate_plan(py::object plan, py::object folder_state, bool fresh) const;

    py::object root;  // the selected folder, resolved
    bool shortcuts_movable, executables_movable;
};
