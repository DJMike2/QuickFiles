// Files and folders as the core reads them: system calls answered the way Python's os and pathlib
// answer (files_posix.cpp, files_windows.cpp), and paths as text (checks/paths.cpp).
#pragma once

#include "core.h"

// What os.stat tells about a file, as far as the core uses it.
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

// Whether the item is there, as pathlib's exists() and is_file() see it: false for a missing item
// or an impossible name, a Failure for any other error. follow=false looks at a link itself.
bool find(const Text &path, Info &info, bool follow = true);
// os.stat(path)
Info info_of(const Text &path);
// Path(path).resolve()
Text resolve(const Text &path);
// Whether an entry is part of what a folder holds, by its full path.
using Included = std::function<bool(const Text &path)>;

// os.listdir(path), and each entry with its own facts as os.scandir reports them; the first ones
// only when a limit is given.
std::vector<Text> list_names(const Text &path);
std::vector<std::pair<Text, Info>> list_entries(const Text &path, size_t limit = NONE);
// What list_entries tells of the one entry that names the path. On Windows a listing holds no
// identity, so this is not os.stat(path).
Info entry_info(const Text &path);
// Path(path).mkdir(parents=True, exist_ok=True)
void make_folders(const Text &path);
// Path(path).mkdir(), Path(path).rmdir() and Path(path).unlink()
void make_folder(const Text &path);
void remove_folder(const Text &path);
void remove_file(const Text &path);
// os.close(os.open(path, os.O_CREAT | os.O_RDWR, 0o600)): where there is no such file, an empty
// one that only its owner may read.
void make_private_file(const Text &path);
// Moves a file inside its volume, never over an existing item. A Failure with EXDEV, EPERM, ENOSYS
// or EOPNOTSUPP tells that the volume cannot do that; the file can then be copied.
void move_file(const Text &source, const Text &destination);
// shutil.copy2(source, destination) into a new file, written through to the disk: never over an
// existing item, and nothing is left behind when it fails.
void copy_file(const Text &source, const Text &destination);
// shutil.copystat(source, destination): permissions, times and extended attributes.
void copy_facts(const Text &source, const Text &destination);
// Path.home() and Path(path).expanduser()
Text home();
Text expand_user(const Text &path);
// os.environ.get(name, "")
Text environment(const char *name);
// os.path.normcase(value)
Text normcase(const Text &value);
#ifdef _WIN32
// pathlib's root / given for a given path that names a drive or starts with a separator; false
// when the given path is absolute or holds "..".
bool join_given(const Text &root, const Text &given, Text &path);
#endif

// A file opened to be read; it closes itself.
class Reader {
public:
    // sequential: the file will be read from its start to its end, so the system reads ahead.
    explicit Reader(const Text &path, bool sequential = false);
    ~Reader();
#ifdef __linux__
    // Borrowed for the scanner's isolated comparison. The reader still owns it.
    int descriptor() const { return handle; }
#endif
    Reader(const Reader &) = delete;
    Reader &operator=(const Reader &) = delete;
    // The next bytes, up to size of them; 0 at the end of the file.
    size_t read(char *buffer, size_t size);
    // The next size bytes, allowing partial reads. Only EOF can return fewer.
    size_t read_fully(char *buffer, size_t size) {
        size_t filled = 0;
        while (filled < size) {
            const size_t count = read(buffer + filled, size - filled);
            if (!count)
                break;
            filled += count;
        }
        return filled;
    }
    Text read(size_t size) {
        Text bytes(size, '\0');
        bytes.resize(read_fully(bytes.data(), size));
        return bytes;
    }
    // The file's size in bytes.
    long long size();
    // Reads on from this many bytes into the file.
    void seek(long long offset);

private:
    Text path;
    int handle;
};

// ---- paths as text (checks/paths.cpp)

// str(Path(path)): one separator between the names, none at the end, no "." names.
Text clean(const Text &path);
Text name_of(const Text &path);
Text parent_of(const Text &path);
// os.path.splitext(name) for a name: what is before its extension, and the extension with its dot.
std::pair<Text, Text> split_extension(const Text &name);
// Path(name).stem and Path(name).suffix: the extension begins at the last dot that is neither the
// first nor the last character.
std::pair<Text, Text> stem_and_suffix(const Text &name);
Text joined(const Text &folder, const Text &name);
// Where the names of a path begin: after "/" on POSIX, after "C:\" or "\\server\share\" on Windows.
size_t names_begin(const Text &path);
// Whether a Windows drive names a server and a share, which pathlib takes to end in a root:
// \\server\share, or \\?\UNC\server\share.
bool whole_share(const Text &drive);
// The path of an item below the selected folder, from its relative path.
Text item_path(const Text &root, const Text &relative);
// The folder and the name of an item's relative path; a name alone is in no folder.
Text folder_part(const Text &relative);
Text name_part(const Text &relative);
// Whether path is root or below it, for paths written the same way.
bool within(const Text &path, const Text &root);
// Path(path).relative_to(root).as_posix()
Text relative_to(const Text &path, const Text &root);
// os.path.normcase(relative).replace("\\", "/"): the key of an item below the selected folder.
Text item_key(const Text &relative);
// The form in which resolved paths are compared: as written on POSIX, without case on Windows.
Text comparable(const Text &path);
// A symbolic link or, on Windows, a junction.
bool is_link(const Text &path);
// Path(path).exists(), is_dir() and is_file(): what a link leads to.
bool exists(const Text &path);
bool is_folder(const Text &path);
bool is_file(const Text &path);
