// app.core.api: the C++ core as the Python code sees it. Python imports it like any other module
// of app/core; tools/build_ui.py builds it.
#include "arrival.h"
#include "binding.h"
#include "cache.h"
#include "checks.h"
#include "constants.h"
#include "database.h"
#include "duplicates.h"
#include "executor.h"
#include "file_kinds.h"
#include "file_reading.h"
#include "folder_policy.h"
#include "grouping.h"
#include "location.h"
#include "media_facts.h"
#include "pdf.h"
#include "planner.h"
#include "preparation.h"
#include "scanner.h"
#include "search.h"
#include "search_scope.h"
#include "undo.h"

#include <cstring>
#include <unordered_map>

namespace {

py::object exception_of(const Failure &failure) {
    if (failure.origin)
        return *static_cast<py::object *>(failure.origin.get());
    const py::str message = text(failure.message);
    if (dynamic_cast<const ModelFailure *>(&failure))
        return py::module_::import("app.ai.llm_server").attr("LLMServerError")(message);
    switch (failure.kind) {
    case Failure::Os:
        if (!failure.error)
            return py::handle(PyExc_OSError)(message);
        // OSError chooses its own subclass from the number: FileNotFoundError, PermissionError, ...
        return py::handle(PyExc_OSError)(failure.error, std::strerror(failure.error), message);
    case Failure::Runtime:
        return py::handle(PyExc_RuntimeError)(message);
    case Failure::Key:
        return py::handle(PyExc_KeyError)(message);
    default:
        return py::handle(PyExc_ValueError)(message);
    }
}

py::set extension_set(const Extensions &extensions) {
    py::set values;
    for (const Text &extension : extensions)
        values.add(text(extension));
    return values;
}

// ---- JSON values: None, bool, int, float, str, list and dict

py::object object_of(const Json &value) {
    switch (value.type) {
    case Json::Bool:
        return py::bool_(value.boolean);
    case Json::Int:
        return py::int_(text(value.text));
    case Json::Float:
        return py::float_(value.number);
    case Json::String:
        return text(value.text);
    case Json::Array: {
        py::list items;
        for (const Json &item : value.items)
            items.append(object_of(item));
        return items;
    }
    case Json::Object: {
        py::dict members;
        for (const auto &[name, member] : value.members)
            members[text(name)] = object_of(member);
        return members;
    }
    default:
        return py::none();
    }
}

// Whether the user stopped the operation, asked of the Python callable given; never when none is.
Cancelled cancelled_of(const py::object &callable) {
    if (callable.is_none())
        return nullptr;
    return [callable] {
        const py::gil_scoped_acquire python;
        return callable().cast<bool>();
    };
}

// How far the operation is, told to the Python callable given.
Progress progress_of(const py::object &callable) {
    if (callable.is_none())
        return nullptr;
    return [callable](size_t current, size_t total, const Text &name) {
        const py::gil_scoped_acquire python;
        callable(current, total, text(name));
    };
}

// What the operation is doing, told to the Python callable given.
Status status_of(const py::object &callable) {
    if (callable.is_none())
        return nullptr;
    return [callable](const Text &message) {
        const py::gil_scoped_acquire python;
        callable(text(message));
    };
}

// The facts of a video or sound file, asked of the Python callable given.
RecordingFacts recording_facts_of(const py::object &callable) {
    if (callable.is_none())
        return nullptr;
    return [callable](const Text &path, bool video) {
        const py::gil_scoped_acquire python;
        return fs(callable(text(path), video));
    };
}

// Whether an entry is part of what a folder holds, asked of the Python callable given.
Included included_of(const py::object &callable) {
    if (callable.is_none())
        return nullptr;
    return [callable](const Text &path) {
        const py::gil_scoped_acquire python;
        return callable(path_object(path)).cast<bool>();
    };
}

py::list texts(const std::vector<Text> &values) {
    py::list items;
    for (const Text &value : values)
        items.append(text(value));
    return items;
}

std::vector<Text> texts_of(py::handle values) {
    std::vector<Text> items;
    for (const py::handle value : values)
        items.push_back(fs(value));
    return items;
}

// A result with named fields.
template <typename... Fields>
py::object named(Fields &&...fields) {
    return py::module_::import("types").attr("SimpleNamespace")(std::forward<Fields>(fields)...);
}

// The file to read: an entry of an inventory, or anything else with its path and extension.
FileEntry file_of(py::handle entry) {
    FileEntry file;
    file.abs_path = fs(entry.attr("abs_path"));
    file.extension = fs(entry.attr("extension"));
    if (py::hasattr(entry, "size_bytes"))
        file.size_bytes = entry.attr("size_bytes").cast<long long>();
    return file;
}

// ---- what Python callers hold between calls

// The inventory and the plan as dataclasses of this module. A field is (name, type), followed by
// its default or by what makes one.
void add_carriers(py::module_ &module) {
    const py::module_ dataclasses = py::module_::import("dataclasses");
    const py::module_ builtins = py::module_::import("builtins");
    const py::object property = builtins.attr("property"), str = builtins.attr("str"), integer = builtins.attr("int"),
                     list = builtins.attr("list"), dict = builtins.attr("dict");
    const auto fresh = [&](const py::object &type) { return dataclasses.attr("field")(py::arg("default_factory") = type); };
    const auto add = [&](const char *name, const py::tuple &fields, const py::dict &members = py::dict()) {
        module.add_object(name, dataclasses.attr("make_dataclass")(name, fields, py::arg("namespace") = members,
                                                                   py::arg("module") = module.attr("__name__")));
    };

    py::dict entry_members, inventory_members;
    entry_members["filename"] = property(py::cpp_function([](const py::object &entry) { return text(name_part(fs(entry.attr("rel_path")))); }));
    inventory_members["total_files"] = property(py::cpp_function([](const py::object &inventory) { return py::len(inventory.attr("entries")); }));
    add("FileEntry",
        py::make_tuple(py::make_tuple("rel_path", str), py::make_tuple("extension", str), py::make_tuple("abs_path", str),
                       py::make_tuple("size_bytes", integer, 0), py::make_tuple("modified_ts", builtins.attr("float"), 0),
                       py::make_tuple("is_conservative", builtins.attr("bool"), false), py::make_tuple("depth", integer, 0)),
        entry_members);
    add("ScanInventory",
        py::make_tuple(py::make_tuple("root", str), py::make_tuple("entries", list, fresh(list)),
                       py::make_tuple("directories", list, fresh(list)), py::make_tuple("protected_directories", list, fresh(list)),
                       py::make_tuple("skipped_count", integer, 0), py::make_tuple("error_count", integer, 0),
                       py::make_tuple("authorization", dict, fresh(dict)), py::make_tuple("folder_notes", dict, fresh(dict)),
                       py::make_tuple("dumps", list, fresh(list))),
        inventory_members);
    add("PlanAction", py::make_tuple(py::make_tuple("type", str), py::make_tuple("src_rel", str), py::make_tuple("dst_rel", str),
                                     py::make_tuple("category", str, ""), py::make_tuple("reason", str, ""),
                                     py::make_tuple("source_identity", list, py::none())));
    add("OrganizationPlan",
        py::make_tuple(py::make_tuple("root", str), py::make_tuple("actions", list, fresh(list)),
                       py::make_tuple("warnings", list, fresh(list)), py::make_tuple("excluded_count", integer, 0),
                       py::make_tuple("authorization", dict, fresh(dict))));
}

py::object carrier(const char *name) {
    return py::module_::import("app.core.api").attr(name);
}

// ---- plans

// A Python int of up to 128 bits as its low and high halves; false when it is no such number.
bool halves(PyObject *integer, unsigned long long &low, unsigned long long &high) {
    if (!PyLong_Check(integer))
        return false;
    int overflow = 0;
    const long long value = PyLong_AsLongLongAndOverflow(integer, &overflow);
    if (!overflow) {
        low = static_cast<unsigned long long>(value);
        high = value < 0 ? ~0ULL : 0;
        return true;
    }
    if (overflow < 0)
        return false;
    low = PyLong_AsUnsignedLongLongMask(integer);
    const py::object upper = py::reinterpret_steal<py::object>(PyNumber_Rshift(integer, py::int_(64).ptr()));
    high = PyLong_AsUnsignedLongLong(upper.ptr());
    if (!PyErr_Occurred())
        return true;
    PyErr_Clear();  // wider than 128 bits
    return false;
}

// A recorded state: a list of integers, or nothing a fresh state can equal.
std::optional<State> state_of(py::handle value) {
    if (!value || !PyList_Check(value.ptr()))
        return std::nullopt;
    State state;
    for (Py_ssize_t index = 0; index < PyList_GET_SIZE(value.ptr()); ++index) {
        unsigned long long low, high;
        if (!halves(PyList_GET_ITEM(value.ptr(), index), low, high))
            return std::nullopt;
        state.push_back(low);
        state.push_back(high);
    }
    return state;
}

FolderRecord record_of(py::handle value) {
    FolderRecord record;
    if (!PyDict_Check(value.ptr()))
        return record;
    const py::dict fields = py::reinterpret_borrow<py::dict>(value);
    const bool identified = fields.contains("identity");
    if (identified) {
        record.identity = json_of(fields["identity"]);
        record.state = state_of(fields["identity"]);
    }
    const py::object entries = fields.contains("entries") ? py::object(fields["entries"]) : py::object();
    const bool listed = entries && PyDict_Check(entries.ptr());
    if (listed)
        for (const auto &entry : py::reinterpret_borrow<py::dict>(entries))
            record.entries[fs(entry.first)] = state_of(entry.second);
    record.complete = listed && identified && fields.size() == 2;
    return record;
}

FolderRecords records_of(py::handle records) {
    FolderRecords found;
    if (PyDict_Check(records.ptr()))
        for (const auto &record : py::reinterpret_borrow<py::dict>(records))
            found.emplace_back(fs(record.first), record_of(record.second));
    return found;
}

// A relative path of a plan: a str, or nothing.
Text relative_of(py::handle value) {
    if (PyUnicode_Check(value.ptr()))
        return fs(value);
    if (PyObject_IsTrue(value.ptr()) == 1)
        throw py::type_error("A relative path must be a str");
    return "";
}

PlanAction action_of(py::handle action) {
    return {fs(py::str(action.attr("type"))), relative_of(action.attr("src_rel")), relative_of(action.attr("dst_rel")),
            fs(py::str(action.attr("category"))), fs(py::str(action.attr("reason"))), json_of(action.attr("source_identity"))};
}

py::object object_of(const PlanAction &action) {
    return carrier("PlanAction")(text(action.type), text(action.src_rel), text(action.dst_rel), text(action.category),
                                 text(action.reason), object_of(action.source_identity));
}

OrganizationPlan plan_of(py::handle plan) {
    OrganizationPlan converted;
    converted.root = fs(plan.attr("root"));
    for (const py::handle action : plan.attr("actions"))
        converted.actions.push_back(action_of(action));
    for (const py::handle warning : plan.attr("warnings"))
        converted.warnings.push_back(fs(py::str(warning)));
    converted.excluded_count = plan.attr("excluded_count").cast<long long>();
    converted.authorization = records_of(plan.attr("authorization"));
    return converted;
}

py::object object_of(const ValidationReport &report) {
    py::list valid, rejected;
    for (const PlanAction &action : report.valid_actions)
        valid.append(object_of(action));
    for (const auto &[action, reason] : report.rejected_actions)
        rejected.append(py::make_tuple(object_of(action), text(reason)));
    return named(py::arg("valid_actions") = valid, py::arg("rejected_actions") = rejected,
                 py::arg("warnings") = texts(report.warnings));
}

// ---- the journal, apply and undo

py::object object_of(const std::optional<JournalBatch> &found) {
    if (!found)
        return py::none();
    py::list ops;
    for (const JournalOp &op : found->ops)
        ops.append(named(
            py::arg("id") = op.id, py::arg("batch_id") = op.batch_id, py::arg("op_order") = op.op_order,
            py::arg("op_type") = text(op.op_type), py::arg("src_abs") = text(op.src_abs), py::arg("dst_abs") = text(op.dst_abs),
            py::arg("src_existed") = op.src_existed, py::arg("dst_existed_pre") = op.dst_existed_pre,
            py::arg("succeeded") = op.succeeded, py::arg("error_msg") = text(op.error_msg), py::arg("undone") = op.undone,
            py::arg("sha256") = text(op.sha256)));
    return named(py::arg("id") = found->id, py::arg("batch_uuid") = text(found->batch_uuid), py::arg("root") = text(found->root),
                 py::arg("applied_at") = found->applied_at, py::arg("action_count") = found->action_count,
                 py::arg("undone") = found->undone, py::arg("ops") = ops,
                 py::arg("authorization") = object_of(found->authorization));
}

// ---- the inventory

// The scanner program: win32/bin beside this module.
Text scanner_binary() {
    const Text folder = parent_of(resolve(fs(py::module_::import("app.core.api").attr("__file__"))));
    return joined(joined(joined(folder, "win32"), "bin"), WINDOWS ? "fastscan.exe" : "fastscan");
}

py::object object_of(const ScanInventory &inventory) {
    const py::object entry_type = carrier("FileEntry");
    py::list entries;
    for (const FileEntry &entry : inventory.entries)
        entries.append(entry_type(text(entry.rel_path), text(entry.extension), text(entry.abs_path), entry.size_bytes,
                                  entry.modified_ts, entry.is_conservative, entry.depth));
    py::dict notes;
    for (const auto &[folder, note] : inventory.folder_notes)
        notes[text(folder)] = text(note);
    return carrier("ScanInventory")(text(inventory.root), entries, texts(inventory.directories),
                                    texts(inventory.protected_directories), inventory.skipped_count, inventory.error_count,
                                    object_of(inventory.authorization), notes, texts(inventory.dumps));
}

ScanInventory inventory_of(py::handle inventory) {
    ScanInventory found;
    found.root = fs(inventory.attr("root"));
    for (const py::handle entry : inventory.attr("entries"))
        found.entries.push_back({fs(entry.attr("rel_path")), fs(entry.attr("extension")), fs(entry.attr("abs_path")),
                                 entry.attr("size_bytes").cast<long long>(), entry.attr("modified_ts").cast<double>(),
                                 entry.attr("is_conservative").cast<bool>(), entry.attr("depth").cast<int>()});
    found.directories = texts_of(inventory.attr("directories"));
    found.protected_directories = texts_of(inventory.attr("protected_directories"));
    found.skipped_count = inventory.attr("skipped_count").cast<long long>();
    found.error_count = inventory.attr("error_count").cast<long long>();
    found.authorization = json_of(inventory.attr("authorization"));
    for (const auto &note : py::reinterpret_borrow<py::dict>(inventory.attr("folder_notes")))
        found.folder_notes[fs(note.first)] = fs(note.second);
    found.dumps = texts_of(inventory.attr("dumps"));
    return found;
}

// A part of the core together with the model it asks, which the runtime object of app.ai answers.
template <typename Part> struct Asking {
    template <typename... Arguments>
    Asking(std::unique_ptr<Model> answering, Arguments &&...arguments)
        : model(std::move(answering)), part(*model, std::forward<Arguments>(arguments)...) {}

    // work(part) while Python is let go, for the thread that calls.
    template <typename Work> auto run(Work work) {
        carry_context(*model);
        const py::gil_scoped_release release;
        return work(part);
    }

    std::unique_ptr<Model> model;
    Part part;
};

// A file row with what the model said of it; a row without a description has no 'what'.
DescribedFile described_of(const py::dict &row) {
    const auto field = [&](const char *name) { return row.contains(name) ? said(row[name]) : ""; };
    DescribedFile file;
    file.id = row["id"].cast<int>();
    file.name = fs(row["name"]);
    file.rel_path = fs(row["rel_path"]);
    file.basis = fs(row["basis"]);
    file.facts = field("facts");
    file.what = field("what");
    file.category = field("category");
    if (row.contains("things"))
        for (const py::handle thing : row["things"])
            file.things.push_back(said(thing));
    return file;
}

// A picture of a file for the model, made by the functions of app.ai.media: a JPEG, or nothing.
Pictures pictures_of(const py::object &frames) {
    return [frames](const Text &path, const Text &basis, int side) -> Text {
        const py::gil_scoped_acquire python;
        try {
            const py::object picture = frames[text(basis)](path_object(path), side);
            return picture.is_none() ? "" : picture.cast<Text>();
        } catch (py::error_already_set &error) {
            fail(error);
        }
    };
}

// The plan as Python code holds it, with the folder records its inventory came with.
py::object object_of(const OrganizationPlan &plan, const py::object &authorization) {
    py::list actions;
    for (const PlanAction &action : plan.actions)
        actions.append(object_of(action));
    return carrier("OrganizationPlan")(text(plan.root), actions, texts(plan.warnings), plan.excluded_count, authorization);
}

// The relative paths to plan alone; all of them when none are given.
std::optional<std::unordered_set<Text>> only_of(const py::object &files) {
    if (files.is_none())
        return std::nullopt;
    std::unordered_set<Text> only;
    for (const py::handle name : files)
        only.insert(fs(name));
    return only;
}

// A path given or left out: "" for None and for nothing.
Text optional_path(py::handle path) {
    return PyObject_IsTrue(path.ptr()) == 1 ? fs(path) : "";
}

// ---- search

py::object object_of(const SearchReport &report) {
    py::list results;
    for (const FoundFile &file : report.results) {
        py::dict result;
        result["id"] = text(file.id);
        result["name"] = text(file.name);
        result["path"] = text(file.path);
        result["type"] = text(file.type);
        result["score"] = file.score;
        result["size_bytes"] = file.size_bytes;
        result["modified"] = file.modified;
        results.append(result);
    }
    py::dict found;
    found["query"] = text(report.query);
    found["normalized_query"] = text(report.normalized_query);
    found["root"] = text(report.root);
    found["answer"] = text(report.answer);
    found["matched_files"] = report.matched_files;
    found["indexed_files"] = report.indexed_files;
    found["request"] = object_of(report.request);
    found["results"] = results;
    return found;
}

// The search as the program keeps it between requests: the models are asked anew for each one.
struct Searching {
    Text database_path;
    py::object runtime, embeddings, vision;
    std::vector<Text> exclude_patterns;
    size_t excerpt_chars;
};

}  // namespace

