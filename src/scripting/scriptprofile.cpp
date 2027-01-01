// codetools.profile_list() and profile_report(): the module's side of scripting::ProfileHost.

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/eval.h>
#include <pybind11/stl.h>

#include <optional>

namespace py = pybind11;

namespace scripting::detail
{
    namespace
    {
        constexpr const char* kProfiles = R"PY(
def _profile_answer_of(id, timeout):
    end = _time.monotonic() + timeout
    while not _profile_ready(id):
        if _time.monotonic() >= end:
            raise Error("the profile is still being counted")
        _time.sleep(0.02)
    tree = _json.loads(_profile_answer(id))
    if not tree.pop("ok", False):
        raise Error(tree.get("error", "the profile can't be read"))
    return tree

def profile_list(timeout=120):
    """profile_list(timeout: float = 120) -> list[dict]

    The CPU profiles kept for the open folder, newest first: name, program, recorded, seconds, samples, preset, commit and,
    when there is something to be careful about, note."""
    return _profile_answer_of(_start_profile_list(), timeout)["profiles"]

def profile_report(profile="", function="", start=None, end=None, system=False, rows=20, timeout=120):
    """profile_report(profile: str = '', function: str = '', start: float | None = None, end: float | None = None, system: bool = False, rows: int = 20, timeout: float = 120) -> dict

    Where the time went in a kept profile (default: the newest) or a .ctprofile in the open folder: the hottest 'functions',
    'files' and 'loops', or of one function its 'callers', 'calls', 'lines' and 'loops'. 'self' and 'total' are percentages.
    start and end: a part of the recording, in seconds. rows: of each list, 200 at the most."""
    return _profile_answer_of(_start_profile_report(str(profile), function, start, end, system, rows), timeout)
)PY";
    }

    void bindProfile(py::module_& module)
    {
        defineGuarded(module, "_start_profile_list", []() { return callHost([]() { return needHost(ideHosts().profiles).startProfileQuery({}); }); });
        defineGuarded(module, "_start_profile_report", [](const std::string& profile, const std::string& function, std::optional<double> from, std::optional<double> to,
                                                          bool system, std::size_t rows) {
            ProfileQuery query;
            query.kind = ProfileQuery::Kind::Report;
            query.profile = profile;
            query.function = function;
            query.fromSeconds = from;
            query.toSeconds = to;
            query.system = system;
            query.rows = rows;
            return callHost([&]() { return needHost(ideHosts().profiles).startProfileQuery(query); });
        });
        defineGuarded(module, "_profile_ready", [](unsigned long long id) { return callHost([&]() { return needHost(ideHosts().profiles).profileReady(id); }); });
        defineGuarded(module, "_profile_answer", [](unsigned long long id) { return callHost([&]() { return needHost(ideHosts().profiles).profileAnswer(id); }); });
        py::exec(kProfiles, module.attr("__dict__"));
    }
}
