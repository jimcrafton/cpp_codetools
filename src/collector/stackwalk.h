// Reads another process's stacks from copies of them: RtlVirtualUnwind only reads the memory of the process that calls it, so each module's
// file is mapped here as data, and the registers that point into the stack are moved to the copy.
#pragma once

#include <profile/trace.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <shared_mutex>
#include <string>
#include <vector>

namespace profile {

// An .exe or .dll file, mapped as Windows lays it out but never run. Nothing in it is taken for granted: it may be damaged.
class ImageFile {
public:
    // `devicePath`: \Device\HarddiskVolume3\... Null when it can't be read.
    static std::unique_ptr<ImageFile> open(const std::wstring& devicePath);
    ~ImageFile();
    ImageFile(const ImageFile&) = delete;
    ImageFile& operator=(const ImageFile&) = delete;

    std::uint64_t size() const { return size_; }
    bool hasPdb() const { return hasPdb_; }
    const PdbId& pdb() const { return pdb_; }
    const std::string& pdbPath() const { return pdbPath_; }
    // Whether unwind data is there for the code at `offset`. Code that calls something has it.
    bool hasFunction(std::uint32_t offset) const;
    // One frame outwards. The stack's copy is at `copy`, `size` bytes of what was at `stack` in the process. False: it can't be done.
    bool unwind(CONTEXT& context, std::uint64_t base, const std::byte* copy, std::uint64_t stack, std::size_t size) const;

private:
    ImageFile() = default;
    void readPdb();

    const std::byte* view_ = nullptr;
    std::uint64_t size_ = 0;
    std::uint32_t functions_ = 0;       // where the table is, 0: there is none
    std::uint32_t functionCount_ = 0;
    std::uint32_t debug_ = 0;
    std::uint32_t debugCount_ = 0;
    bool hasPdb_ = false;
    PdbId pdb_;
    std::string pdbPath_;
};

// The modules of a process, found when an address in one is asked for: this works before Windows' loader has run in it. Any thread.
class LoadedModules {
public:
    struct Entry {
        Module module;
        std::unique_ptr<ImageFile> file;   // null: it couldn't be read
    };

    LoadedModules(HANDLE process, std::uint32_t pid) : process_(process), pid_(pid) {}

    // Null: the address is in no module. What it gives stays until this object goes, also once the module is unloaded.
    const Entry* at(std::uint64_t address);
    // Whether the address is in code that was made while the program runs.
    bool isMadeCode(std::uint64_t address) const;
    // Notices what was unloaded or replaced by `now`.
    void recheck(std::uint64_t now);
    // Changes when what at() says may have changed.
    std::uint64_t generation() const { return generation_.load(std::memory_order_acquire); }
    // For Trace::modules. Nothing else may be called any more.
    std::vector<Module> take();

private:
    const Entry* known(std::uint64_t address) const;

    HANDLE process_;
    std::uint32_t pid_;
    mutable std::shared_mutex mutex_;
    std::map<std::uint64_t, Entry*> loaded_;         // by base
    std::vector<std::unique_ptr<Entry>> entries_;    // those that were unloaded too
    std::map<std::uint64_t, std::uint64_t> freeFrom_;   // since when something else can be at a base
    std::atomic<std::uint64_t> generation_{0};
};

// For one thread at a time.
class StackWalker {
public:
    static constexpr std::size_t kMostFrames = 1024;

    explicit StackWalker(LoadedModules& modules) : modules_(modules) {}

    // `context` as the thread was stopped, and the copy of `size` bytes from its stack pointer on. Innermost first. False: the stack goes
    // on, but not in a way that can be read.
    bool walk(CONTEXT context, const std::byte* copy, std::size_t size, std::vector<std::uint64_t>& frames);

private:
    const LoadedModules::Entry* moduleAt(std::uint64_t address);
    bool isCaller(std::uint64_t address);   // code that can have called something
    bool step(CONTEXT& context, const std::byte* copy, std::uint64_t stack, std::size_t size);

    LoadedModules& modules_;
    const LoadedModules::Entry* last_ = nullptr;
    std::uint64_t generation_ = 0;
};

} // namespace profile
