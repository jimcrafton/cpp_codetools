// The functions a profile spent its time in.
#pragma once

#include <profile/profile.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace profile {

struct FunctionRow {
    std::uint32_t function = 0;   // in Profile::functions
    std::uint32_t file = Profile::kNone;   // of its hottest line, in Profile::files
    std::uint32_t line = 0;       // the line with most of `own`, or 0
    std::size_t own = 0;          // samples in it
    std::size_t total = 0;        // samples in it or in something it called; once per sample, recursion or not
};

// Every function that has samples, by own, then total. `inlined`: inlined functions get rows of their own; else their time is that of
// the function they were compiled into.
std::vector<FunctionRow> makeReport(const Profile& profile, bool inlined = false);

} // namespace profile
