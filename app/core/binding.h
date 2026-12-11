// What the files that talk to Python share: module.cpp, python_model.cpp, and files_windows.cpp
// until Windows files are read without Python.
#pragma once

#include "model.h"

#include <pybind11/pybind11.h>

namespace py = pybind11;

// A str or path object as Text, and back as a str or a pathlib.Path.
Text fs(py::handle path);
py::str text(const Text &value);
py::object path_object(const Text &path);
// Words that did not come from the file system, such as a model's answer. Half a surrogate pair,
// which no text can hold, is read as "?".
Text said(py::handle words);
// The Failure for an OSError, RuntimeError or ValueError that Python code raised, Interrupted for
// an InterruptedError; any other exception is thrown on as it is.
[[noreturn]] void fail(py::error_already_set &error);
// A Python exception for a Failure to carry as its origin; it is released while Python is held.
std::shared_ptr<void> kept(py::handle exception);
// None, a bool, an int, a float, a str, a list or a dict as the JSON value it is.
Json json_of(py::handle value);
// The local models as the objects of app.ai answer them. progress, status and cancelled are the
// caller's own callables, or None; every request passes them on.
std::unique_ptr<Model> python_model(py::object runtime, py::object progress, py::object cancelled);
// The requests of the work that begins now go out with the context variables of the calling
// thread: they name the run in every line a request logs, whichever thread asks.
void carry_context(Model &model);
std::unique_ptr<Embedder> python_embedder(py::object embeddings, py::object status, py::object progress, py::object cancelled);
std::unique_ptr<Vision> python_vision(py::object vision, py::object status, py::object cancelled);
// A Python int of up to 128 bits as its low and high halves; false when it is no such number.
bool halves(PyObject *integer, unsigned long long &low, unsigned long long &high);
