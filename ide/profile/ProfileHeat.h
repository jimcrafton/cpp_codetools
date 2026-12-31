#pragma once

#include "ProfileCode.h"

#include <newui/textfolding.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

// A profile's heat in an editor's margin, without the editor (ProfileHeatController).
namespace codetools
{
    constexpr double kLeastHeat = 0.005;   // a part of the samples; less isn't shown

    // The marks of a file's lines and loops that have at least kLeastHeat of `samples`, in line order: by what a line costs with all it calls.
    std::vector<newui::HeatMark> heatMarks(const SourceCost& cost, std::size_t samples);
    // About the line (1-based), for a tooltip: its own numbers, and those of the loop that starts there. "" when it has none that are shown.
    std::string heatText(const SourceCost& cost, std::size_t samples, std::size_t line, const std::string& profile, std::uint64_t startedAt);

    // The files of a profile by path, however that is written: case, slashes, "..".
    class ProfileFiles
    {
    public:
        ProfileFiles() = default;
        explicit ProfileFiles(const profile::Profile& profile);
        std::vector<std::uint32_t> find(const std::string& path) const;   // in Profile::files; more than one: compiled from different versions

    private:
        static std::string keyOf(const std::string& path);

        std::map<std::string, std::vector<std::uint32_t>> files_;
    };
}
