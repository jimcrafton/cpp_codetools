#include <scripting/scriptmodule.h>

#include "scriptmoduleinternal.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>

namespace py = pybind11;

namespace scripting
{
    namespace
    {
        struct Dispatch
        {
            std::mutex mutex;
            ScriptMainThreadHost* host = nullptr;
            ScriptProgress progress;
            std::thread::id mainThread;   // set once, before any script runs
            std::atomic<bool> aborting{false};
            std::size_t mainCalls = 0;   // the main thread's: script calls it is inside of
        };

        Dispatch& dispatch()
        {
            static Dispatch& instance = *new Dispatch();   // never destroyed: a script that would not stop may still use it
            return instance;
        }

        // One call a script thread hands to the main thread. The pointers belong to the waiting thread, which stays blocked
        // until the call finished or was abandoned before it started, so the main thread never sees them after that.
        struct MainCall
        {
            std::mutex mutex;
            std::condition_variable changed;
            bool started = false;
            bool finished = false;
            bool abandoned = false;
            bool failed = false;
            PyObject* function = nullptr;
            PyObject* args = nullptr;
            PyObject* kwargs = nullptr;
            // Only touched with the GIL held.
            py::object result;
            py::object error;
        };

        void runMainCall(MainCall& call)
        {
            {
                std::lock_guard<std::mutex> lock(call.mutex);
                if (call.abandoned)
                {
                    return;
                }
                call.started = true;
            }
            struct Inside
            {
                Inside() { ++dispatch().mainCalls; }
                ~Inside() { --dispatch().mainCalls; }
            };
            {
                const Inside inside;
                py::gil_scoped_acquire gil;
                try
                {
                    const py::object function = py::reinterpret_borrow<py::object>(call.function);
                    const py::args args = py::reinterpret_borrow<py::args>(call.args);
                    const py::kwargs kwargs = py::reinterpret_borrow<py::kwargs>(call.kwargs);
                    call.result = function(*args, **kwargs);
                }
                catch (py::error_already_set& e)
                {
                    call.failed = true;
                    call.error = e.value();
                }
            }
            std::lock_guard<std::mutex> lock(call.mutex);
            call.finished = true;
            call.changed.notify_all();
        }

        [[noreturn]] void raiseCancelled(const char* why)
        {
            PyErr_SetString(py::module_::import("codetools").attr("Cancelled").ptr(), why);
            throw py::error_already_set();
        }

        py::object guarded(const py::object& original)
        {
            if (original.is_none())
            {
                return original;
            }
            return py::cpp_function([original](const py::args& args, const py::kwargs& kwargs) { return detail::callOnMain(original, args, kwargs); });
        }
    }

    namespace detail
    {
        py::object callOnMain(const py::object& function, const py::args& args, const py::kwargs& kwargs)
        {
            Dispatch& state = dispatch();
            if (std::this_thread::get_id() == state.mainThread || !hasScriptMainThreadHost())
            {
                return function(*args, **kwargs);
            }

            const auto call = std::make_shared<MainCall>();
            call->function = function.ptr();
            call->args = args.ptr();
            call->kwargs = kwargs.ptr();
            {
                py::gil_scoped_release release;
                const bool posted = postToScriptMainThread([call]() { runMainCall(*call); });
                std::unique_lock<std::mutex> lock(call->mutex);
                call->abandoned = !posted;
                while (!call->finished && !call->abandoned)
                {
                    call->changed.wait_for(lock, std::chrono::milliseconds(20));
                    if (!call->finished && !call->started && state.aborting.load())
                    {
                        call->abandoned = true;
                    }
                }
            }
            if (call->abandoned)
            {
                raiseCancelled("the window is closing");
            }
            if (call->failed)
            {
                const py::object error = std::move(call->error);
                PyErr_SetObject(reinterpret_cast<PyObject*>(Py_TYPE(error.ptr())), error.ptr());
                throw py::error_already_set();
            }
            return std::move(call->result);
        }

