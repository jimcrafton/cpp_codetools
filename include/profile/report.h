// The functions a profile spent its time in.
#pragma once

#include <profile/aggregate.h>

#include <vector>

namespace profile {

// aggregate()'s rows for the whole profile.
std::vector<FunctionRow> makeReport(const Profile& profile, const CallTree::Options& options);
inline std::vector<FunctionRow> makeReport(const Profile& profile, bool inlined = false) {
    CallTree::Options options;
    options.inlined = inlined;
    return makeReport(profile, options);
}

} // namespace profile
