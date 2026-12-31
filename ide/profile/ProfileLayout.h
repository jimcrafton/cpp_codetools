#pragma once

#include "ProfileModel.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

// Where the pictures of a profile put things, in pixels. No drawing here, so that tests can check it.
namespace codetools
{
    // Without the namespaces, classes and template arguments: "newui::text::PieceTree::at<int>" is "at"; an operator() keeps its class.
    std::string shortName(const std::string& name);

    // A box of the flame graph: a place in the call tree, as wide as its share of the time.
    struct FlameBox
    {
        std::uint32_t node = profile::Profile::kNone;   // in the call tree; kNone: all of them
        std::size_t row = 0;       // 0 is the top: everything
        double left = 0.0;
        double width = 0.0;
        std::size_t samples = 0;
        std::size_t merged = 0;    // not 0: that many calls of `node`, each too narrow to see
    };
    constexpr double kNarrowestBox = 0.5;
    // `zoom` and what called it are as wide as the picture; below it are its calls, hottest first. By row, then from the left. Empty when
    // `zoom` has no samples.
    std::vector<FlameBox> flameBoxes(const ProfileNumbers& numbers, std::uint32_t zoom, double width);

    // An end of a band between the picked function and one that called it, or that it called.
    struct BandNode
    {
        enum class Kind
        {
            Function,
            Rest,       // `others` functions with little time, together
            Itself      // the picked function's own time; for the callers: where nothing called it
        };
        Kind kind = Kind::Function;
        std::uint32_t function = profile::Profile::kNone;
        std::size_t others = 0;
        std::size_t samples = 0;
        double top = 0.0;          // of its box, which is high enough for its text
        double height = 0.0;
        double portTop = 0.0;      // of its part of the picked function's bar, which is in proportion
        double portHeight = 0.0;
    };
    // One side of the picture. `relations`: most samples first. `itself` 0: none.
    std::vector<BandNode> bandsOf(const std::vector<profile::Relation>& relations, std::size_t itself, double height, double boxHeight, double gap);

    // From one mark of a time axis to the next: 1, 2 or 5 of a power of ten, with at most `most` marks.
    std::uint64_t timeStep(std::uint64_t lengthNs, double most);
    // "250 ms", "1.25 s": as exact as `stepNs` asks for.
    std::string timeText(std::uint64_t ns, std::uint64_t stepNs);
}
