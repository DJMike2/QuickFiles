// What the files that talk to Python share: module.cpp, and files_windows.cpp until Windows files
// are read without Python.
#pragma once

#include "core.h"

#include <pybind11/pybind11.h>

namespace py = pybind11;

// A str or path object as Text, and back.
Text fs(py::handle path);
py::str text(const Text &value);
// The Failure for an OSError, RuntimeError or ValueError that Python code raised, Interrupted for
// an InterruptedError; any other exception is thrown on as it is.
[[noreturn]] void fail(py::error_already_set &error);
// A Python int of up to 128 bits as its low and high halves; false when it is no such number.
bool halves(PyObject *integer, unsigned long long &low, unsigned long long &high);
