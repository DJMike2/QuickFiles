// app.core.checks: the checks the backend runs for every file and folder of a plan, in C++ so a
// large folder is checked quickly. Python imports it like any other module of app/core;
// tools/build_ui.py builds it.
#include "checks.h"

#include <chrono>
#include <cstring>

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
}
