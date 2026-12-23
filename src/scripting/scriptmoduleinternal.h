#pragma once

#include <pybind11/pybind11.h>

// What the bindings of the `codetools` module share. Only for src/scripting and its tests.
namespace scripting::detail
{
    // Calls `function` on the main thread and returns what it returned, or raises what it raised; directly when already there
    // or when there is no ScriptMainThreadHost.
    pybind11::object callOnMain(const pybind11::object& function, const pybind11::args& args, const pybind11::kwargs& kwargs);

    // Replaces every method and property of a bound class with one that runs on the main thread. The constructor and the other
    // construction and pickling hooks stay: they touch nothing shared.
    void guardClass(const pybind11::object& cls);
}
