// app.core.checks: the checks the backend runs for every file and folder of a plan, in C++ so a
// large folder is checked quickly. Python imports it like any other module of app/core;
// tools/build_ui.py builds it.
#include "checks.h"

#include <chrono>
#include <cstring>
#include <memory>

py::object exception_of(const Failure &failure) {
    if (failure.raised)
        return failure.raised;
    const py::str message = text(failure.message);
    switch (failure.kind) {
    case Failure::Os:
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

void fail(py::error_already_set &error) {
    for (const auto &[type, kind] : {std::pair{PyExc_OSError, Failure::Os}, std::pair{PyExc_RuntimeError, Failure::Runtime},
                                     std::pair{PyExc_ValueError, Failure::Value}})
        if (error.matches(type))
            throw Failure{kind, {}, 0, error.value()};
    throw;
}

py::module_ blocked_paths() {
    return py::module_::import("app.core.blocked_paths");
}

double monotonic() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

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

PYBIND11_MODULE(checks, module) {
    module.doc() = "File-name, path, folder and plan checks of the QuickFiles backend.";
    py::register_exception_translator([](std::exception_ptr raised) {
        try {
            if (raised)
                std::rethrow_exception(raised);
        } catch (const Failure &failure) {
            const py::object exception = exception_of(failure);
            PyErr_SetObject(py::type::handle_of(exception).ptr(), exception.ptr());
        }
    });
    const auto path = [](const Text &value) { return py::module_::import("pathlib").attr("Path")(text(value)); };

    module.def("is_valid_filename", &is_valid_filename, py::arg("name"),
               "Whether the name can be a file's or folder's name on Windows and Linux alike.");
    module.def("relative_parts", &relative_parts, py::arg("value"),
               "The parts of a relative path, each a valid filename; either slash separates them.");

    module.def("is_blocked", &is_blocked, py::arg("path"), "Whether the path is in a protected location.");
    module.def("checked_path", [path](py::handle root, py::handle below) {
        return path(checked_path(fs(root), relative(below)));
    }, py::arg("root"), py::arg("relative"), "The item's path, once it is known to be one the organizer may move.");
    module.def("checked_read_path", [path](py::handle root, py::handle below) {
        return path(checked_read_path(fs(root), fs(below)));
    }, py::arg("root"), py::arg("relative"),
               "Read-only searches accept local filenames without portable rename restrictions.");
    py::class_<WalkCheck>(module, "WalkCheck").def("__call__", [](const WalkCheck &check, py::handle below, py::handle item) {
        return check.allowed(fs(below), fs(item));
    }, py::arg("relative"), py::arg("path"));
    module.def("walk_read_check", [](py::handle root) { return WalkCheck(fs(root)); }, py::arg("root"),
               "checked_read_path for a top-down walk of a validated, resolved root that enters only the\n"
               "folders this accepts. Those are real folders inside the root, so an entry resolves to itself\n"
               "unless it is a link, and only protected locations inside the root can contain it. Returns\n"
               "allowed(relative, path) for the entry's path below the root and its full path.");

    module.def("directory_state", [](py::handle folder) { return directory_state(fs(folder)); }, py::arg("path"),
               "The folder's identity and the state of every entry directly inside it.");
    // Read at each check, so it can be changed while the program runs.
    module.attr("COMPLETE_CHECK_SECONDS") = 2.0;
    py::class_<FolderAuthorization>(module, "FolderAuthorization")
        .def(py::init([](py::handle root, py::handle records) {
            const py::object folder = py::module_::import("pathlib").attr("Path")(root);
            return std::make_unique<FolderAuthorization>(fs(blocked_paths().attr("resolve_safe")(folder)), records);
        }), py::arg("root"), py::arg("records"))
        .def("journal_state", &FolderAuthorization::journal_state)
        .def("journal_saved", &FolderAuthorization::journal_saved,
             "The journal now holds journal_state(); it is saved again once a folder is created or removed.")
        .def("begin_moves", &FolderAuthorization::begin_moves,
             "Apply has checked the whole plan against every folder and starts moving. Each file is\n"
             "still checked by itself right before its move; see COMPLETE_CHECK_SECONDS for its folders.")
        .def("check", [](FolderAuthorization &self, py::handle item, bool fresh, py::object checked) {
            Checked confirmed{nullptr, checked.is_none() ? py::object() : checked};
            self.check(fs(item), fresh, confirmed);
        }, py::arg("path"), py::kw_only(), py::arg("fresh") = true, py::arg("checked") = py::none())
        .def("created", [](FolderAuthorization &self, py::handle folder) { self.created(fs(folder)); }, py::arg("path"))
        .def("removed", [](FolderAuthorization &self, py::handle source) { self.removed(fs(source)); }, py::arg("source"))
        .def("moved", [](FolderAuthorization &self, py::handle source, py::handle destination) {
            self.moved(fs(source), fs(destination));
        }, py::arg("source"), py::arg("destination"));

    py::class_<ValidationReport>(module, "ValidationReport")
        .def_readwrite("valid_actions", &ValidationReport::valid_actions)
        .def_readwrite("rejected_actions", &ValidationReport::rejected_actions)
        .def_readwrite("warnings", &ValidationReport::warnings);
    py::class_<Validator>(module, "Validator")
        .def(py::init<py::object, bool, bool>(), py::arg("root"), py::kw_only(), py::arg("shortcuts_movable") = false,
             py::arg("executables_movable") = false)
        .def("validate_plan", &Validator::validate_plan, py::arg("plan"), py::arg("folder_state") = py::none(), py::kw_only(),
             py::arg("fresh") = true,
             "fresh=False trusts the folder snapshots and only confirms each folder is the same directory.");
}
