#pragma once

#include <cstddef>
#include <string>

namespace codetools
{
    class ProgramUsageModel;

    // What Claude and Python get of the Performance panel (usage_report), as a JSON object: the latest numbers, the peaks, and the run in
    // `points` steps at most. Process ids are left out.
    std::string usageReport(const ProgramUsageModel& model, std::size_t points);
}
