#include "build/processtree.h"

#include "text.h"

#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <utility>

namespace build {

namespace {

using Clock = std::chrono::steady_clock;

std::uint64_t ticksOf(const FILETIME& time) {
    return (static_cast<std::uint64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

struct Times {
    std::uint64_t created = 0;
    std::chrono::nanoseconds cpu{0};
};

std::optional<Times> timesOf(HANDLE process) {
    FILETIME created{};
    FILETIME ended{};
    FILETIME kernel{};
    FILETIME user{};
    if (!::GetProcessTimes(process, &created, &ended, &kernel, &user)) {
        return std::nullopt;
    }
    return Times{ticksOf(created), std::chrono::nanoseconds((ticksOf(kernel) + ticksOf(user)) * 100)};
}

std::uint64_t now() {
    FILETIME time{};
    ::GetSystemTimePreciseAsFileTime(&time);
    return ticksOf(time);
}

bool hasEnded(HANDLE process) {
    return ::WaitForSingleObject(process, 0) != WAIT_TIMEOUT;
}

struct Listed {
    unsigned long pid = 0;
    unsigned long parent = 0;
    std::size_t threads = 0;
};

// Every process of this computer.
std::vector<Listed> listed() {
    std::vector<Listed> all;
    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return all;
    }
    const ProcessHandle closing(snapshot);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    for (BOOL more = ::Process32FirstW(snapshot, &entry); more; more = ::Process32NextW(snapshot, &entry)) {
        all.push_back({entry.th32ProcessID, entry.th32ParentProcessID, entry.cntThreads});
    }
    return all;
}

} // namespace

void ProcessHandleCloser::operator()(void* handle) const {
    ::CloseHandle(handle);
}

std::optional<ProcessTree::Member> ProcessTree::open(unsigned long pid) {
    Member member;
    member.pid = pid;
    member.process.reset(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid));
    const std::optional<Times> times = member.process ? timesOf(member.process.get()) : std::nullopt;
    if (!times) {
        return std::nullopt;
    }
    member.created = times->created;
    std::wstring path(32768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    if (::QueryFullProcessImageNameW(member.process.get(), 0, path.data(), &length)) {
        path.resize(length);
        member.name = text::narrow(path.substr(path.find_last_of(L'\\') + 1));
    }
    return member;
}

ProcessTree::ProcessTree(unsigned long pid) {
    if (std::optional<Member> program = pid != 0 ? open(pid) : std::nullopt) {
        name_ = program->name;
        members_.push_back(std::move(*program));
        look();
        for (Member& member : members_) {
            member.before = std::chrono::nanoseconds(0);   // the first reading is only what the next are compared with
        }
    }
    read_ = Clock::now();
}

bool ProcessTree::running() const {
    return !members_.empty() && !members_.front().ended && !hasEnded(members_.front().process.get());
}

void ProcessTree::look() {
    looked_ = Clock::now();
    // Those that have ended by now have all their children in the list that is made next.
    std::vector<unsigned long> over;
    for (const Member& member : members_) {
        if (hasEnded(member.process.get())) {
            over.push_back(member.pid);
        }
    }
    const std::vector<Listed> all = listed();
    const std::uint64_t listedAt = now();
    for (std::size_t i = 0; i < members_.size(); ++i) {   // it grows: children of children
        const unsigned long parent = members_[i].pid;
        const std::uint64_t parentCreated = members_[i].created;
        for (const Listed& process : all) {
            const auto isIt = [&process](const Member& member) { return member.pid == process.pid; };
            if (process.parent != parent || process.pid == 0 || members_.size() >= kMostProcesses || std::any_of(members_.begin(), members_.end(), isIt)) {
                continue;
            }
            std::optional<Member> child = open(process.pid);
            // Older than its parent: that pid was another's then. Newer than the list: this pid is another's now.
            if (!child || child->created < parentCreated || child->created > listedAt) {
                continue;
            }
            // Only its part since the last reading counts as used since then, as if it had been busy evenly.
            const double age = static_cast<double>(listedAt - child->created) / 1e7;
            const double since = std::chrono::duration<double>(looked_ - read_).count();
            const std::optional<Times> times = timesOf(child->process.get());
            if (times && age > since) {
                child->before = std::chrono::duration_cast<std::chrono::nanoseconds>(times->cpu * ((age - since) / age));
            }
            members_.push_back(std::move(*child));
        }
    }
    const auto gone = [&](const Member& member) {
        if (std::find(over.begin(), over.end(), member.pid) == over.end()) {
            return false;
        }
        const std::optional<Times> times = timesOf(member.process.get());
        ended_ += times ? times->cpu - member.before : std::chrono::nanoseconds(0);
        return true;
    };
    // The program stays, for running().
    for (std::size_t i = members_.size(); i-- > 1;) {
        if (gone(members_[i])) {
            members_.erase(members_.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }
}

std::optional<ProcessUsage> ProcessTree::usage() {
    if (members_.empty()) {
        return std::nullopt;
    }
    if (Clock::now() - looked_ >= lookAfter_) {
        look();
        lookAfter_ = 2 * lookAfter_ < kLookInterval ? 2 * lookAfter_ : kLookInterval;
    }
    ProcessUsage usage;
    usage.cpuTime = ended_;
    for (Member& member : members_) {
        member.ended = member.ended || hasEnded(member.process.get());
        PROCESS_MEMORY_COUNTERS_EX memory{};
        const bool read = !member.ended && ::GetProcessMemoryInfo(member.process.get(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory));
        const std::optional<Times> times = timesOf(member.process.get());
        if (!times) {
            continue;
        }
        const std::chrono::nanoseconds cpu = times->cpu - member.before;
        usage.cpuTime += cpu;
        if (read) {
            ProcessUsage::Entry entry;
            entry.pid = member.pid;
            entry.creationTime = member.created;
            entry.name = member.name;
            entry.cpuTime = cpu;
            entry.privateBytes = memory.PrivateUsage;
            entry.workingSet = memory.WorkingSetSize;
            usage.privateBytes += entry.privateBytes;
            usage.workingSet += entry.workingSet;
            usage.processes.push_back(std::move(entry));
        }
    }
    read_ = Clock::now();
    return usage.processes.empty() ? std::nullopt : std::optional<ProcessUsage>(std::move(usage));
}

ProcessCounts ProcessCounter::count(const ProcessUsage& usage) {
    const Clock::time_point at = Clock::now();
    if (threads_.empty() || at - looked_ >= ProcessTree::kLookInterval) {
        looked_ = at;
        threads_.clear();
        for (const Listed& process : listed()) {
            threads_[process.pid] = process.threads;
        }
    }
    ProcessCounts counts;
    for (const ProcessUsage::Entry& entry : usage.processes) {
        const ProcessHandle process(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.pid));
        const std::optional<Times> times = process ? timesOf(process.get()) : std::nullopt;
        if (!times || times->created != entry.creationTime) {
            continue;   // it has ended, and its pid may be another's
        }
        DWORD handles = 0;
        ::GetProcessHandleCount(process.get(), &handles);
        counts.handles += handles;
        counts.gdiObjects += ::GetGuiResources(process.get(), GR_GDIOBJECTS);
        counts.userObjects += ::GetGuiResources(process.get(), GR_USEROBJECTS);
        const auto threads = threads_.find(entry.pid);
        counts.threads += threads != threads_.end() ? threads->second : 1;   // started since
    }
    return counts;
}

} // namespace build
