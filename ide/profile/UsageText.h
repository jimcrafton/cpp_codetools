#pragma once

#include <chrono>
#include <cstdint>
#include <string>

namespace codetools
{
    // Numbers as the Performance panel shows them.
    std::string coresText(double cores);              // "1.8"
    std::string bytesText(std::uint64_t bytes);       // "9.8 MB", "153 MB", "1.2 GB"
    std::string durationText(std::chrono::seconds time);   // "12 s", "3 min 20 s", "1 h 5 min"

    // The top of an axis for values up to `value`: 1, 1.5, 2, 3, 4, 6, 8, ... times `smallest`, with a little room above.
    double axisTop(double value, double smallest);
    // The time between two marks of an axis with room for `most` of them over `range`: 1, 2, 5, 10, 15, 30 s, 1 min, ...
    std::chrono::seconds axisStep(std::chrono::duration<double> range, double most);
}
