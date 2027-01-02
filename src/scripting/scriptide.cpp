// codetools.open(), documents, commands, problems and output: the module's side of scripting/idehosts.h.

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/stl.h>

#include <limits>

namespace py = pybind11;

namespace scripting
{
    using detail::callHost;
    using detail::ideHosts;
    using detail::needHost;

    namespace
    {
        // A file by its path. Holds no tab: closed, reading or editing it opens it again.
        struct Document
        {
            std::string path;

            DocumentInfo info() const
            {
                const std::vector<DocumentInfo> open = callHost([]() { return needHost(ideHosts().documents).documents(); });
                const py::object normcase = py::module_::import("os.path").attr("normcase");
                const py::object wanted = normcase(path);
                for (const DocumentInfo& d : open)
                {
                    if (normcase(d.path).equal(wanted))
                    {
                        return d;
                    }
                }
                return {path};
            }
        };

        std::string readText(const Document& self, long long startLine, std::optional<long long> endLine)
        {
            return callHost([&]() { return needHost(ideHosts().documents).read(self.path, startLine, endLine, false).text; });
        }

        std::size_t applyEdit(const Document& self, const DocumentEdit& edit)
        {
            return callHost([&]() {
                const DocumentEditResult result = needHost(ideHosts().documents).edit(self.path, edit);
                detail::scriptEdited({self.path, result.before, result.after});
                return result.replacements;
            });
        }

        // How a data object prints: its class and what it is.
        std::string shown(const char* type, const std::string& what)
        {
            return std::string("<codetools.") + type + " " + what + ">";
        }

        void bindData(py::module_& module)
        {
            py::class_<CommandInfo>(module, "Command", "Something the IDE can do, under an id: what its menus and keys run.")
                .def_readonly("id", &CommandInfo::id)
                .def_readonly("enabled", &CommandInfo::enabled, "Whether it could run when commands() was called.")
                .def("__repr__", [](const CommandInfo& c) { return shown("Command", c.id); });
            py::class_<ProblemFix>(module, "Fix", "A replacement the tool suggests at the problem's place.")
                .def_readonly("old", &ProblemFix::replace)
                .def_readonly("new", &ProblemFix::with)
                .def_readonly("line", &ProblemFix::line, "Where, for Document.replace_range(); 0 when the tool didn't say.")
                .def_readonly("column", &ProblemFix::column)
                .def_readonly("end_line", &ProblemFix::endLine)
                .def_readonly("end_column", &ProblemFix::endColumn);
            py::class_<Problem>(module, "Problem", "An error or warning of the last build, or found in an open file as typed.")
                .def_readonly("severity", &Problem::severity, "error, warning or note")
                .def_readonly("file", &Problem::file, "Empty when the tool named none.")
                .def_readonly("line", &Problem::line, "0 when unknown.")
                .def_readonly("column", &Problem::column)
                .def_readonly("code", &Problem::code)
                .def_readonly("message", &Problem::message)
                .def_readonly("tool", &Problem::tool)
                .def_readonly("fixes", &Problem::fixes)
                .def("__repr__", [](const Problem& p) {
                    const std::string place = p.file.empty() ? std::string() : p.file + ":" + std::to_string(p.line) + ": ";
                    return shown("Problem", place + p.severity + " " + p.code + ": " + p.message);
                });
        }

        void bindDocument(py::module_& module)
        {
            py::class_<Document> document(module, "Document",
                                          "A file in the editor. Lines and columns are 1-based; columns count UTF-16 units. Edits are "
                                          "undoable and not saved until save().");
            document.def_property_readonly("path", [](const Document& self) { return self.path; })
                .def_property_readonly("dirty", [](const Document& self) { return self.info().dirty; }, "Whether it has unsaved edits.")
                .def_property_readonly("active", [](const Document& self) { return self.info().active; }, "Whether its tab is the selected one.")
                .def_property_readonly("text", [](const Document& self) { return readText(self, 1, std::nullopt); },
                                       "The whole text as the editor holds it, unsaved edits included, with \\n line ends.")
                .def("lines", &readText, py::arg("start") = 1, py::arg("end") = py::none(), "The text of lines start to end (default: the last).")
                .def("replace", [](const Document& self, const std::string& old, const std::string& text, bool all) {
                    DocumentEdit edit;
                    edit.newText = text;
                    edit.oldText = old;
                    edit.replaceAll = all;
                    return applyEdit(self, edit);
                }, py::arg("old"), py::arg("new"), py::arg("all") = false,
                     "Replaces old, which must occur exactly once unless all is true. Returns how many places changed.")
                .def("replace_range", [](const Document& self, long long line, long long column, long long endLine, long long endColumn, const std::string& text) {
                    DocumentEdit edit;
                    edit.newText = text;
                    edit.line = line;
                    edit.column = column;
                    edit.endLine = endLine;
                    edit.endColumn = endColumn;
                    applyEdit(self, edit);
                }, py::arg("line"), py::arg("column"), py::arg("end_line"), py::arg("end_column"), py::arg("new"),
                     "Replaces from line:column up to, not including, end_line:end_column. The same place twice inserts.")
                .def("save", [](Document& self) {
                    self.path = callHost([&]() { return needHost(ideHosts().documents).save(self.path); });
                }, "Saves it. It must be open.")
                .def("close", [](const Document& self, bool discard) {
                    callHost([&]() { needHost(ideHosts().documents).close(self.path, discard); });
                }, py::arg("discard") = false, "Closes its tab. Fails on unsaved edits unless discard is true.")
                .def("__repr__", [](const Document& self) { return shown("Document", self.path); });
            detail::guardClass(document);
        }
    }

