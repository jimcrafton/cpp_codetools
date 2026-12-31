#include <profile/report.h>

#include <algorithm>
#include <map>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace profile {

std::vector<FunctionRow> makeReport(const Profile& profile, bool inlined) {
    std::vector<FunctionRow> rows(profile.functions.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        rows[i].function = static_cast<std::uint32_t>(i);
    }
    std::vector<std::size_t> lastSample(rows.size(), 0);   // that a row was counted for, from 1
    std::unordered_map<std::uint32_t, std::map<std::pair<std::uint32_t, std::uint32_t>, std::size_t>> lines;   // by function: file and line
    for (std::size_t i = 0; i < profile.samples.size(); ++i) {
        bool innermost = true;
        for (std::uint32_t at = profile.samples[i].node; at != Profile::kNone; at = profile.nodes[at].caller) {
            const Profile::Frame& frame = profile.frames[profile.nodes[at].frame];
            if (frame.inlined && !inlined) {
                continue;
            }
            FunctionRow& row = rows[frame.function];
            if (innermost) {
                innermost = false;
                ++row.own;
                if (frame.line != 0) {
                    ++lines[frame.function][{frame.file, frame.line}];
                }
            }
            if (lastSample[frame.function] != i + 1) {
                lastSample[frame.function] = i + 1;
                ++row.total;
            }
        }
    }
    for (const auto& [function, counts] : lines) {
        std::size_t most = 0;
        for (const auto& [where, count] : counts) {
            if (count > most) {
                most = count;
                rows[function].file = where.first;
                rows[function].line = where.second;
            }
        }
    }
    rows.erase(std::remove_if(rows.begin(), rows.end(), [](const FunctionRow& row) { return row.total == 0; }), rows.end());
    std::sort(rows.begin(), rows.end(), [&](const FunctionRow& a, const FunctionRow& b) {
        const Profile::Function& first = profile.functions[a.function];
        const Profile::Function& second = profile.functions[b.function];
        return std::tie(b.own, b.total, profile.modules[first.module], first.name) < std::tie(a.own, a.total, profile.modules[second.module], second.name);
    });
    return rows;
}

} // namespace profile
