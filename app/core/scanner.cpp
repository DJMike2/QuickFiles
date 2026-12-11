// Adapt the scanner program's JSONL stream to the app's inventory.
#include "scanner.h"

#include "checks.h"
#include "constants.h"
#include "text.h"

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>

#include <algorithm>
#include <chrono>
#include <thread>

namespace {

constexpr int PROTOCOL = 2;
constexpr qsizetype RECORD_BYTES = 1024 * 1024, DIAGNOSTIC_BYTES = 8192;
constexpr int WAIT_MILLISECONDS = 50;

// The pattern as the scanner program's ECMAScript expression, which has no "any character,
// newlines too" and no groups that never backtrack.
Text scanner_expression(const Text &pattern) {
    const Text expression = glob_expression(normcase(pattern));
    Text result;
    bool in_class = false;
    for (size_t index = 0; index < expression.size(); ++index) {
        const char ch = expression[index];
        if (ch == '\\') {
            result.append(expression, index++, 2);
            continue;
        }
        if (ch == '[')
            in_class = true;
        else if (ch == ']')
            in_class = false;
        if (!in_class && expression.compare(index, 3, "(?>") == 0) {
            result += "(?:";
            index += 2;
        } else if (!in_class && ch == '.') {
            result += "[\\s\\S]";
        } else {
            result += ch;
        }
    }
    return result;
}

// A folder for the files exchanged with the program, removed with them.
struct Scratch {
    QTemporaryDir folder{QDir::tempPath() + QStringLiteral("/quickfiles-scan-XXXXXX")};

    Scratch() {
        if (!folder.isValid())
            throw Failure::io("Could not create a temporary folder: " + folder.errorString().toStdString());
    }
    // Windows may keep a dead child's stderr file locked briefly; cleanup must not mask the scan result.
    ~Scratch() {
        for (int attempt = 1; attempt <= 20 && !folder.remove(); ++attempt)
            std::this_thread::sleep_for(std::chrono::milliseconds(50 * attempt));
    }
    QString file(const char *name) const { return folder.filePath(QString::fromLatin1(name)); }
};

// The program reads only, so it is stopped outright when the scan ends before it does.
struct Program : QProcess {
    ~Program() override {
        if (state() != NotRunning) {
            kill();
            waitForFinished(-1);
        }
    }
};

// What the program wrote about its errors, as far as a log line holds it.
Text diagnostics(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? strip(decoded(file.read(DIAGNOSTIC_BYTES).toStdString())) : "";
}

// A record's field of the type the protocol gives it; anything else is not the program's record.
const Json &field(const Json &record, const char *name, Json::Type type) {
    const Json *value = record.type == Json::Object ? record.get(name) : nullptr;
    if (!value)
        throw Failure::key(name);
    // A time is written with or without a fraction.
    if (value->type != type && !(type == Json::Float && value->type == Json::Int))
        throw Failure::value("Unexpected value for " + repr(name) + ": " + value->dump());
    return *value;
}

long long whole(const Json &record, const char *name) {
    const Text &digits = field(record, name, Json::Int).text;
    if (digits.size() > 18)
        throw Failure::value("Number out of range for " + repr(name) + ": " + digits);
    return std::stoll(digits);
}

// Python's order of (folders, name): a folder's own files before those of the folders inside it.
bool before(const FileEntry &left, const FileEntry &right) {
    const auto folders = [](const FileEntry &entry) {
        const size_t end = entry.rel_path.rfind('/');
        return std::string_view(entry.rel_path).substr(0, end == NONE ? 0 : end);
    };
    const std::string_view ours = folders(left), theirs = folders(right);
    if (ours != theirs)
        // Name by name: a separator ends a name, so it sorts before every character.
        return std::lexicographical_compare(ours.begin(), ours.end(), theirs.begin(), theirs.end(), [](char one, char other) {
            return (one == '/' ? 0 : static_cast<unsigned char>(one)) < (other == '/' ? 0 : static_cast<unsigned char>(other));
        });
    return left.rel_path.compare(ours.size(), NONE, right.rel_path, theirs.size(), NONE) < 0;
}

}  // namespace

Scanner::Scanner(const Text &root, Text binary, std::vector<Text> exclude_patterns, Progress progress, Cancelled cancelled,
                 int threads, std::optional<std::vector<Text>> filing_folders)
    : root(resolve_safe(root)), binary(std::move(binary)), exclude_patterns(std::move(exclude_patterns)),
      progress(std::move(progress)), cancelled(std::move(cancelled)), threads(threads), filing_folders(std::move(filing_folders)) {
    if (threads < 0 || threads > 64)
        throw Failure::value("Scanner threads must be between 0 (auto) and 64");
}

void Scanner::stop_if_cancelled() const {
    if (cancelled && cancelled())
        throw Interrupted("Scan stopped");
}

void Scanner::write_policy(const QString &path) const {
    std::vector<std::pair<Text, Text>> fields;
    for (const Text &pattern : exclude_patterns)
        fields.emplace_back("exclude", scanner_expression(pattern));
    if (filing_folders) {
        fields.emplace_back("restrict", "1");
        for (const Text &folder : *filing_folders)
            fields.emplace_back("filing", relative(folder));
    }
    for (const Text &location : blocked_roots())
        fields.emplace_back("blocked", resolve_safe(location));
    QByteArray policy;
    for (const auto &[key, value] : fields) {
        if (value.find('\0') != NONE)
            throw Failure::value("Scanner policy cannot contain NUL characters");
        for (const Text &part : {key, value})
            policy.append(part.c_str(), static_cast<qsizetype>(part.size() + 1));
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(policy) != policy.size())
        throw Failure::io("Could not write the scanner policy: " + file.errorString().toStdString());
}