    void setIdeHosts(const IdeHosts& all)
    {
        detail::ideHosts() = all;
    }

    namespace detail
    {
        IdeHosts& ideHosts()
        {
            static IdeHosts instance;
            return instance;
        }

        std::string pathArgument(const py::object& path)
        {
            return py::module_::import("os").attr("fspath")(path).cast<std::string>();
        }

        void scriptStarting(const std::string& code)
        {
            if (ideHosts().undo != nullptr)
            {
                ideHosts().undo->scriptStarting(code);
            }
        }

        void scriptEdited(const FileEdit& edit)
        {
            if (ideHosts().undo != nullptr)
            {
                ideHosts().undo->scriptEdited(edit);
            }
        }

        void bindIde(py::module_& module)
        {
            py::object& error = *new py::object(py::module_::import("builtins").attr("type")(
                "Error", py::make_tuple(py::handle(PyExc_RuntimeError)), py::dict(py::arg("__module__") = "codetools")));   // never destroyed
            module.attr("Error") = error;
            static PyObject* errorType = nullptr;
            errorType = error.ptr();
            py::register_exception_translator([](std::exception_ptr thrown) {
                try
                {
                    if (thrown)
                    {
                        std::rethrow_exception(thrown);
                    }
                }
                catch (const HostError& e)
                {
                    PyErr_SetString(errorType, e.what());
                }
            });

            bindData(module);
            bindDocument(module);
            defineGuarded(module, "open", [](const py::object& path, std::size_t line, std::size_t column) {
                const std::string file = pathArgument(path);
                return Document{callHost([&]() { return needHost(ideHosts().documents).open(file, line, column).path; })};
            }, py::arg("path"), py::arg("line") = 0, py::arg("column") = 1,
                "Opens a file (an absolute path) in a tab, or selects its tab, and moves the caret to line:column when line is given.");
            defineGuarded(module, "format", [](const py::object& path, const py::object& lines) {
                std::optional<std::pair<std::size_t, std::size_t>> range;
                if (py::isinstance<py::int_>(lines))
                {
                    range = { lines.cast<std::size_t>(), lines.cast<std::size_t>() };
                }
                else if (!lines.is_none())
                {
                    range = lines.cast<std::pair<std::size_t, std::size_t>>();
                }
                const std::string file = pathArgument(path);
                return callHost([&]() {
                    const DocumentFormat format = needHost(ideHosts().documents).format(file, range);
                    format.plan();
                    const DocumentEditResult result = format.apply();
                    if (result.replacements > 0)
                    {
                        detail::scriptEdited({file, result.before, result.after});
                    }
                    return result.replacements;
                });
            }, py::arg("path"), py::arg("lines") = py::none(),
                "Formats a file in its editor with clang-format, as one undoable edit: all of it, one line, or lines (first, last). Not saved. "
                "Returns how many places changed.");
            defineGuarded(module, "documents", []() {
                std::vector<Document> all;
                for (const DocumentInfo& d : callHost([]() { return needHost(ideHosts().documents).documents(); }))
                {
                    all.push_back({d.path});
                }
                return all;
            }, "The open documents.");
            defineGuarded(module, "active_document", []() -> std::optional<Document> {
                for (const DocumentInfo& d : callHost([]() { return needHost(ideHosts().documents).documents(); }))
                {
                    if (d.active)
                    {
                        return Document{d.path};
                    }
                }
                return std::nullopt;
            }, "The document whose tab is selected, or None.");
            defineGuarded(module, "commands", []() { return callHost([]() { return needHost(ideHosts().commands).commands(); }); }, "Every command of the IDE.");
            defineGuarded(module, "run_command", [](const std::string& id) { callHost([&]() { needHost(ideHosts().commands).runCommand(id); }); },
                          py::arg("id"), "Runs a command by id. One that opens a dialog returns when the dialog closes.");
            defineGuarded(module, "problems", [](bool notes) {
                return callHost([&]() { return needHost(ideHosts().problems).problems((std::numeric_limits<std::size_t>::max)(), notes); });
            }, py::arg("notes") = false, "The errors and warnings found in the open files as typed, then the last build's.");
            defineGuarded(module, "output", [](std::size_t maxChars) { return callHost([&]() { return needHost(ideHosts().output).output(maxChars); }); },
                          py::arg("max_chars") = 20000, "The end of the Output panel's text.");
            bindProject(module);
            bindUsage(module);
            bindEvents(module);
            bindDesigner(module);
            bindCreate(module);
            bindDebugger(module);
            bindProfile(module);
        }
    }
}
