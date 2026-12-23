#pragma once

#include <filesystem>
#include <string>

#include <pybind11/pybind11.h>

namespace scripting
{
    // An isolated embedded interpreter, started from a bundled CPython's folder (python.exe, Lib/, DLLs/) and nothing else:
    // no PYTHONHOME or PYTHONPATH, no installed Python, no user site folder, no registry. The bundle's own site-packages is
    // left out too: it holds the Claude panel's packages. Create and destroy it on the thread that runs scripts, which holds
    // the GIL for the runtime's whole life; every Python object kept must be released first.
    //
    // One per process: CPython cannot be fully unloaded, so a second one (also after the first is destroyed) throws.
    // From curvy (jitnodes' python/pyRuntime.h).
    class PythonRuntime
    {
    public:
        // Throws std::runtime_error with the reason when `home` is not a Python folder or the interpreter does not start.
        explicit PythonRuntime(const std::filesystem::path& home);
        // Leaves the interpreter to the process's end when a script's own thread still runs (waiting could be forever).
        ~PythonRuntime();

        PythonRuntime(const PythonRuntime&) = delete;
        PythonRuntime& operator=(const PythonRuntime&) = delete;

        // A fresh global scope for running code.
        pybind11::dict newScope() const;

        // "3.13.18" and so on.
        std::string version() const;
    };
}