ScanInventory Scanner::scan() {
    const auto [selectable, reason] = validate_root_selection(root);
    if (!selectable)
        throw Failure::value(reason);
    stop_if_cancelled();
    if (!is_file(binary))
        throw Failure::io("Native scanner is missing. Run 'python tools/build_scanner.py' "
                          "or install a build containing the scanner binary.");
    ScanInventory inventory;
    inventory.root = root;
    const Scratch scratch;
    // The policy is closed before the launch: Windows shares no file that is open for writing.
    write_policy(scratch.file("policy.bin"));
    const QString errors = scratch.file("stderr.txt");
    Program process;
    process.setStandardInputFile(QProcess::nullDevice());
    process.setStandardErrorFile(errors);
    process.start(QString::fromStdString(binary),
                  {QString::fromStdString(root), scratch.file("policy.bin"), QString::number(threads)});
    if (!process.waitForStarted(-1))
        throw Failure::io("Could not start the native scanner: " + process.errorString().toStdString());

    bool header = false, summary = false;
    QByteArray pending;
    while (true) {
        stop_if_cancelled();
        const bool running = process.state() != QProcess::NotRunning;
        // Short waits keep cancellation responsive even on a stalled file system.
        if (running && !process.bytesAvailable())
            process.waitForReadyRead(WAIT_MILLISECONDS);
        const QByteArray output = process.readAllStandardOutput();
        if (output.isEmpty() && !running)
            break;
        pending += output;
        qsizetype begin = 0;
        for (qsizetype end; (end = pending.indexOf('\n', begin)) >= 0; begin = end + 1) {
            stop_if_cancelled();
            try {
                const Json record = Json::parse(pending.mid(begin, end - begin).toStdString());
                const Text &kind = field(record, "t", Json::String).text;
                if (summary)
                    throw Failure::value("Records after scanner summary");
                if (kind == "H" && !header) {
                    if (whole(record, "protocol") != PROTOCOL)
                        throw Failure::value("Unsupported scanner protocol; rebuild the binary");
                    native_threads = static_cast<int>(whole(record, "threads"));
                    header = true;
                } else if (!header) {
                    throw Failure::value("Missing scanner protocol header");
                } else if (kind == "S") {
                    inventory.skipped_count += whole(record, "skipped");
                    inventory.error_count += whole(record, "errors");
                    summary = true;
                } else if (kind == "D" || kind == "P" || kind == "F") {
                    add(record, kind, inventory);
                } else {
                    throw Failure::value("Unknown scanner record");
                }
            } catch (const Failure &error) {
                throw Failure::io("Invalid native scanner output: " + error.text());
            }
        }
        pending.remove(0, begin);
        if (pending.size() > RECORD_BYTES)
            throw Failure::io("Native scanner emitted an oversized record");
    }
    if (process.exitStatus() == QProcess::CrashExit || process.exitCode())
        throw Failure::io("Native scanner failed (" + std::to_string(process.exitCode()) + "): " + diagnostics(errors));
    if (!pending.isEmpty() || !header || !summary)
        throw Failure::io("Native scanner returned an incomplete inventory");
    if (inventory.error_count) {
        const Text detail = diagnostics(errors);
        log(Level::Warning, "app.core.scanner", "Scan completed with " + std::to_string(inventory.error_count) + " errors in "
                                                    + root + (detail.empty() ? "" : ": " + detail));
    }
    // The program's workers finish out of order; the planner's numbering needs a stable one.
    std::sort(inventory.entries.begin(), inventory.entries.end(), before);
    std::sort(inventory.directories.begin(), inventory.directories.end());
    std::sort(inventory.protected_directories.begin(), inventory.protected_directories.end());
    return inventory;
}

void Scanner::add(const Json &record, const Text &kind, ScanInventory &inventory) {
    const Text &path = field(record, "p", Json::String).text;
    Text normalized;
    try {
        normalized = relative(path);
    } catch (const Failure &) {
        // A name the organizer cannot use on every system: the file stays where it is.
        inventory.skipped_count += kind == "F";
        return;
    }
    if (normalized != path)
        throw Failure::value("Scanner path is not a normalized relative path");
    if (kind != "F") {
        inventory.directories.push_back(path);
        if (kind == "P")
            inventory.protected_directories.push_back(path);
        return;
    }
    FileEntry entry;
    entry.rel_path = path;
    const Text name = entry.filename();
    const size_t dot = name.rfind('.');
    entry.extension = dot == NONE ? "" : lower(name.substr(dot));
    entry.abs_path = item_path(root, path);
    entry.size_bytes = whole(record, "sz");
    const Json &modified = field(record, "mt", Json::Float);
    entry.modified_ts = modified.type == Json::Float ? modified.number : static_cast<double>(whole(record, "mt"));
    entry.is_conservative = CONSERVATIVE_EXTENSIONS.count(entry.extension) > 0;
    entry.depth = static_cast<int>(std::count(path.begin(), path.end(), '/'));
    inventory.entries.push_back(std::move(entry));
    if (progress && inventory.entries.size() % 100 == 0)
        progress(inventory.entries.size(), 0, name);
}
