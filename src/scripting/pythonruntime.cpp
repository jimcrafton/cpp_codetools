#include "pythonruntime.h"

#include <pybind11/embed.h>

#include <stdexcept>

namespace py = pybind11;
namespace fs = std::filesystem;

namespace scripting
{
    namespace
    {
        bool g_runtimeCreated = false;

        void check(PyConfig& config, PyStatus status)
        {
            if (PyStatus_Exception(status) != 0)
            {
                const std::string message = PyStatus_IsError(status) != 0 && status.err_msg != nullptr ? status.err_msg : "out of memory";
                PyConfig_Clear(&config);
                throw std::runtime_error("PythonRuntime: configuration failed: " + message);
            }
        }

        void setString(PyConfig& config, wchar_t** field, const fs::path& value)
        {
            check(config, PyConfig_SetString(&config, field, value.wstring().c_str()));
        }

        // A thread a script started that Python would wait for at the end.
        bool scriptThreadRuns()
        {
            try
            {
                const py::dict modules = py::module_::import("sys").attr("modules");
                if (!modules.contains("threading"))
                {
                    return false;
                }
                const py::object threading = modules["threading"];
                const py::object mainThread = threading.attr("main_thread")();
                for (const py::handle thread : threading.attr("enumerate")())
                {
                    if (!thread.is(mainThread) && !thread.attr("daemon").cast<bool>())
                    {
                        return true;
                    }
                }
                return false;
            }
            catch (const std::exception&)
            {
                return true;   // a script broke the module: don't trust it to end
            }
        }
    }

    PythonRuntime::PythonRuntime(const fs::path& home)
    {
        if (g_runtimeCreated)
        {
            throw std::runtime_error("PythonRuntime: one was already created in this process; only one is supported");
        }
        const fs::path library = home / "Lib";
        std::error_code ignored;
        if (!fs::exists(library / "os.py", ignored))
        {
            throw std::runtime_error("PythonRuntime: no Python standard library in '" + library.u8string() + "'");
        }

        PyConfig config;
        PyConfig_InitIsolatedConfig(&config);
        config.parse_argv = 0;
        config.install_signal_handlers = 0;
        config.site_import = 0;
        config.write_bytecode = 0;   // the folder is shared with the Claude panel's sidecar
        setString(config, &config.home, home);
        // multiprocessing starts this file; pointing it at the bundled interpreter keeps it from launching the IDE again.
        setString(config, &config.executable, home / "python.exe");
        config.module_search_paths_set = 1;
        for (const fs::path& folder : {library, home / "DLLs"})
        {
            check(config, PyWideStringList_Append(&config.module_search_paths, folder.wstring().c_str()));
        }

        g_runtimeCreated = true;
        py::initialize_interpreter(&config, 0, nullptr, false);
    }

    PythonRuntime::~PythonRuntime()
    {
        if (!scriptThreadRuns())
        {
            py::finalize_interpreter();
        }
    }

    py::dict PythonRuntime::newScope() const
    {
        py::dict scope;
        scope["__builtins__"] = py::module_::import("builtins");
        scope["__name__"] = "__main__";
        return scope;
    }

    std::string PythonRuntime::version() const
    {
        const std::string full = Py_GetVersion();
        return full.substr(0, full.find(' '));
    }
}