Text fs(py::handle path) {
    static const bool utf8 = py::module_::import("sys").attr("getfilesystemencoding")().cast<Text>() == "utf-8";
    py::object name = py::reinterpret_borrow<py::object>(path);
    if (!PyUnicode_Check(name.ptr())) {
        name = py::reinterpret_steal<py::object>(PyOS_FSPath(path.ptr()));
        if (!name)
            throw py::error_already_set();
        if (PyBytes_Check(name.ptr()))
            return {PyBytes_AS_STRING(name.ptr()), static_cast<size_t>(PyBytes_GET_SIZE(name.ptr()))};
    }
    if (utf8) {
        Py_ssize_t size = 0;
        if (const char *data = PyUnicode_AsUTF8AndSize(name.ptr(), &size))
            return {data, static_cast<size_t>(size)};
        PyErr_Clear();  // a name that is not valid text, held as lone surrogates
    }
    const py::object bytes = py::reinterpret_steal<py::object>(
        WINDOWS ? PyUnicode_AsEncodedString(name.ptr(), "utf-8", "surrogatepass") : PyUnicode_EncodeFSDefault(name.ptr()));
    if (!bytes)
        throw py::error_already_set();
    return {PyBytes_AS_STRING(bytes.ptr()), static_cast<size_t>(PyBytes_GET_SIZE(bytes.ptr()))};
}

