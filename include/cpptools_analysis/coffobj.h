#pragma once

#include <cstddef>
#include <map>
#include <string>

namespace cpptools_analysis {

// The size in bytes of each code COMDAT section of a COFF object file, by the symbol the section defines
// (the MSVC-mangled name). MSVC gives every template instantiation and inline function its own COMDAT.
using CodeComdats = std::map<std::string, std::size_t>;

// Reads a regular or /bigobj COFF image held in memory. False when `image` is not one (an LTCG /GL object, say).
bool parseCodeComdats(const std::string& image, CodeComdats& out);

// As parseCodeComdats, from the file at `path`. False when it cannot be read or is not COFF.
bool readCodeComdats(const std::string& path, CodeComdats& out);

}  // namespace cpptools_analysis
