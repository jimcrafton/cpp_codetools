#include <profile/profile.h>

#include <map>
#include <stdexcept>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace profile {

namespace {

struct PairHash {
    template <typename A, typename B> std::size_t operator()(const std::pair<A, B>& key) const {
        return std::hash<std::uint64_t>()(static_cast<std::uint64_t>(key.second) * 1000003u ^ static_cast<std::uint64_t>(key.first));
    }
};

// Finds or adds what stacks are made of.
class Builder {
public:
    Builder(const Trace& trace, Symbols& symbols, Profile& profile) : trace_(trace), symbols_(symbols), profile_(profile) {}

    // The innermost node of the sample's stack.
    std::uint32_t node(const Sample& sample) {
        std::uint32_t caller = Profile::kNone;
        for (std::size_t i = sample.frameCount; i-- > 0;) {
            const std::uint64_t address = trace_.frames[sample.firstFrame + i];
            // A caller's address is where it goes on afterwards: the call is before it, maybe on another line.
            const std::vector<std::uint32_t>& frames = framesAt(sample.pid, i == 0 || address == 0 ? address : address - 1, sample.time);
            for (std::size_t inner = frames.size(); inner-- > 0;) {
                caller = add(nodes_, {caller, frames[inner]}, profile_.nodes, Profile::Node{caller, frames[inner]});
            }
        }
        return caller;
    }

private:
    // At least one, innermost first.
    const std::vector<std::uint32_t>& framesAt(std::uint32_t pid, std::uint64_t address, std::uint64_t time) {
        const std::size_t at = trace_.moduleAt(pid, address, time);
        const std::uint64_t offset = at == Trace::kNone ? 0 : address - trace_.modules[at].base;
        const auto [found, added] = places_.try_emplace({at, offset});
        std::vector<std::uint32_t>& frames = found->second;
        if (!added) {
            return frames;
        }
        if (at == Trace::kNone) {
            frames.push_back(frame(function("(unknown)", {}), Profile::kNone, 0, false));
            return frames;
        }
        const Module& module = trace_.modules[at];
        const std::string name = module.name();
        std::vector<Location> locations = symbols_.at(module, offset);
        if (locations.empty()) {
            locations.emplace_back();
        }
        for (std::size_t i = 0; i < locations.size(); ++i) {
            Location& location = locations[i];
            const std::uint32_t source = location.line == 0 || location.file.empty() ? Profile::kNone : file(module, location.file);
            frames.push_back(frame(function(name, std::move(location)), source, source == Profile::kNone ? 0 : location.line, i + 1 < locations.size()));
        }
        return frames;
    }

    std::uint32_t function(const std::string& module, Location location) {
        const std::uint32_t inModule = add(modules_, module, profile_.modules, module);
        Profile::Function made;
        made.module = inModule;
        made.name = location.function;
        const std::uint32_t at = add(functions_, {inModule, location.function}, profile_.functions, std::move(made));
        if (profile_.functions[at].twins.empty()) {
            profile_.functions[at].twins = std::move(location.twins);
        }
        return at;
    }

    std::uint32_t file(const Module& module, const std::string& path) {
        const auto found = files_.find(path);
        if (found != files_.end()) {
            return found->second;
        }
        return add(files_, path, profile_.files, Profile::SourceFile{path, symbols_.checksum(module, path)});
    }

    std::uint32_t frame(std::uint32_t function, std::uint32_t file, std::uint32_t line, bool inlined) {
        return add(frames_, {function, file, line, inlined}, profile_.frames, Profile::Frame{function, file, line, inlined});
    }

    template <typename Ids, typename Value>
    static std::uint32_t add(Ids& ids, const typename Ids::key_type& key, std::vector<Value>& values, Value value) {
        const auto [found, added] = ids.try_emplace(key, static_cast<std::uint32_t>(values.size()));
        if (added) {
            if (values.size() >= Profile::kNone) {
                throw std::runtime_error("the recording is too large");
            }
            values.push_back(std::move(value));
        }
        return found->second;
    }

    const Trace& trace_;
    Symbols& symbols_;
    Profile& profile_;
    std::unordered_map<std::pair<std::size_t, std::uint64_t>, std::vector<std::uint32_t>, PairHash> places_;   // by module and offset
    std::unordered_map<std::string, std::uint32_t> modules_;
    std::map<std::pair<std::uint32_t, std::string>, std::uint32_t> functions_;
    std::unordered_map<std::string, std::uint32_t> files_;
    std::map<std::tuple<std::uint32_t, std::uint32_t, std::uint32_t, bool>, std::uint32_t> frames_;
    std::unordered_map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t, PairHash> nodes_;
};

std::uint64_t nanoseconds(std::uint64_t ticks, std::uint64_t perSecond) {
    constexpr std::uint64_t kSecond = 1000000000;
    return ticks / perSecond * kSecond + ticks % perSecond * kSecond / perSecond;
}

} // namespace

Profile makeProfile(const Trace& trace, Symbols& symbols, std::uint32_t pid) {
    Profile profile;
    profile.about.pid = pid != 0 ? pid : trace.busiestProcess();
    profile.about.startedAt = trace.startedAt;
    profile.sampleNs = trace.sampleNs;
    profile.lostEvents = trace.lostEvents;
    const auto process = trace.processes.find(profile.about.pid);
    if (process != trace.processes.end()) {
        profile.about.program = process->second;
    }
    Builder builder(trace, symbols, profile);
    std::uint64_t first = 0;
    for (const Sample& sample : trace.samples) {
        if (sample.pid != profile.about.pid) {
            continue;
        }
        if (sample.frameCount == 0) {
            ++profile.withoutStack;
            continue;
        }
        if (profile.samples.empty()) {
            first = sample.time;
        }
        profile.samples.push_back({nanoseconds(sample.time - first, trace.ticksPerSecond), sample.tid, builder.node(sample)});
    }
    return profile;
}

} // namespace profile
