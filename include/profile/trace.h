// What a recording says about the CPU: samples with their stacks, and the processes, threads and modules they name.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace profile {

// Which build of a PDB a module needs.
struct PdbId {
    std::array<std::uint8_t, 16> guid{};
    std::uint32_t age = 0;
};

// A module while it was loaded in a process (process 0: the kernel's). Times are in the recording's own ticks.
struct Module {
    std::string path;      // as Windows gives it: \Device\HarddiskVolume3\..., \SystemRoot\...
    std::uint32_t pid = 0;
    std::uint64_t base = 0;
    std::uint64_t size = 0;
    std::uint64_t from = 0;
    std::uint64_t to = 0;
    bool hasPdb = false;   // `pdb` and `pdbPath` were in the recording
    PdbId pdb;
    std::string pdbPath;   // where the linker wrote it, or only a name

    std::string name() const;   // the path's last part
};

struct Sample {
    std::uint64_t time = 0;
    std::uint32_t pid = 0;
    std::uint32_t tid = 0;
    std::size_t firstFrame = 0;   // in Trace::frames, innermost first
    std::size_t frameCount = 0;   // 0: recorded without a stack
};

class Trace {
public:
    std::vector<Sample> samples;           // by time; without the idle ones
    std::vector<std::uint64_t> frames;     // addresses
    std::vector<Module> modules;           // by process, then base
    std::map<std::uint32_t, std::string> processes;   // the last program that had the id
    std::uint64_t sampleNs = 0;            // between two samples of a busy core; 0: the recording doesn't say
    std::uint64_t ticksPerSecond = 10000000;   // of the times
    std::uint64_t startedAt = 0;           // seconds since 1970, UTC; 0: not known
    std::uint64_t lostEvents = 0;
    std::uint64_t unknownThreads = 0;      // samples left out: no process is known for their thread
    std::uint64_t otherStacks = 0;         // stacks that belong to no sample

    static constexpr std::size_t kNone = ~std::size_t{0};
    // The index of the module that `address` was in, or kNone.
    std::size_t moduleAt(std::uint32_t pid, std::uint64_t address, std::uint64_t time) const;
    // The process with the most samples that have a stack: Visual Studio's collector records stacks for its target only. 0: none.
    std::uint32_t busiestProcess() const;
};

inline bool isKernelAddress(std::uint64_t address) { return (address >> 63) != 0; }

// Joins the events of a recording, which name each other only by time, thread and address. Events may come in any order between
// samples and stacks; the starts and ends of threads and modules come by time.
class TraceBuilder {
public:
    // `running`: it was there before (the list Windows writes of what already runs), not started now.
    void process(std::uint32_t pid, std::string name);
    void thread(std::uint64_t time, std::uint32_t tid, std::uint32_t pid, bool running);
    void threadEnded(std::uint64_t time, std::uint32_t tid);
    void module(std::uint64_t time, std::uint32_t pid, std::uint64_t base, std::uint64_t size, std::string path, bool running);
    void moduleUnloaded(std::uint64_t time, std::uint32_t pid, std::uint64_t base);
    void pdb(std::uint32_t pid, std::uint64_t base, std::uint64_t time, const PdbId& id, std::string path);
    void sample(std::uint64_t time, std::uint32_t tid, std::uint64_t address);
    // One stack, or its kernel or user half, of what happened at `eventTime`; innermost first. One stack can go in and out of the
    // kernel several times: Windows calls window procedures from there.
    void stack(std::uint64_t eventTime, std::uint32_t pid, std::uint32_t tid, const std::vector<std::uint64_t>& addresses);
    void sampleInterval(std::uint64_t ns) { sampleNs_ = ns; }
    void lostEvents(std::uint64_t count) { lost_ = count; }

    Trace finish();   // once

private:
    struct Life {
        std::uint32_t pid = 0;
        std::uint64_t from = 0;
        std::uint64_t to = 0;
    };
    struct Stack {
        std::uint32_t pid = 0;
        std::vector<std::uint64_t> frames;
    };
    struct Key {
        std::uint64_t time;
        std::uint32_t tid;
        bool operator==(const Key& other) const { return time == other.time && tid == other.tid; }
    };
    struct KeyHash {
        std::size_t operator()(const Key& key) const { return std::hash<std::uint64_t>()(key.time * 1000003u ^ key.tid); }
    };
    struct PdbSeen {
        std::uint32_t pid = 0;
        std::uint64_t base = 0;
        std::uint64_t time = 0;
        PdbId id;
        std::string path;
    };

    std::map<std::uint32_t, std::string> processes_;
    std::unordered_map<std::uint32_t, std::vector<Life>> threads_;
    std::map<std::pair<std::uint32_t, std::uint64_t>, std::vector<Module>> modules_;
    std::vector<PdbSeen> pdbs_;
    std::vector<Sample> samples_;
    std::unordered_map<Key, Stack, KeyHash> stacks_;
    std::uint64_t sampleNs_ = 0;
    std::uint64_t lost_ = 0;
};

} // namespace profile
