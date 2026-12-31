#include <profile/report.h>

#include <algorithm>
#include <map>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace profile {

namespace {

// Rows while they are counted.
class Rows {
public:
    Rows(Symbols& symbols, const Trace& trace, bool inlined) : symbols_(symbols), trace_(trace), inlined_(inlined) {}

    struct Place {
        std::size_t row = 0;
        std::string file;
        std::uint32_t line = 0;
    };

    // The rows of the code at `address`, innermost first; at least one.
    const std::vector<Place>& at(std::uint32_t pid, std::uint64_t address, std::uint64_t time) {
        const std::size_t module = trace_.moduleAt(pid, address, time);
        const std::uint64_t offset = module == Trace::kNone ? 0 : address - trace_.modules[module].base;
        const auto [found, added] = places_.try_emplace({module, offset});
        if (added) {
            find(module, offset, found->second);
        }
        return found->second;
    }

    void addOwn(const Place& place) {
        ++rows[place.row].own;
        if (place.line != 0) {
            ++lines_[place.row][{place.file, place.line}];
        }
    }

    std::vector<FunctionRow> take() {
        for (const auto& [row, lines] : lines_) {
            std::size_t most = 0;
            for (const auto& [where, count] : lines) {
                if (count > most) {
                    most = count;
                    rows[row].file = where.first;
                    rows[row].line = where.second;
                }
            }
        }
        std::sort(rows.begin(), rows.end(), [](const FunctionRow& a, const FunctionRow& b) {
            if (a.own != b.own) {
                return a.own > b.own;
            }
            if (a.total != b.total) {
                return a.total > b.total;
            }
            return std::tie(a.module, a.function) < std::tie(b.module, b.function);
        });
        return std::move(rows);
    }

    std::vector<FunctionRow> rows;

private:
    struct OffsetHash {
        std::size_t operator()(const std::pair<std::size_t, std::uint64_t>& key) const {
            return std::hash<std::uint64_t>()(key.second * 1000003u ^ key.first);
        }
    };

    void find(std::size_t module, std::uint64_t offset, std::vector<Place>& places) {
        if (module == Trace::kNone) {
            places.push_back({row("(unknown)", ""), "", 0});
            return;
        }
        const std::string name = trace_.modules[module].name();
        std::vector<Location> locations = symbols_.at(trace_.modules[module], offset);
        if (locations.empty()) {
            places.push_back({row(name, ""), "", 0});
            return;
        }
        if (!inlined_) {
            locations.erase(locations.begin(), locations.end() - 1);
        }
        for (Location& location : locations) {
            const std::size_t at = row(name, location.function);
            if (rows[at].twins.empty()) {
                rows[at].twins = std::move(location.twins);
            }
            places.push_back({at, std::move(location.file), location.line});
        }
    }

    std::size_t row(const std::string& module, const std::string& function) {
        const auto [found, added] = ids_.try_emplace({module, function}, rows.size());
        if (added) {
            FunctionRow made;
            made.module = module;
            made.function = function;
            rows.push_back(std::move(made));
        }
        return found->second;
    }

    Symbols& symbols_;
    const Trace& trace_;
    const bool inlined_;
    std::unordered_map<std::pair<std::size_t, std::uint64_t>, std::vector<Place>, OffsetHash> places_;
    std::map<std::pair<std::string, std::string>, std::size_t> ids_;
    std::unordered_map<std::size_t, std::map<std::pair<std::string, std::uint32_t>, std::size_t>> lines_;
};

} // namespace

Report makeReport(const Trace& trace, Symbols& symbols, const ReportOptions& options) {
    Report report;
    report.pid = options.pid != 0 ? options.pid : trace.busiestProcess();
    report.sampleNs = trace.sampleNs;
    const auto process = trace.processes.find(report.pid);
    if (process != trace.processes.end()) {
        report.process = process->second;
    }
    Rows rows(symbols, trace, options.inlined);
    std::vector<std::size_t> seen;
    for (const Sample& sample : trace.samples) {
        if (sample.pid != report.pid) {
            continue;
        }
        if (sample.frameCount == 0) {
            ++report.withoutStack;
            continue;
        }
        ++report.samples;
        seen.clear();
        for (std::size_t i = 0; i < sample.frameCount; ++i) {
            const std::uint64_t address = trace.frames[sample.firstFrame + i];
            // A caller's address is where it goes on afterwards: the call is before it, maybe on another line.
            const std::vector<Rows::Place>& places = rows.at(sample.pid, i == 0 || address == 0 ? address : address - 1, sample.time);
            if (i == 0) {
                rows.addOwn(places.front());
            }
            for (const Rows::Place& place : places) {
                if (std::find(seen.begin(), seen.end(), place.row) == seen.end()) {
                    seen.push_back(place.row);
                    ++rows.rows[place.row].total;
                }
            }
        }
    }
    report.rows = rows.take();
    return report;
}

} // namespace profile
