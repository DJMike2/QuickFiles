// app.core.checks: the checks the backend runs for every file and folder of a plan, in C++ so a
// large folder is checked quickly. Python imports it like any other module of app/core;
// tools/build_ui.py builds it.
#include "checks.h"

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

    module.def("is_valid_filename", &is_valid_filename, py::arg("name"),
               "Whether the name can be a file's or folder's name on Windows and Linux alike.");
    module.def("relative_parts", &relative_parts, py::arg("value"),
               "The parts of a relative path, each a valid filename; either slash separates them.");
}
