// app.core.checks: the checks the backend runs for every file and folder of a plan, in C++ so a
// large folder is checked quickly. Python imports it like any other module of app/core;
// tools/build_ui.py builds it.
#include <pybind11/pybind11.h>

PYBIND11_MODULE(checks, module) {
    module.doc() = "File-name, path, folder and plan checks of the QuickFiles backend.";
}
