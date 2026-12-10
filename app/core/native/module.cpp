// app.core.checks: the checks the backend runs for every file and folder of a plan, in C++ so a
// large folder is checked quickly. Python imports it like any other module of app/core;
// tools/build_ui.py builds it.
#include "checks.h"

PYBIND11_MODULE(checks, module) {
    module.doc() = "File-name, path, folder and plan checks of the QuickFiles backend.";

    module.def("is_valid_filename", &is_valid_filename, py::arg("name"),
               "Whether the name can be a file's or folder's name on Windows and Linux alike.");
    module.def("relative_parts", &relative_parts, py::arg("value"),
               "The parts of a relative path, each a valid filename; either slash separates them.");
}
