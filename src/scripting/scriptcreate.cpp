// codetools.new_file(), add_target() and new_project(): the module's side of scripting::CreateHost.

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/stl.h>

#include <atomic>
#include <map>
#include <optional>

namespace py = pybind11;

namespace scripting::detail
{
    namespace
    {
        // Kept here, not in the module, where a script could change it.
        std::atomic<unsigned long> runThread{0};
        std::atomic<bool> runIsMcp{false};

        std::vector<std::string> paths(const CreateResult& result, bool created)
        {
            std::vector<std::string> out;
            for (const FileEdit& file : result.files)
            {
                if (file.created == created)
                {
                    out.push_back(file.path);
                }
            }
            return out;
        }

        void bindCreateData(py::module_& module)
        {
            py::class_<CreateResult>(module, "CreateResult", "What new_file(), add_target() or new_project() made, or would make.")
                .def_readonly("applied", &CreateResult::applied, "False for a dry run, and for a question answered with no.")
                .def_property_readonly("created", [](const CreateResult& r) { return paths(r, true); }, "The new files.")
                .def_property_readonly("changed", [](const CreateResult& r) { return paths(r, false); }, "The project's files it edited.")
                .def_readonly("target", &CreateResult::target, "The target that was added, or that has the new file; empty for none.")
                .def_readonly("folder", &CreateResult::folder, "The new project's.")
                .def_readonly("question", &CreateResult::question, "What answer=True says yes to; empty for nothing.")
                .def_readonly("configuring", &CreateResult::configuring, "CMake was started: wait_for_build() waits for it.")
                .def_readonly("note", &CreateResult::note, "What was not done, and why.")
                .def("__repr__", [](const CreateResult& r) {
                    return "<codetools.CreateResult " + (r.applied ? r.summary : std::string("not applied")) + ">";
                });
            py::class_<ProjectTemplateInfo>(module, "ProjectTemplate", "What new_project() can make.")
                .def_readonly("id", &ProjectTemplateInfo::id)
                .def_readonly("name", &ProjectTemplateInfo::name)
                .def_readonly("description", &ProjectTemplateInfo::description)
                .def_property_readonly("options", [](const ProjectTemplateInfo& t) {
                    std::map<std::string, std::string> all;
                    for (const ProjectTemplateOption& option : t.options)
                    {
                        all[option.id] = option.label;
                    }
                    return all;
                }, "Each option's id and what it does.")
                .def_property_readonly("fields", [](const ProjectTemplateInfo& t) {
                    std::map<std::string, std::string> all;
                    for (const ProjectTemplateField& field : t.fields)
                    {
                        all[field.id] = field.value;
                    }
                    return all;
                }, "Each field's id and its default, a folder.")
                .def("__repr__", [](const ProjectTemplateInfo& t) { return "<codetools.ProjectTemplate " + t.id + ">"; });
        }

        CreateResult made(CreateResult result)
        {
            if (result.applied)
            {
                for (const FileEdit& file : result.files)
                {
                    scriptEdited(file);
                }
            }
            return result;
        }

        std::vector<std::string> pathArguments(const py::iterable& items)
        {
            std::vector<std::string> out;
            for (const py::handle item : items)
            {
                out.push_back(pathArgument(py::reinterpret_borrow<py::object>(item)));
            }
            return out;
        }

        // On the script's own thread: a new project takes over the window, which one Allow for run_script does not cover.
        void checkMayMakeProject()
        {
            if (PyThread_get_thread_ident() != runThread.load())
            {
                throw HostError("codetools.new_project() works on the script's own thread only, while the script runs");
            }
            if (runIsMcp.load())
            {
                throw HostError("a script run by run_script can't make a project, which opens in this window and is configured: run it yourself");
            }
        }
    }

    void setRun(unsigned long thread, bool fromMcp)
    {
        runThread = thread;
        runIsMcp = fromMcp;
    }

