// Names and lines from PDB files (library `profile_read`).
#pragma once

#include <profile/symbols.h>

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace profile {

// One open PDB. Read with DbgHelp: LLVM's reader gives the same functions and lines, but misses inlined functions in what MSVC
// compiled. DbgHelp is for one thread of a process at a time.
class PdbFile {
public:
    virtual ~PdbFile() = default;
    virtual PdbId id() const = 0;
    virtual std::vector<Location> at(std::uint32_t offset) = 0;   // as Symbols::at()
    virtual Checksum checksum(const std::string& file) = 0;
};

// Throws std::runtime_error when the file can't be read.
std::unique_ptr<PdbFile> openPdb(const std::filesystem::path& path);

// Finds each module's PDB: in `folders`, where the linker wrote it, then beside the module. Only the one of that very build is used.
// A recording is somebody's file: a path in it is only followed when it is on a local drive letter, never to a server.
class PdbSymbols : public Symbols {
public:
    explicit PdbSymbols(std::vector<std::filesystem::path> folders);

    std::vector<Location> at(const Module& module, std::uint64_t offset) override;
    Checksum checksum(const Module& module, const std::string& file) override;
    // PDBs that were there but didn't fit, or couldn't be read: one line each.
    const std::vector<std::string>& problems() const { return problems_; }

private:
    PdbFile* fileFor(const Module& module);
    std::unique_ptr<PdbFile> find(const Module& module);

    std::vector<std::filesystem::path> folders_;
    std::map<std::pair<std::array<std::uint8_t, 16>, std::string>, std::unique_ptr<PdbFile>> files_;   // null: none fits
    std::vector<std::string> problems_;
};

} // namespace profile
