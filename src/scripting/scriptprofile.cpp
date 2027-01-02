// codetools.profile_*: the module's side of scripting::ProfileHost.

#include <scripting/idehosts.h>

#include "scriptmoduleinternal.h"

#include <pybind11/eval.h>
#include <pybind11/stl.h>

#include <optional>
#include <tuple>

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

def _profiled(id, timeout):
    end = None if timeout is None else _time.monotonic() + timeout
    while True:
        running, state, name, error, _ = _profile_state(id)
        if not running:
            if error:
                raise Error(error)
            return name
        if end is not None and _time.monotonic() >= end:
            raise Error("the profile isn't made yet: " + state)
        _time.sleep(0.05)

def profile_start(target="", anyway=False, wait=True, timeout=None):
    """profile_start(target: str = '', anyway: bool = False, wait: bool = True, timeout: float | None = None) -> str

    Builds a program of the open folder (default: the selected target) and records its CPU use until it ends, profile_stop() or
    the limit in the options. Returns the new profile's name, or '' without wait. Raises Error for a build that isn't optimized
    or has no symbols, unless anyway. Cancelling the script leaves the recording running."""
    id = _start_profiling(target, anyway)
    return _profiled(id, timeout) if wait else ""

def profile_stop(timeout=120):
    """profile_stop(timeout: float = 120) -> str

    Ends the recording that is being made; the program goes on running. Returns the name of its profile once that is made."""
    id = _profile_state(0)[4]
    _stop_profiling()
    return _profiled(id, timeout)

def profile_state():
    """profile_state() -> str

    How far the recording is that is being made: 'building', 'starting', 'recording' or 'finishing'; else what came
    of the last one, 'done' or 'failed', or ''."""
    return _profile_state(0)[1]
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
        defineGuarded(module, "_start_profiling", [](const std::string& target, bool anyway) {
            return callHost([&]() { return needHost(ideHosts().profiles).startProfiling({ target, anyway, false }); });
        });
        defineGuarded(module, "_stop_profiling", []() { callHost([]() { needHost(ideHosts().profiles).stopProfiling(); }); });
        defineGuarded(module, "_profile_state", [](unsigned long long id) {
            const ProfileRecording now = callHost([&]() { return needHost(ideHosts().profiles).profileRecording(id); });
            return std::make_tuple(now.running, now.state, now.profile, now.error, now.id);
        });
        py::exec(kProfiles, module.attr("__dict__"));
    }
}