    void bindCreate(py::module_& module)
    {
        bindCreateData(module);
        defineGuarded(module, "new_file", [](const py::object& path, const std::string& kind, const std::string& target, bool dryRun) {
            const NewFileSpec spec{pathArgument(path), kind, target};
            return callHost([&]() { return made(needHost(ideHosts().create).newFile(spec, dryRun)); });
        }, py::arg("path"), py::arg("kind") = "", py::arg("add_to_target") = "", py::arg("dry_run") = false,
            "Creates a file with its kind's starting text and opens it; never overwrites. path: absolute, or below the open folder.\n\n"
            "kind: pair (.h and .cpp), header, source, newui, json5, markdown or plain; by default what the extension says.\n"
            "add_to_target: the CMake target that gets the .cpp, or 'auto' for the one with most files in that folder, if any. A\n"
            "changed target is configured: wait_for_build() waits for it.");
        defineGuarded(module, "add_target", [](const std::string& kind, const std::string& name, const py::object& folder, const py::iterable& sources,
                                               const std::vector<std::string>& links, bool dryRun, std::optional<bool> answer) {
            const NewTargetSpec spec{kind, name, pathArgument(folder), pathArguments(sources), links};
            return callHost([&]() {
                CreateResult result = needHost(ideHosts().create).addTarget(spec, dryRun, answer.value_or(false));
                if (!dryRun && !result.applied && !answer)
                {
                    throw HostError(result.question + " (add_target(..., answer=True) says yes)");
                }
                return made(std::move(result));
            });
        }, py::arg("kind"), py::arg("name"), py::arg("folder") = "", py::arg("sources") = py::list(), py::arg("links") = py::list(),
            py::arg("dry_run") = false, py::arg("answer") = py::none(),
            "Adds a target to the open project, as the Products view's + does, all or nothing.\n\n"
            "kind: executable, static, shared or googletest with CMake; exe, windows, uefi, lib, dll or bobdll with bob.\n"
            "folder: where, by default beside the project's others of that kind: a CMake target's own folder is made in it.\n"
            "sources (CMake): instead of the starter files; a path below the target's folder is a new file, an absolute one in the\n"
            "project may exist. links: CMake targets and libraries, or bob modules.\n"
            "answer: to the question a plan may have (a download); without one it raises codetools.Error with the question.\n"
            "A CMake project is configured then: wait_for_build() waits for it.");
        defineGuarded(module, "templates", []() { return callHost([]() { return needHost(ideHosts().create).templates(); }); },
                      "What new_project() can make: the shipped templates and your own.");

        const py::object make = guardedFunction(py::cpp_function([](const NewProjectSpec& spec) {
            return callHost([&]() {
                CreateResult result = needHost(ideHosts().create).newProject(spec, false);
                if (!result.applied)
                {
                    throw HostError(result.note);
                }
                return result;
            });
        }));
        py::class_<NewProjectSpec>(module, "_NewProjectSpec");
        module.attr("new_project") = py::cpp_function(
            [make](const std::string& name, const std::string& project, const py::object& folder, const std::map<std::string, bool>& options,
                   const py::dict& fields, bool open, bool configure) {
                checkMayMakeProject();
                NewProjectSpec spec;
                spec.projectTemplate = name;
                spec.name = project;
                spec.folder = pathArgument(folder);
                spec.options.assign(options.begin(), options.end());
                for (const auto& [id, value] : fields)
                {
                    spec.fields.push_back({py::cast<std::string>(id), pathArgument(py::reinterpret_borrow<py::object>(value))});
                }
                spec.open = open;
                spec.configure = configure;
                return make(spec).cast<CreateResult>();
            },
            py::name("new_project"), py::arg("template"), py::arg("name"), py::arg("folder"), py::arg("options") = py::dict(),
            py::arg("fields") = py::dict(), py::arg("open") = true, py::arg("configure") = true,
            "Makes a project from a template (its id or name) in a new folder inside `folder`, opens it in this window and configures it.\n\n"
            "options: id to True or False; fields: id to a folder, '' for none. templates() lists them. Not from a script that\n"
            "run_script runs, and only on the script's own thread.");
    }
}