py::str text(const Text &value) {
    const Py_ssize_t size = static_cast<Py_ssize_t>(value.size());
    PyObject *decoded = WINDOWS ? PyUnicode_DecodeUTF8(value.data(), size, "surrogatepass")
                                : PyUnicode_DecodeFSDefaultAndSize(value.data(), size);
    if (!decoded)
        throw py::error_already_set();
    return py::reinterpret_steal<py::str>(decoded);
}

py::object path_object(const Text &path) {
    return py::module_::import("pathlib").attr("Path")(text(path));
}

Json json_of(py::handle value) {
    if (value.is_none())
        return {};
    if (PyBool_Check(value.ptr()))
        return value.is(py::handle(Py_True));
    if (PyLong_Check(value.ptr()))
        return Json::integer(fs(py::str(value)));
    if (PyFloat_Check(value.ptr()))
        return PyFloat_AS_DOUBLE(value.ptr());
    if (PyUnicode_Check(value.ptr()))
        return fs(value);
    if (PyDict_Check(value.ptr())) {
        Json object = Json::object();
        // A name that is not a str is written as json.dumps writes it: 1, 1.5, true, null.
        for (const auto &member : py::reinterpret_borrow<py::dict>(value))
            object.members.emplace_back(PyUnicode_Check(member.first.ptr()) ? fs(member.first) : json_of(member.first).dump(),
                                        json_of(member.second));
        return object;
    }
    if (!PyList_Check(value.ptr()) && !PyTuple_Check(value.ptr()))
        throw py::type_error("Not a JSON value: " + Text(py::repr(value)));
    Json array = Json::array();
    for (const py::handle item : value)
        array.items.push_back(json_of(item));
    return array;
}

