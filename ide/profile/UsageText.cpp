#include "UsageText.h"

#include <cstdio>

namespace codetools
{
    namespace
    {
        std::string printed(const char* format, double value)
        {
            char text[64];
            std::snprintf(text, sizeof(text), format, value);
            return text;
        }
    }

    std::string coresText(double cores)
    {
        return printed("%.1f", cores);
    }

    std::string bytesText(std::uint64_t bytes)
    {
        const double megabytes = static_cast<double>(bytes) / (1 << 20);
        if (megabytes < 9.95)
        {
            return printed("%.1f MB", megabytes);
        }
        if (megabytes < 1023.5)
        {
            return printed("%.0f MB", megabytes);
        }
        return printed("%.1f GB", megabytes / 1024.0);
    }

    std::string countsText(const profile::UsageCounts& counts)
    {
        return std::to_string(counts.threads) + (counts.threads == 1 ? " thread, " : " threads, ") + std::to_string(counts.handles) + " handles, " +
               std::to_string(counts.gdiObjects) + " GDI and " + std::to_string(counts.userObjects) + " USER objects";
    }

    std::string shortened(const std::string& text, std::size_t bytes)
    {
        constexpr std::size_t kDots = 3;
        if (text.size() <= bytes || bytes < kDots)
        {
            return text.size() <= bytes ? text : std::string();
        }
        std::size_t end = bytes - kDots;
        while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)   // inside a character
        {
            --end;
        }
        return text.substr(0, end) + "...";
    }

    std::string durationText(std::chrono::seconds time)
    {
        const long long seconds = time.count();
        const auto with = [](long long first, const char* unit, long long second, const char* smaller) {
            return std::to_string(first) + unit + (second > 0 ? " " + std::to_string(second) + smaller : std::string());
        };
        if (seconds < 60)
        {
            return std::to_string(seconds) + " s";
        }
        if (seconds < 3600)
        {
            return with(seconds / 60, " min", seconds % 60, " s");
        }
        return with(seconds / 3600, " h", seconds % 3600 / 60, " min");
    }

    double axisTop(double value, double smallest)
    {
        const double needed = value * 1.05;
        for (double top = smallest;; top *= 2.0)
        {
            if (needed <= top)
            {
                return top;
            }
            if (needed <= top * 1.5)
            {
                return top * 1.5;
            }
        }
    }

    std::chrono::seconds axisStep(std::chrono::duration<double> range, double most)
    {
        static constexpr int kSteps[] = { 1, 2, 5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600 };
        const double needed = range.count() / (most < 1.0 ? 1.0 : most);
        for (const int step : kSteps)
        {
            if (step >= needed)
            {
                return std::chrono::seconds(step);
            }
        }
        std::chrono::seconds step(3600);
        while (static_cast<double>(step.count()) < needed)
        {
            step *= 2;
        }
        return step;
    }
}
