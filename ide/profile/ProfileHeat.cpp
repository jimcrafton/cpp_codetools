#include "ProfileHeat.h"

#include "ProfileModel.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <tuple>

namespace codetools
{
    namespace
    {
        double partOf(std::size_t samples, std::size_t all)
        {
            return all == 0 ? 0.0 : static_cast<double>(samples) / static_cast<double>(all);
        }

        std::string percent(double part, bool exact)
        {
            char text[16];
            std::snprintf(text, sizeof(text), exact || part < 0.0995 ? "%.1f%%" : "%.0f%%", part * 100.0);
            return text;
        }

        // By the square root: a tenth of the time should be seen at once, and all of it isn't ten times as interesting.
        newui::HeatMark markOf(std::size_t line, std::size_t count, double part)
        {
            newui::HeatMark mark;
            mark.line = line - 1;
            mark.count = count;
            mark.heat = static_cast<float>(std::sqrt(part));
            mark.label = percent(part, false);
            return mark;
        }

        std::string numbers(const profile::GroupSamples& samples, std::size_t all)
        {
            return percent(partOf(samples.total, all), true) + " of the CPU time (" + std::to_string(samples.total) + (samples.total == 1 ? " sample" : " samples") +
                   "), " + percent(partOf(samples.own, all), true) + " without what it calls";
        }
    }

    std::vector<newui::HeatMark> heatMarks(const SourceCost& cost, std::size_t samples)
    {
        std::vector<newui::HeatMark> marks;
        for (const SourceCost::Loop& loop : cost.loops)
        {
            const double part = partOf(loop.samples.total, samples);
            if (part >= kLeastHeat && loop.extent.endLine > loop.extent.line)
            {
                marks.push_back(markOf(loop.extent.line, loop.extent.endLine - loop.extent.line + 1, part));
            }
        }
        for (const SourceCost::Line& line : cost.lines)
        {
            const double part = partOf(line.samples.total, samples);
            if (part >= kLeastHeat)
            {
                marks.push_back(markOf(line.line, 1, part));
            }
        }
        std::stable_sort(marks.begin(), marks.end(), [](const newui::HeatMark& a, const newui::HeatMark& b) { return std::tie(a.line, b.count) < std::tie(b.line, a.count); });
        return marks;
    }

    std::string heatText(const SourceCost& cost, std::size_t samples, std::size_t line, const std::string& profile, std::uint64_t startedAt)
    {
        std::string text;
        std::size_t most = 0;
        for (const SourceCost::Loop& loop : cost.loops)
        {
            if (loop.extent.line == line && loop.extent.endLine > line && partOf(loop.samples.total, samples) >= kLeastHeat)
            {
                text += "Loop, lines " + std::to_string(line) + " to " + std::to_string(loop.extent.endLine) + ": " + numbers(loop.samples, samples) + "\n";
                most = loop.samples.total > most ? loop.samples.total : most;
            }
        }
        for (const SourceCost::Line& of : cost.lines)
        {
            if (of.line == line && partOf(of.samples.total, samples) >= kLeastHeat)
            {
                text += (text.empty() ? "" : "Line " + std::to_string(line) + ": ") + numbers(of.samples, samples) + "\n";
                most = of.samples.total > most ? of.samples.total : most;
            }
        }
        if (text.empty())
        {
            return text;
        }
        if (most < ProfileModel::kFewSamples)
        {
            text += "Too few samples to say much\n";
        }
        text += profile;
        if (startedAt != 0)
        {
            const std::time_t seconds = static_cast<std::time_t>(startedAt);
            std::tm local{};
            char when[48] = {};
            if (::localtime_s(&local, &seconds) == 0 && std::strftime(when, sizeof(when), ", recorded %Y-%m-%d %H:%M", &local) != 0)
            {
                text += when;
            }
        }
        return text;
    }

    ProfileFiles::ProfileFiles(const profile::Profile& profile)
    {
        for (std::size_t i = 0; i < profile.files.size(); ++i)
        {
            files_[keyOf(profile.files[i].path)].push_back(static_cast<std::uint32_t>(i));
        }
    }

    std::vector<std::uint32_t> ProfileFiles::find(const std::string& path) const
    {
        const auto found = files_.find(keyOf(path));
        return found == files_.end() ? std::vector<std::uint32_t>() : found->second;
    }

    std::string ProfileFiles::keyOf(const std::string& path)
    {
        std::wstring key = std::filesystem::u8path(path).lexically_normal().make_preferred().wstring();
        ::CharLowerBuffW(key.data(), static_cast<DWORD>(key.size()));
        return std::filesystem::path(key).u8string();
    }
}
