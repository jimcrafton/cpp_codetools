#pragma once

#include <scripting/idehosts.h>

#include <pybind11/pybind11.h>

#include <string>
#include <utility>

// What the bindings of the `codetools` module share. Only for src/scripting and its tests.
namespace scripting::detail
{
    // Calls `function` on the main thread and returns what it returned, or raises what it raised; directly when already there
    // or when there is no ScriptMainThreadHost.
    pybind11::object callOnMain(const pybind11::object& function, const pybind11::args& args, const pybind11::kwargs& kwargs);

    // Replaces every method and property of a bound class with one that runs on the main thread. The constructor and the other
    // construction and pickling hooks stay: they touch nothing shared.
    void guardClass(const pybind11::object& cls);

    // A function of the module that runs on the main thread.
    pybind11::object guardedFunction(const pybind11::object& function);

    // Tells the IDE a run starts: its edits are one undo step. Main thread.
    void scriptStarting(const std::string& code);

    // The thread the run is on (0: none runs) and whether run_script started it.
    void setRun(unsigned long thread, bool fromMcp);

    // Tells the IDE the run changed a file. Main thread, inside callHost.
    void scriptEdited(const FileEdit& edit);

    // What the IDE's hosts offer (scriptide.cpp, scriptproject.cpp).
    void bindIde(pybind11::module_& module);
    void bindProject(pybind11::module_& module);
    void bindUsage(pybind11::module_& module);      // scriptusage.cpp; after bindProject, whose _json it uses
    void bindEvents(pybind11::module_& module);     // scriptevents.cpp
    void bindDesigner(pybind11::module_& module);   // scriptdesigner.cpp; after bindProject, whose _json and _tree it uses
    void bindCreate(pybind11::module_& module);     // scriptcreate.cpp
    void bindDebugger(pybind11::module_& module);   // scriptdebugger.cpp; the same
    void bindProfile(pybind11::module_& module);    // scriptprofile.cpp; the same
    // What the event's handlers are called with.
    pybind11::object eventValue(const ScriptEvent& event);

    // The IDE's hosts, for the bindings. Main thread only.
    IdeHosts& ideHosts();
    template <typename Host>
    Host& needHost(Host* host)
    {
        if (host == nullptr)
        {
            throw HostError("the IDE is not available");
        }
        return *host;
    }

    // Without the GIL: a command may open a dialog, whose loop runs until the user closes it.
    template <typename Call>
    auto callHost(const Call& call)
    {
        pybind11::gil_scoped_release release;
        return call();
    }

    std::string pathArgument(const pybind11::object& path);

    // module.name = function, run on the main thread.
    template <typename Function, typename... Extra>
    void defineGuarded(pybind11::module_& module, const char* name, Function&& function, const Extra&... extra)
    {
        module.attr(name) = guardedFunction(pybind11::cpp_function(std::forward<Function>(function), pybind11::name(name), extra...));
    }
}
