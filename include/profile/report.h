// The functions a recording spent its time in.
#pragma once

#include <profile/trace.h>

#include <cstddef>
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

// Where names and lines come from.
class Symbols {
public:
    virtual ~Symbols() = default;
    // The code at `offset` in the module: the function it was compiled into last, before it the calls that were inlined there,
    // innermost first. Empty when nothing is known.
    virtual std::vector<Location> at(const Module& module, std::uint64_t offset) = 0;
};

struct ReportOptions {
    std::uint32_t pid = 0;    // 0: Trace::busiestProcess()
    bool inlined = false;     // inlined functions get rows of their own
};

struct FunctionRow {
    std::string module;
    std::string function;     // empty: no name known; one row for all of a module
    std::vector<std::string> twins;   // as Location::twins
    std::string file;         // of its hottest line
    std::uint32_t line = 0;   // the line with most of `own`, or 0
    std::size_t own = 0;      // samples in it
    std::size_t total = 0;    // samples in it or in something it called; once per sample, recursion or not
};

struct Report {
    std::uint32_t pid = 0;
    std::string process;
    std::size_t samples = 0;         // what the rows are a part of
    std::size_t withoutStack = 0;    // left out of `samples`
    std::uint64_t sampleNs = 0;
    std::vector<FunctionRow> rows;   // by own, then total
};

Report makeReport(const Trace& trace, Symbols& symbols, const ReportOptions& options = {});

} // namespace profile
