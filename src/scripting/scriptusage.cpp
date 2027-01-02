// codetools.usage_report(): the module's side of scripting::UsageHost.

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/eval.h>

namespace py = pybind11;

namespace scripting::detail
{
    namespace
    {
        constexpr const char* kUsage = R"PY(
def usage_report(points=60):
    """usage_report(points: int = 60) -> dict

    CPU and memory of the program started last with F5 or Ctrl+F5, as the Performance panel shows them: 'state' is none, running,
    paused, ended or detached; 'latest' and 'peak'; and 'series', the run in at most points steps (500 at the most). Memory is in
    private bytes, CPU in cores in use, times in seconds since the start."""
    report = _json.loads(_usage_report(points))
    del report["ok"]
    return report
)PY";
    }

    void bindUsage(py::module_& module)
    {
        defineGuarded(module, "_usage_report", [](std::size_t points) { return callHost([&]() { return needHost(ideHosts().usage).usageReport(points); }); });
        py::exec(kUsage, module.attr("__dict__"));
    }
}