Text said(py::handle words) {
    if (!PyUnicode_Check(words.ptr()))
        throw py::type_error("Not text: " + Text(py::repr(words)));
    Py_ssize_t size = 0;
    if (const char *data = PyUnicode_AsUTF8AndSize(words.ptr(), &size))
        return {data, static_cast<size_t>(size)};
    PyErr_Clear();
    return py::reinterpret_steal<py::bytes>(PyUnicode_AsEncodedString(words.ptr(), "utf-8", "replace"));
}

void fail(py::error_already_set &error) {
    if (error.matches(PyExc_InterruptedError))
        throw Interrupted(fs(py::str(error.value())));
    for (const auto &[type, kind] : {std::pair{PyExc_OSError, Failure::Os}, std::pair{PyExc_RuntimeError, Failure::Runtime},
                                     std::pair{PyExc_ValueError, Failure::Value}})
        if (error.matches(type)) {
            const py::object number = py::getattr(error.value(), "errno", py::none());
            throw Failure(kind, fs(py::str(error.value())), number.is_none() ? 0 : number.cast<int>(), kept(error.value()));
        }
    throw;
}

std::shared_ptr<void> kept(py::handle exception) {
    const auto release = [](void *held) {
        const py::gil_scoped_acquire python;
        delete static_cast<py::object *>(held);
    };
    return std::shared_ptr<void>(new py::object(py::reinterpret_borrow<py::object>(exception)), release);
}

