// codetools.designer_*(): the design in a Designer tab, and class diagrams.

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/eval.h>
#include <pybind11/stl.h>

#include <limits>

namespace py = pybind11;

namespace scripting::detail
{
    namespace
    {
        constexpr const char* kFunctions = R"PY(
def designer_state(component="", all_properties=False, path=""):
    """designer_state(component: str = '', all_properties: bool = False, path: str = '') -> dict

    The design in a Designer tab: its components, their properties and the controller. component: only that one."""
    return _tree(_designer_state(component, all_properties, path))

def designer_classes(name="", path=""):
    """designer_classes(name: str = '', path: str = '') -> dict

    What the Toolbox can add and the layouts, or the properties and delegates of one class."""
    return _tree(_designer_classes(name, path))

def designer_edit(operations, description, path=""):
    """designer_edit(operations: list[dict], description: str, path: str = '') -> list[str]

    Changes the design, in the Designer and not saved: operations as the designer_edit MCP tool takes them, all or nothing.
    description names the step in the Designer's own undo. Returns the names of what was added."""
    return _designer_edit(_json.dumps(operations, ensure_ascii=False), description, path)

def edit_diagram(path, operations):
    """edit_diagram(path: str, operations: list[dict]) -> list[str]

    Changes a class diagram (.ctdiagram), not saved: operations as the diagram_edit MCP tool takes them, all or nothing.
    Returns the classes then on it."""
    return _edit_diagram(path, _json.dumps(operations, ensure_ascii=False))
)PY";
    }

    void bindDesigner(py::module_& module)
    {
        defineGuarded(module, "_designer_state", [](const std::string& component, bool allProperties, const py::object& path) {
            DesignQuery query;
            query.path = pathArgument(path);
            query.component = component;
            query.allProperties = allProperties;
            query.maxChars = (std::numeric_limits<std::size_t>::max)();   // the host's cap
            return callHost([&]() { return needHost(ideHosts().designer).designState(query); });
        });
        defineGuarded(module, "_designer_classes", [](const std::string& name, const py::object& path) {
            const std::string file = pathArgument(path);
            return callHost([&]() { return needHost(ideHosts().designer).designClasses(file, name); });
        });
        defineGuarded(module, "_designer_edit", [](const std::string& operations, const std::string& description, const py::object& path) {
            const std::string file = pathArgument(path);
            return callHost([&]() {
                const DesignEditResult done = needHost(ideHosts().designer).editDesign(file, operations, description, "Python");
                scriptEdited(done.edit);
                return done.added;
            });
        });
        defineGuarded(module, "designer_wire", [](const std::string& component, const std::string& delegate, const std::string& handler,
                                                  bool reuse, const py::object& path) {
            const DesignWiring wiring{pathArgument(path), component, delegate, handler, reuse};
            return callHost([&]() {
                const DesignWireResult done = needHost(ideHosts().designer).wireDesign(wiring);
                scriptEdited(done.header);
                scriptEdited(done.design);
                return done.handler;
            });
        }, py::arg("component"), py::arg("delegate"), py::arg("handler") = "", py::arg("reuse") = false, py::arg("path") = "",
            "Connects a component's delegate to a method of the design's controller, added to its header unless reuse is set. "
            "Returns the method's name.");
        defineGuarded(module, "designer_create_controller", [](const std::string& className, const std::string& header, const py::object& path) {
            const std::string file = pathArgument(path);
            return callHost([&]() {
                const DesignControllerResult done = needHost(ideHosts().designer).createDesignController(file, className, header);
                if (done.created)
                {
                    scriptEdited(done.header);
                }
                scriptEdited(done.design);
                return done.header.path;
            });
        }, py::arg("class_name"), py::arg("header") = "", py::arg("path") = "",
            "Gives the design a controller: writes the class's header beside the .newui, or takes one that defines it. Returns the header's path.");
        defineGuarded(module, "_edit_diagram", [](const py::object& path, const std::string& operations) {
            const std::string file = pathArgument(path);
            return callHost([&]() {
                const DiagramEditResult done = needHost(ideHosts().classes).editDiagram(file, operations);
                scriptEdited(done.edit);
                return done.classes;
            });
        });
        py::exec(kFunctions, module.attr("__dict__"));
    }
}
