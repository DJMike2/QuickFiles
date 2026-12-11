// Shared by the files of app.core.checks, the backend's per-file checks.
#pragma once

#include <pybind11/pybind11.h>

namespace py = pybind11;

// ---- names (naming.cpp)

bool is_valid_filename(py::handle name);
py::tuple relative_parts(py::handle value);