PYBIND11_MODULE(api, module) {
    module.doc() = "The QuickFiles core.";
    py::register_exception_translator([](std::exception_ptr raised) {
        try {
            if (raised)
                std::rethrow_exception(raised);
        } catch (const Failure &failure) {
            const py::object exception = exception_of(failure);
            PyErr_SetObject(py::type::handle_of(exception).ptr(), exception.ptr());
        } catch (const Interrupted &stopped) {
            PyErr_SetString(PyExc_InterruptedError, stopped.what());
        } catch (const DatabaseError &error) {
            PyErr_SetString(py::module_::import("sqlite3").attr("OperationalError").ptr(), error.what());
        }
    });
    write_log_to([](Level level, const char *part, const Text &message) {
        const py::gil_scoped_acquire python;
        py::module_::import("logging").attr("getLogger")(part).attr("log")(static_cast<int>(level), text(message));
    });

    add_carriers(module);
    module.attr("APP_DATA_DIR_NAME") = APP_DATA_DIR_NAME;
    py::dict search_kinds;
    for (const auto &[kind, extensions] : SEARCH_KINDS)
        search_kinds[text(kind)] = extension_set(extensions);
    module.attr("SEARCH_KINDS") = search_kinds;
    module.attr("SHORTCUT_EXTENSIONS") = extension_set(SHORTCUT_EXTENSIONS);
    module.attr("EXECUTABLE_EXTENSIONS") = extension_set(EXECUTABLE_EXTENSIONS);
    module.attr("PARTIAL_DOWNLOAD_EXTENSIONS") = extension_set(PARTIAL_DOWNLOAD_EXTENSIONS);
    module.attr("CONSERVATIVE_EXTENSIONS") = extension_set(CONSERVATIVE_EXTENSIONS);
    module.attr("READABLE_EXTENSIONS") = extension_set(READABLE_EXTENSIONS);

    module.def("is_valid_filename", [](py::handle name) {
        if (PyUnicode_Check(name.ptr()))
            return is_valid_filename(fs(name));
        if (PyObject_IsTrue(name.ptr()) == 1)
            throw py::type_error("A filename must be a str");
        return false;
    }, py::arg("name"), "Whether the name can be a file's or folder's name on Windows and Linux alike.");
    module.def("relative_parts", [](py::handle value) {
        if (!PyUnicode_Check(value.ptr()))
            throw py::type_error("A relative path must be a str");
        py::list parts;
        for (const Text &part : relative_parts(fs(value)))
            parts.append(text(part));
        return py::tuple(parts);
    }, py::arg("value"), "The parts of a relative path, each a valid filename; either slash separates them.");

    module.def("resolve_safe", [](py::handle path) { return path_object(resolve_safe(fs(path))); }, py::arg("path"),
               "The path with the home folder written out and every link followed.");
    module.def("blocked_roots", [] {
        py::list roots;
        for (const Text &root : blocked_roots())
            roots.append(path_object(root));
        return roots;
    }, "The protected locations.");
    module.def("is_blocked", [](py::handle path) { return is_blocked(fs(path)); }, py::arg("path"),
               "Whether the path is in a protected location.");
    module.def("validate_root_selection", [](py::handle root) {
        const auto [selectable, reason] = validate_root_selection(fs(root));
        return py::make_tuple(selectable, text(reason));
    }, py::arg("root"), "Whether the folder may be selected, and the reason when it may not.");
    module.def("is_link", [](py::handle path) { return is_link(fs(path)); }, py::arg("path"),
               "A symbolic link or, on Windows, a junction.");

    py::list standard_folders;
    for (const Text &name : STANDARD_FOLDERS)
        standard_folders.append(text(name));
    module.attr("STANDARD_FOLDERS") = py::tuple(standard_folders);
    module.def("standard_folder", [](py::handle name) -> py::object {
        const Text folder = standard_folder(fs(name));
        return folder.empty() ? py::object(py::none()) : path_object(folder);
    }, py::arg("name"), "The user's standard folder of that name as the operating system reports it, or None.");

    module.def("checked_path", [](py::handle root, py::handle below) {
        if (!PyUnicode_Check(below.ptr()))
            throw py::type_error("A relative path must be a str");
        return path_object(checked_path(fs(root), relative(fs(below))));
    }, py::arg("root"), py::arg("relative"), "The item's path, once it is known to be one the organizer may move.");
    module.def("checked_read_path", [](py::handle root, py::handle below) {
        return path_object(checked_read_path(fs(root), fs(below)));
    }, py::arg("root"), py::arg("relative"),
               "Read-only searches accept local filenames without portable rename restrictions.");
    py::class_<WalkCheck>(module, "WalkCheck").def("__call__", [](const WalkCheck &check, py::handle below, py::handle item) {
        return check.allowed(fs(below), fs(item));
    }, py::arg("relative"), py::arg("path"));
    module.def("walk_read_check", [](py::handle root) { return WalkCheck(fs(root)); }, py::arg("root"),
               "checked_read_path for a top-down walk of a validated, resolved root that enters only the\n"
               "folders this accepts. Returns allowed(relative, path) for the entry's path below the root\n"
               "and its full path.");

    module.def("directory_state", [](py::handle folder) { return object_of(directory_state(fs(folder))); }, py::arg("path"),
               "The folder's identity and the state of every entry directly inside it.");
    module.def("identity", [](py::handle info) {
        py::list values;
        for (const char *field : {"st_dev", "st_ino", "st_size", "st_mtime_ns", "st_ctime_ns"})
            values.append(info.attr(field));
        return values;
    }, py::arg("info"), "What a plan remembers of a source, from its os.stat result.");
    module.def("content_hash", [](py::handle path, py::object cancelled) {
        const Text item = fs(path);
        const Cancelled stopped = cancelled_of(cancelled);
        const py::gil_scoped_release release;
        return content_hash(item, stopped);
    }, py::arg("path"), py::arg("cancelled") = py::none(),
               "SHA-256 of a file, or of a folder's relative paths and file hashes.");
    module.def("find_duplicates", [](py::handle paths, py::object cancelled, py::object hashed) {
        std::vector<Text> items;
        std::unordered_map<Text, py::object> given;  // the caller's own path objects
        for (const py::handle path : paths) {
            items.push_back(fs(path));
            given.emplace(items.back(), py::reinterpret_borrow<py::object>(path));
        }
        const Cancelled stopped = cancelled_of(cancelled);
        ContentHash hasher = content_hash;
        if (!hashed.is_none())
            hasher = [&](const Text &path, const Cancelled &) {
                const py::gil_scoped_acquire python;
                try {
                    return fs(hashed(given.at(path), cancelled));
                } catch (py::error_already_set &error) {
                    fail(error);
                }
            };
        std::vector<std::pair<Text, Text>> found;
        {
            const py::gil_scoped_release release;
            found = find_duplicates(items, stopped, hasher);
        }
        py::dict duplicates;
        for (const auto &[copy, kept] : found)
            duplicates[given.at(copy)] = given.at(kept);
        return duplicates;
    }, py::arg("paths"), py::arg("cancelled") = py::none(), py::arg("hashed") = py::none(),
               "{duplicate path: the path kept in its place} among the given files and folders. Of equal\n"
               "items the one with the shortest name is kept (\"report.pdf\" over \"report (1).pdf\").\n"
               "hashed: content_hash, or a caller's version of it that remembers unchanged files.");

    module.def("kind_of", [](py::handle extension) { return text(kind_of(fs(extension))); }, py::arg("extension"),
               "The broad kind of the files with that extension, such as 'image'; 'unknown' for any other.");
    module.def("type_label", [](py::handle name, bool is_dir, bool executable) {
        return text(type_label(fs(name), is_dir, executable));
    }, py::arg("name"), py::kw_only(), py::arg("is_dir") = false, py::arg("executable") = false,
               "A specific type for people, such as \"PDF document\" or \"ZIP archive\", from the name alone.");
    module.def("size_text", [](long long size) { return text(size_text(size)); }, py::arg("size"),
               "A byte count as people read it: \"1.4 MB\".");

    module.def("compact", [](const py::str &words) { return text(compact(said(words))); }, py::arg("text"),
               "PDF typography (curly quotes, ligatures, dashes) as plain characters, every run of whitespace as one space.");
    module.def("read_content", [](py::handle entry, long long read_limit, size_t max_chars, py::object cancelled) {
        const FileEntry file = file_of(entry);
        const Cancelled stopped = cancelled_of(cancelled);
        Text excerpt;
        {
            const py::gil_scoped_release release;
            excerpt = read_content(file, read_limit, max_chars, stopped);
        }
        return text(excerpt);
    }, py::arg("entry"), py::arg("read_limit") = 1200, py::kw_only(), py::arg("max_chars") = 180, py::arg("cancelled") = py::none(),
               "A short excerpt for search: three PDF pages, every slide, a document's text or archive names.");
    module.def("extract_evidence", [](py::handle entry, py::object cancelled) {
        const FileEntry file = file_of(entry);
        const Cancelled stopped = cancelled_of(cancelled);
        ContentEvidence evidence;
        {
            const py::gil_scoped_release release;
            evidence = extract_evidence(file, stopped);
        }
        return named(py::arg("status") = text(evidence.status), py::arg("text") = text(evidence.text));
    }, py::arg("entry"), py::kw_only(), py::arg("cancelled") = py::none(),
               "What a file says, bounded, for the organizer to describe it from.\n"
               "status: content, archive_listing, no_text, unsupported or unreadable.");
    module.def("pdf_layout", [](py::handle path, py::object cancelled) {
        const Text file = fs(path);
        const Cancelled stopped = cancelled_of(cancelled);
        PdfLayout layout;
        {
            const py::gil_scoped_release release;
            layout = pdf_layout(file, stopped);
        }
        py::dict found;
        found["images"] = layout.images;
        found["shapes"] = layout.shapes;
        found["image_coverage"] = layout.image_coverage;
        return found;
    }, py::arg("path"), py::kw_only(), py::arg("cancelled") = py::none(),
               "What the first three pages of a PDF hold besides text, without rendering them.");
    module.def("pdf_page_picture", [](py::handle path, int side) {
        const Text file = fs(path);
        Picture picture;
        {
            const py::gil_scoped_release release;
            picture = pdf_page_picture(file, side);
        }
        return py::make_tuple(picture.width, picture.height, py::bytes(picture.rgb));
    }, py::arg("path"), py::arg("side"),
               "The first page of a PDF drawn on white, its longer side that many pixels: (width, height, RGB bytes).");

    module.def("media_facts", [](py::handle path, py::handle extension, const py::object &recording_facts) {
        const Text file = fs(path), kind = fs(extension);
        const RecordingFacts recording = recording_facts_of(recording_facts);
        Text facts;
        {
            const py::gil_scoped_release release;
            facts = media_facts(file, kind, recording);
        }
        return text(facts);
    }, py::arg("path"), py::arg("extension"), py::arg("recording_facts") = py::none(),
               "One line of facts for a picture, video or sound file; '' for any other file or none found.\n"
               "recording_facts(path, video) reads the video and sound files.");

    module.def("scanner_binary", [] { return path_object(scanner_binary()); },
               "The scanner program; packaged apps must include core/win32/bin.");
    py::class_<Scanner>(module, "Scanner", "The files below a folder, as the scanner program lists them.")
        .def(py::init([](py::handle root, const py::object &exclude_patterns, const py::object &progress_cb,
                         const py::object &cancelled, int threads, const py::object &filing_folders) {
            return std::make_unique<Scanner>(
                fs(root), scanner_binary(), exclude_patterns.is_none() ? std::vector<Text>() : texts_of(exclude_patterns),
                progress_of(progress_cb), cancelled_of(cancelled), threads,
                filing_folders.is_none() ? std::nullopt : std::optional(texts_of(filing_folders)));
        }), py::arg("root"), py::kw_only(), py::arg("exclude_patterns") = py::none(), py::arg("progress_cb") = py::none(),
             py::arg("cancelled") = py::none(), py::arg("threads") = 0, py::arg("filing_folders") = py::none())
        .def_property_readonly("root", [](const Scanner &self) { return path_object(self.root); })
        .def_property("binary_path", [](const Scanner &self) { return path_object(self.binary); },
                      [](Scanner &self, py::handle path) { self.binary = fs(path); })
        .def_readonly("native_threads", &Scanner::native_threads)
        .def("scan", [](Scanner &self) {
            ScanInventory inventory;
            {
                const py::gil_scoped_release release;
                inventory = self.scan();
            }
            return object_of(inventory);
        });

    module.attr("SURVEY_FOLDERS") = SURVEY_FOLDERS;
    module.def("folder_evidence", [](py::handle path, const py::object &cancelled, py::handle heading, py::handle location,
                                     size_t budget) {
        const Text folder = fs(path), title = optional_path(heading), where = fs(location);
        const Cancelled stopped = cancelled_of(cancelled);
        FolderEvidence evidence;
        {
            const py::gil_scoped_release release;
            evidence = folder_evidence(folder, stopped, nullptr, title, where, budget);
        }
        return py::make_tuple(text(evidence.text), text(evidence.signature));
    }, py::arg("path"), py::arg("cancelled") = py::none(), py::kw_only(), py::arg("heading") = py::none(), py::arg("location") = "",
               py::arg("budget") = 40000,
               "(layout facts for one folder as plain text, a signature of its direct entries).\n"
               "budget: the most entries counted below the folder.");
    py::class_<Asking<FolderPolicy>>(module, "FolderPolicy", "Decides which folders the organizer may enter: only collections a person keeps.")
        .def(py::init([](const py::object &runtime, const py::object &progress_cb, const py::object &cancelled, py::handle cache_path) {
            return std::make_unique<Asking<FolderPolicy>>(python_model(runtime, progress_cb, cancelled), scanner_binary(),
                                                          status_of(progress_cb), cancelled_of(cancelled), optional_path(cache_path));
        }), py::arg("runtime"), py::arg("progress_cb") = py::none(), py::arg("cancelled") = py::none(), py::arg("cache_path") = py::none())
        .def("classify", [](Asking<FolderPolicy> &self, py::handle path) {
            const Text folder = fs(path);
            const FolderJudgment judgment = self.run([&](FolderPolicy &policy) { return policy.classify(folder); });
            return py::make_tuple(text(judgment.role), object_of(judgment.state), text(judgment.what), judgment.dump);
        }, py::arg("path"),
             "(role, directory snapshot, short description, dump); role is unit, collection or uncertain,\n"
             "and dump says a collection holds unrelated files that were only put aside.")
        .def("scan", [](Asking<FolderPolicy> &self, py::handle root, const py::object &exclude_patterns, const py::object &progress_cb) {
            const Text folder = fs(root);
            const std::vector<Text> patterns = exclude_patterns.is_none() ? std::vector<Text>() : texts_of(exclude_patterns);
            const Progress progress = progress_of(progress_cb);
            return object_of(self.run([&](FolderPolicy &policy) { return policy.scan(folder, patterns, progress); }));
        }, py::arg("root"), py::kw_only(), py::arg("exclude_patterns") = py::none(), py::arg("progress_cb") = py::none(),
             "The files of the selected folder and of every collection below it.");

    module.def("label_key", [](const py::str &label) { return text(label_key(said(label))); }, py::arg("text"),
               "Spelling-insensitive key: case, spacing and punctuation never distinguish two labels.");
    py::class_<Asking<Grouping>>(module, "Grouping", "Folders from per-file facts, decided by short, focused model judgments.")
        .def(py::init([](const py::object &runtime, py::handle root, const py::object &existing, bool allow_new, const py::object &progress_cb,
                         const py::object &cancelled) {
            std::vector<ExistingFolder> folders;
            for (const py::handle folder : existing)
                folders.push_back({fs(folder["path"]), texts_of(folder["names"]), said(folder["about"])});
            return std::make_unique<Asking<Grouping>>(python_model(runtime, progress_cb, cancelled), fs(root), std::move(folders), allow_new,
                                                      status_of(progress_cb));
        }), py::arg("runtime"), py::arg("root"), py::arg("existing"), py::kw_only(), py::arg("allow_new") = true,
             py::arg("progress_cb") = py::none(), py::arg("cancelled") = py::none(),
             "existing: [{'path', 'names', 'about'}] for the collections that already hold files.")
        .def_property_readonly("failures", [](const Asking<Grouping> &self) { return self.part.failures(); },
                               "Model calls without a usable answer.")
        .def("place", [](Asking<Grouping> &self, const py::object &rows) {
            std::vector<DescribedFile> files;
            for (const py::handle row : rows)
                files.push_back(described_of(py::reinterpret_borrow<py::dict>(row)));
            const Ordered<int, Placement> *placed = self.run([&](Grouping &grouping) { return &grouping.place(files); });
            py::dict folders;
            for (const auto &[id, placement] : *placed)
                folders[py::int_(id)] = py::make_tuple(text(placement.folder), text(placement.reason));
            return folders;
        }, py::arg("rows"), "{file id: (folder path, reason)} for the files that have a supported folder.");

    py::class_<Asking<Planner>>(module, "Planner", "Plans where the loose files of a selected folder belong. Nothing moves until the user applies.")
        .def(py::init([](const py::object &runtime, const py::object &progress_cb, const py::object &cancelled, bool shortcuts_movable,
                         bool executables_movable, py::handle cache_path) {
            const py::module_ media = py::module_::import("app.ai.media");
            return std::make_unique<Asking<Planner>>(
                python_model(runtime, progress_cb, cancelled), scanner_binary(), status_of(progress_cb), cancelled_of(cancelled),
                shortcuts_movable, executables_movable, optional_path(cache_path), recording_facts_of(media.attr("recording_facts")),
                pictures_of(media.attr("FRAMES")));
        }), py::arg("runtime"), py::arg("progress_cb") = py::none(), py::arg("cancelled") = py::none(), py::kw_only(),
             py::arg("shortcuts_movable") = false, py::arg("executables_movable") = false, py::arg("cache_path") = py::none())
        .def("scan", [](Asking<Planner> &self, py::handle root, const py::object &exclude_patterns, const py::object &progress_cb,
                        const py::object &only_files, bool existing_only) {
            const Text folder = fs(root);
            const std::vector<Text> patterns = exclude_patterns.is_none() ? std::vector<Text>() : texts_of(exclude_patterns);
            const Progress progress = progress_of(progress_cb);
            const std::optional<std::unordered_set<Text>> only = only_of(only_files);
            const std::pair<ScanInventory, OrganizationPlan> found = self.run([&](Planner &planner) {
                return planner.scan(folder, patterns, progress, only ? &*only : nullptr, existing_only);
            });
            const py::object inventory = object_of(found.first);
            return py::make_tuple(inventory, object_of(found.second, inventory.attr("authorization")));
        }, py::arg("root"), py::kw_only(), py::arg("exclude_patterns") = py::none(), py::arg("progress_cb") = py::none(),
             py::arg("only_files") = py::none(), py::arg("existing_only") = false,
             "(inventory, plan) for the selected folder: its survey, then plan() for what the survey lets in.")
        .def("plan", [](Asking<Planner> &self, const py::object &inventory, const py::object &only_files, bool existing_only) {
            const ScanInventory listed = inventory_of(inventory);
            const std::optional<std::unordered_set<Text>> only = only_of(only_files);
            const OrganizationPlan plan = self.run([&](Planner &planner) { return planner.plan(listed, only ? &*only : nullptr, existing_only); });
            return object_of(plan, inventory.attr("authorization"));
        }, py::arg("inventory"), py::kw_only(), py::arg("only_files") = py::none(), py::arg("existing_only") = false,
             "only_files: plan these relative paths alone. existing_only: file into existing folders only.");

    py::class_<Searching>(module, "FileSearch", "Read-only file search: plan the request, update a local file map, retrieve, report.")
        .def(py::init([](py::handle database_path, py::object runtime, py::object embeddings, const py::object &exclude_patterns,
                         size_t excerpt_chars, py::object vision) {
            return Searching{fs(database_path), std::move(runtime), std::move(embeddings), std::move(vision),
                             exclude_patterns.is_none() ? std::vector<Text>() : texts_of(exclude_patterns), excerpt_chars};
        }), py::arg("database_path"), py::arg("runtime"), py::arg("embeddings"), py::arg("exclude_patterns") = py::none(),
             py::arg("excerpt_chars") = 2000, py::arg("vision") = py::none())
        .def_readwrite("vision", &Searching::vision)
        .def("search", [](const Searching &self, py::handle root, py::handle query, const py::object &status_cb, const py::object &progress_cb,
                          const py::object &cancelled) {
            const std::unique_ptr<Model> model = python_model(self.runtime, status_cb, cancelled);
            const std::unique_ptr<Embedder> embedder = python_embedder(self.embeddings, status_cb, progress_cb, cancelled);
            const std::unique_ptr<Vision> vision = self.vision.is_none() ? nullptr : python_vision(self.vision, status_cb, cancelled);
            const FileSearch search(*model, *embedder, vision.get(), self.database_path, self.exclude_patterns, self.excerpt_chars,
                                    status_of(status_cb), cancelled_of(cancelled));
            const Text folder = fs(root), typed = said(query);
            SearchReport report;
            {
                const py::gil_scoped_release release;
                report = search.search(folder, typed);
            }
            return object_of(report);
        }, py::arg("root"), py::arg("query"), py::arg("status_cb") = py::none(), py::arg("progress_cb") = py::none(),
             py::arg("cancelled") = py::none(), "The files of the folder that fit the request, as a dict with the answer in words.");

    py::class_<Asking<SearchScope>>(module, "SearchScope", "Decides which folders a search enters: generated trees are skipped.")
        .def(py::init([](const py::object &runtime, py::handle cache_path, const py::object &status, const py::object &cancelled) {
            return std::make_unique<Asking<SearchScope>>(python_model(runtime, status, cancelled), fs(cache_path), status_of(status),
                                                         cancelled_of(cancelled));
        }), py::arg("runtime"), py::arg("cache_path"), py::arg("status") = py::none(), py::arg("cancelled") = py::none())
        .def_property_readonly("calls", [](const Asking<SearchScope> &self) { return self.part.calls; })
        .def_property_readonly("cached", [](const Asking<SearchScope> &self) { return self.part.cached; })
        .def_property_readonly("deferred", [](const Asking<SearchScope> &self) { return self.part.deferred; })
        .def("allowed", [](Asking<SearchScope> &self, const py::list &paths, const py::object &include) {
            const std::vector<Text> folders = texts_of(paths);
            const Included included = included_of(include);
            const std::vector<Text> entered = self.run([&](SearchScope &scope) { return scope.allowed(folders, included); });
            // The paths are handed back as they were given.
            py::list kept;
            for (size_t index = 0, next = 0; index < folders.size() && next < entered.size(); ++index)
                if (folders[index] == entered[next]) {
                    kept.append(paths[index]);
                    ++next;
                }
            return kept;
        }, py::arg("paths"), py::arg("include") = py::none(), "Those of the folders that the search enters.");

    module.def("readable", [](py::handle name) { return text(readable(said(name))); }, py::arg("text"),
               "A name as words: split at punctuation, at a capital after a small letter and between letters and numbers.");
    module.def("keyword_found", [](py::handle keyword, py::handle words) { return keyword_found(said(keyword), said(words)); },
               py::arg("keyword"), py::arg("text"), "Whether a keyword or phrase is found in readable text.");

    py::class_<ArrivalWatch>(module, "ArrivalWatch", "Remembers what a watched folder held, so only files that arrive later are filed.")
        .def(py::init<>())
        .def("reset", &ArrivalWatch::reset)
        .def("note_present", [](ArrivalWatch &self, py::handle root) { self.note_present(fs(root)); }, py::arg("root"))
        .def("ready", [](ArrivalWatch &self, py::handle root, const py::object &patterns, bool shortcuts_movable, bool executables_movable) {
            const auto [names, waiting] = self.ready(fs(root), texts_of(patterns), shortcuts_movable, executables_movable);
            return py::make_tuple(texts(names), waiting);
        }, py::arg("root"), py::arg("patterns"), py::kw_only(), py::arg("shortcuts_movable"), py::arg("executables_movable"),
             "(names of new files that may be filed now, whether any file is still being written).\n"
             "A file counts as finished once its size is the same on two checks.");

    py::class_<Preparation>(module, "Preparation", "The files of an inventory that may be organized, each with what was read from it.")
        .def(py::init([](const py::object &progress_cb, const py::object &cancelled, py::handle cache_path, bool shortcuts_movable,
                         bool executables_movable, const py::object &recording_facts) {
            return std::make_unique<Preparation>(status_of(progress_cb), cancelled_of(cancelled), optional_path(cache_path),
                                                 shortcuts_movable, executables_movable, recording_facts_of(recording_facts));
        }), py::arg("progress_cb") = py::none(), py::arg("cancelled") = py::none(), py::kw_only(), py::arg("cache_path") = py::none(),
             py::arg("shortcuts_movable") = false, py::arg("executables_movable") = false, py::arg("recording_facts") = py::none())
        .def_readonly("cache_hits", &Preparation::cache_hits)
        .def("prepare", [](Preparation &self, py::handle inventory, const py::object &only_files) {
            const ScanInventory listed = inventory_of(inventory);
            const std::optional<std::unordered_set<Text>> only = only_of(only_files);
            std::vector<PreparedFile> files;
            {
                const py::gil_scoped_release release;
                files = self.prepare(listed, only ? &*only : nullptr);
            }
            py::list rows;
            for (const PreparedFile &file : files) {
                py::dict row;
                row["id"] = file.id;
                row["name"] = text(file.name);
                row["rel_path"] = text(file.rel_path);
                row["size"] = file.size;
                row["modified"] = file.modified;
                row["basis"] = text(file.basis);
                row["facts"] = text(file.facts);
                row["evidence"] = text(file.evidence);
                row["source_identity"] = object_of(file.source_identity);
                rows.append(row);
            }
            return rows;
        }, py::arg("inventory"), py::arg("only_files") = py::none(),
             "The loose files and the files put aside in a dump, each as the row the organizer describes it from.");

    py::class_<LocalCache>(module, "LocalCache")
        .def(py::init([](py::handle path) { return LocalCache(optional_path(path)); }),
             py::arg("path") = py::none())
        .def("get", [](const LocalCache &self, py::handle key) {
            const Text name = fs(key);
            Json value;
            {
                const py::gil_scoped_release release;
                value = self.get(name);
            }
            return object_of(value);
        }, py::arg("key"))
        .def("put", [](const LocalCache &self, py::handle key, py::handle value) {
            const Text name = fs(key);
            const Json converted = json_of(value);
            const py::gil_scoped_release release;
            self.put(name, converted);
        }, py::arg("key"), py::arg("value"));
    module.def("close_caches", [] {
        const py::gil_scoped_release release;
        close_caches();
    }, "Close every cache file once an operation ends, so nothing stays open between operations.");
    module.def("cache_key", [](const py::args &values) { return cache_key(json_of(values)); },
               "The key for what was made from these values.");

    py::class_<Validator>(module, "Validator")
        .def(py::init([](py::handle root, bool shortcuts_movable, bool executables_movable) {
            return Validator(fs(root), shortcuts_movable, executables_movable);
        }), py::arg("root"), py::kw_only(), py::arg("shortcuts_movable") = false, py::arg("executables_movable") = false)
        .def("validate_plan", [](const Validator &self, py::handle plan) { return object_of(self.validate_plan(plan_of(plan))); },
             py::arg("plan"));

    py::class_<Journal>(module, "Journal", "The operation journal: every change apply makes, written before it is made.")
        .def(py::init([](py::handle path) {
            const Text file = fs(path);
            const py::gil_scoped_release release;
            return std::make_unique<Journal>(file);
        }), py::arg("path"))
        .def("close", [](Journal &self) {
            const py::gil_scoped_release release;
            self.close();
        }, "Nothing stays open between operations; the next call opens the file again.")
        .def("get_latest_batch", [](Journal &self) {
            std::optional<JournalBatch> batch;
            {
                const py::gil_scoped_release release;
                batch = self.get_latest_batch();
            }
            return object_of(batch);
        }, "The newest batch that is not undone, or None.")
        .def("get_batch_by_id", [](Journal &self, long long batch_id) {
            std::optional<JournalBatch> batch;
            {
                const py::gil_scoped_release release;
                batch = self.get_batch_by_id(batch_id);
            }
            return object_of(batch);
        }, py::arg("batch_id"));

    module.def("safe_move", [](py::handle source, py::handle destination) {
        const Text from = fs(source), to = fs(destination);
        const py::gil_scoped_release release;
        safe_move(from, to);
    }, py::arg("source"), py::arg("destination"), "Move without replacing an existing file, including across volumes.");
    py::class_<Executor>(module, "Executor", "Apply the approved map with source snapshots, checksums and the undo journal.")
        .def(py::init([](py::handle root, Journal &journal, const py::object &progress_cb, const py::object &cancelled,
                         bool shortcuts_movable, bool executables_movable) {
            return std::make_unique<Executor>(fs(root), journal, progress_of(progress_cb), cancelled_of(cancelled),
                                              shortcuts_movable, executables_movable);
        }), py::arg("root"), py::arg("journal"), py::arg("progress_cb") = py::none(), py::arg("cancelled") = py::none(),
             py::arg("shortcuts_movable") = false, py::arg("executables_movable") = false, py::keep_alive<1, 3>())
        .def("apply", [](Executor &self, py::handle plan) {
            const OrganizationPlan approved = plan_of(plan);
            ExecutionResult result;
            {
                const py::gil_scoped_release release;
                result = self.apply(approved);
            }
            const py::object batch_id = result.batch_id ? py::object(py::int_(*result.batch_id)) : py::object(py::none());
            return named(py::arg("succeeded") = result.succeeded, py::arg("failed") = result.failed,
                         py::arg("skipped") = result.skipped, py::arg("errors") = texts(result.errors),
                         py::arg("batch_id") = batch_id);
        }, py::arg("plan"));
    py::class_<UndoEngine>(module, "UndoEngine", "Reverse successful journal entries, retaining conflicts for a later retry.")
        .def(py::init([](py::handle root, Journal &journal, const py::object &progress_cb) {
            return std::make_unique<UndoEngine>(fs(root), journal, progress_of(progress_cb));
        }), py::arg("root"), py::arg("journal"), py::arg("progress_cb") = py::none(), py::keep_alive<1, 3>())
        .def("undo_batch", [](UndoEngine &self, long long batch_id) {
            UndoResult result;
            {
                const py::gil_scoped_release release;
                result = self.undo_batch(batch_id);
            }
            return named(py::arg("reversed_ok") = result.reversed_ok, py::arg("skipped") = result.skipped,
                         py::arg("errors") = texts(result.errors));
        }, py::arg("batch_id"));
}
