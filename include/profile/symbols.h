// Where a profile's names and lines come from.
#pragma once

#include <profile/trace.h>

#include <cstdint>
#include <string>
#include <vector>

namespace profile {

struct Location {
    std::string function;
    std::string file;         // empty: not known
    std::uint32_t line = 0;   // 0: not known
    std::vector<std::string> twins;   // other functions with the same code, which the linker made one (/OPT:ICF): it may be any of them
};

// Of a source file, as the compiler wrote it into the PDB.
struct Checksum {
    enum class Kind : std::uint8_t { None = 0, Md5 = 1, Sha1 = 2, Sha256 = 3 };
    Kind kind = Kind::None;
    std::vector<std::uint8_t> bytes;
};

class Symbols {
public:
    virtual ~Symbols() = default;
    // The code at `offset` in the module: the function it was compiled into last, before it the calls that were inlined there,
    // innermost first. Empty when nothing is known.
    virtual std::vector<Location> at(const Module& module, std::uint64_t offset) = 0;
    // Of a Location::file of that module.
    virtual Checksum checksum(const Module& module, const std::string& file) = 0;
};

} // namespace profile
