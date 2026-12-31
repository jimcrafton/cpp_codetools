#include "remote/cores.h"

#include "remote/cmakebackend.h"

#include <algorithm>
#include <cstdlib>

namespace remote {

namespace {

constexpr std::size_t kMaxList = 1u << 20;   // bytes

// $1: the project's folder there; $2: Windows' folder, or nothing. Writes "<size> <time> <p or -> <path>\0" for each. A file is a core dump by what is in it:
// the project may have a core.cpp. ELF, and its type, at byte 16, is 4 in either byte order.
constexpr const char* kScript = R"sh(
look() {
    [ -f "$1" ] && [ -r "$1" ] || return
    case "$1" in
    *.zst|*.lz4|*.xz) kind=p ;;
    *)  kind=-
        case "$(od -An -tx1 -N18 -- "$1" 2>/dev/null | tr -d ' \n')" in
        7f454c46????????????????????????0400|7f454c46????????????????????????0004) ;;
        *) return ;;
        esac ;;
    esac
    about=$(stat -L -c '%s %Y' -- "$1" 2>/dev/null) && printf '%s %s %s\0' "$about" $kind "$1"
}
all() {
    [ -d "$1" ] || return
    for file in "$1"/*; do look "$file"; done
}
if [ -d "$1" ]; then
    find "$1" -maxdepth 8 -type f \( -name core -o -name 'core.*' -o -name 'core-*' -o -name '*.core' \) -size +3k -exec sh -c "$3"'
for file; do look "$file"; done' sh {} +
fi
all /var/lib/apport/coredump
all /var/lib/systemd/coredump
pattern=$(cat /proc/sys/kernel/core_pattern 2>/dev/null)
case "$pattern" in
/*) folder=${pattern%/*}
    case "$folder" in
    ''|/var/lib/apport/coredump|/var/lib/systemd/coredump|*%*) ;;
    *) for file in "$folder"/*core*; do look "$file"; done ;;
    esac ;;
esac
if [ -n "$2" ] && command -v wslpath >/dev/null; then
    folder=$(wslpath -u "$2" 2>/dev/null) && all "$folder"
fi
exit 0
)sh";

// look() alone, for find's own shell.
std::string lookOnly() {
    const std::string script = kScript;
    return script.substr(0, script.find("all() {"));
}

bool endsWith(const std::string& text, const std::string& end) {
    return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
}

} // namespace

std::vector<HostCore> coresOn(const std::shared_ptr<Agent>& agent, const std::string& home, const std::string& folder, const std::string& windowsFolder, const std::atomic<bool>& cancel,
                              std::string& problem) {
    const HostOutput got = runOnHost(agent, {"sh", "-c", kScript, "sh", folder, windowsFolder, lookOnly()}, home, cancel, kMaxList);
    if (!got.ok()) {
        problem = !got.problem.empty() ? got.problem : got.err.empty() ? "looking for them failed" : got.err;
        return {};
    }
    std::vector<HostCore> out;
    for (std::size_t at = 0; at < got.out.size();) {
        const std::size_t end = std::min(got.out.find('\0', at), got.out.size());
        const std::string entry = got.out.substr(at, end - at);
        at = end + 1;
        const std::size_t first = entry.find(' ');
        const std::size_t second = first == std::string::npos ? first : entry.find(' ', first + 1);
        if (second == std::string::npos || entry.size() < second + 4 || entry[second + 2] != ' ' || entry[second + 3] != '/' || entry.find_first_of("\r\n") != std::string::npos) {
            continue;
        }
        HostCore core;
        core.size = std::strtoull(entry.c_str(), nullptr, 10);
        core.changed = std::strtoll(entry.c_str() + first + 1, nullptr, 10);
        core.packed = entry[second + 1] == 'p';
        core.path = entry.substr(second + 3);
        const bool known = std::any_of(out.begin(), out.end(), [&core](const HostCore& other) { return other.path == core.path; });
        if (!known) {
            out.push_back(std::move(core));
        }
    }
    std::stable_sort(out.begin(), out.end(), [](const HostCore& a, const HostCore& b) { return a.changed > b.changed; });
    if (out.size() > HostCore::kMost) {
        out.resize(HostCore::kMost);
    }
    return out;
}

std::string unpackCommand(const HostCore& core) {
    // systemd: core.<name>.<uid>.<boot>.<pid>.<time>.zst
    std::string rest = core.name();
    std::vector<std::string> last;   // the packing, the time, the pid
    while (last.size() < 3) {
        const std::size_t dot = rest.rfind('.');
        if (dot == std::string::npos) {
            return {};
        }
        last.push_back(rest.substr(dot + 1));
        rest.erase(dot);
    }
    const std::string& pid = last[2];
    if (!core.packed || pid.empty() || pid.find_first_not_of("0123456789") != std::string::npos || !(endsWith(core.path, ".zst") || endsWith(core.path, ".lz4") || endsWith(core.path, ".xz"))) {
        return {};
    }
    return "coredumpctl dump " + pid + " -o ~/core." + pid;
}

std::vector<std::string> leavingCores(const std::vector<std::string>& args) {
    // As much as the system allows; exec: the process stays the one that is waited for.
    std::vector<std::string> out = {"sh", "-c", "ulimit -S -c \"$(ulimit -H -c)\" 2>/dev/null; exec \"$@\"", "sh"};
    out.insert(out.end(), args.begin(), args.end());
    return out;
}

} // namespace remote