        py::object guardedFunction(const py::object& function)
        {
            py::options options;
            options.disable_function_signatures();   // the function's own is in its doc
            const std::string name = function.attr("__name__").cast<std::string>();
            const std::string doc = function.attr("__doc__").cast<std::string>();
            return py::cpp_function([function](const py::args& args, const py::kwargs& kwargs) { return callOnMain(function, args, kwargs); },
                                    py::name(name.c_str()), py::doc(doc.c_str()));
        }

        void guardClass(const py::object& cls)
        {
            py::options options;
            options.disable_function_signatures();   // the method's own is in its doc
            const py::module_ builtins = py::module_::import("builtins");
            const py::object propertyType = builtins.attr("property");
            const py::list members = builtins.attr("list")(cls.attr("__dict__").attr("items")());
            for (const py::handle item : members)
            {
                const py::tuple pair = py::reinterpret_borrow<py::tuple>(item);
                const std::string name = pair[0].cast<std::string>();
                const py::object value = py::reinterpret_borrow<py::object>(pair[1]);
                if (name == "__init__" || name == "__new__" || name == "__del__" || name == "__getstate__" || name == "__setstate__")
                {
                    continue;
                }
                if (py::isinstance(value, propertyType))
                {
                    cls.attr(name.c_str()) = propertyType(guarded(value.attr("fget")), guarded(value.attr("fset")), guarded(value.attr("fdel")),
                                                          value.attr("__doc__"));
                }
                else if (std::string(py::str(py::type::of(value).attr("__name__"))) == "instancemethod")
                {
                    const std::string doc = value.attr("__doc__").is_none() ? std::string() : value.attr("__doc__").cast<std::string>();
                    cls.attr(name.c_str()) = py::cpp_function(
                        [value](const py::args& args, const py::kwargs& kwargs) { return callOnMain(value, args, kwargs); },
                        py::name(name.c_str()), py::is_method(cls), py::doc(doc.c_str()));
                }
            }
        }
    }

    void setScriptMainThreadHost(ScriptMainThreadHost* host)
    {
        std::lock_guard<std::mutex> lock(dispatch().mutex);
        dispatch().host = host;
    }

    void clearScriptMainThreadHost(const ScriptMainThreadHost* host)
    {
        std::lock_guard<std::mutex> lock(dispatch().mutex);
        if (dispatch().host == host)
        {
            dispatch().host = nullptr;
        }
    }

    bool hasScriptMainThreadHost()
    {
        std::lock_guard<std::mutex> lock(dispatch().mutex);
        return dispatch().host != nullptr;
    }

    bool postToScriptMainThread(std::function<void()> task)
    {
        // Under the lock: the host cannot be cleared, and then freed, while it is being used here.
        std::lock_guard<std::mutex> lock(dispatch().mutex);
        if (dispatch().host == nullptr)
        {
            return false;
        }
        dispatch().host->postToMainThread(std::move(task));
        return true;
    }

    void setScriptDispatchAborting(bool aborting)
    {
        dispatch().aborting = aborting;
    }

    bool scriptCallRunning()
    {
        return dispatch().mainCalls > 0;
    }

    ScriptProgress scriptProgress()
    {
        std::lock_guard<std::mutex> lock(dispatch().mutex);
        return dispatch().progress;
    }

    void resetScriptProgress()
    {
        std::lock_guard<std::mutex> lock(dispatch().mutex);
        dispatch().progress = ScriptProgress();
    }

    void registerCodetoolsModule()
    {
        dispatch().mainThread = std::this_thread::get_id();
        py::module_ module = py::module_::import("types").attr("ModuleType")("codetools");
        py::module_::import("sys").attr("modules")["codetools"] = module;
        // A BaseException, like KeyboardInterrupt, so a script's `except Exception` does not swallow a cancel.
        module.attr("Cancelled") = py::module_::import("builtins").attr("type")(
            "Cancelled", py::make_tuple(py::handle(PyExc_BaseException)), py::dict());
        module.def("progress", [](float fraction, const std::string& message) {
            std::lock_guard<std::mutex> lock(dispatch().mutex);
            dispatch().progress.fraction = fraction;
            dispatch().progress.message = message;
        }, py::arg("fraction"), py::arg("message") = "",
           "Reports how far the script is (0..1, or negative for unknown) and what it is doing; the console shows it while the script runs.");
        detail::bindIde(module);
    }
}
