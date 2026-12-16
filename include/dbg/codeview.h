// The PDB path an exe/DLL records in its CodeView (RSDS) debug entry. The session reads it from the target's memory
// itself, so that dbgeng never follows it (SYMOPT_IGNORE_CVREC) and only local folders are added (docs/ide-mcp-security.md §2).
#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace dbg {

// Reads `size` bytes at `rva` (an offset from the image base, as mapped). False if they can't be read.
using ImageReader = std::function<bool(uint64_t rva, void* out, uint32_t size)>;

// PE headers -> debug directory -> CODEVIEW entry -> RSDS path (UTF-8). Empty when there is none or it can't be read.
std::string recordedPdbPath(const ImageReader& read);

} // namespace dbg
