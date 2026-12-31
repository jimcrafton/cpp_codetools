#include <profile/trace.h>

#include <algorithm>
#include <utility>

namespace profile {

namespace {

constexpr std::uint64_t kOpen = ~std::uint64_t{0};   // not ended yet

} // namespace

std::string Module::name() const {
    const std::size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

std::size_t Trace::moduleAt(std::uint32_t pid, std::uint64_t address, std::uint64_t time) const {
    const std::uint32_t owner = isKernelAddress(address) ? 0 : pid;
    auto at = std::upper_bound(modules.begin(), modules.end(), std::make_pair(owner, address), [](const auto& key, const Module& module) {
        return key < std::make_pair(module.pid, module.base);
    });
    // Another module may have been at this place at another time, so the nearest below isn't always the one.
    while (at != modules.begin()) {
        --at;
        if (at->pid != owner) {
            break;
        }
        if (address - at->base < at->size && at->from <= time && time <= at->to) {
            return static_cast<std::size_t>(at - modules.begin());
        }
    }
    return kNone;
}

std::uint32_t Trace::busiestProcess() const {
    std::map<std::uint32_t, std::size_t> counts;
    for (const Sample& sample : samples) {
        if (sample.frameCount != 0) {
            ++counts[sample.pid];
        }
    }
    std::uint32_t best = 0;
    std::size_t most = 0;
    for (const auto& [pid, count] : counts) {
        if (count > most) {
            best = pid;
            most = count;
        }
    }
    return best;
}

void TraceBuilder::process(std::uint32_t pid, std::string name) {
    processes_[pid] = std::move(name);
}

void TraceBuilder::thread(std::uint64_t time, std::uint32_t tid, std::uint32_t pid, bool running) {
    std::vector<Life>& lives = threads_[tid];
    if (running && !lives.empty() && lives.back().to == kOpen && lives.back().pid == pid) {
        return;   // listed again
    }
    std::uint64_t from = time;
    if (!lives.empty()) {
        if (lives.back().to == kOpen) {
            lives.back().to = time;   // its end wasn't recorded
        }
        from = running ? lives.back().to : time;
    } else if (running) {
        from = 0;
    }
    lives.push_back({pid, from, kOpen});
}

void TraceBuilder::threadEnded(std::uint64_t time, std::uint32_t tid) {
    const auto found = threads_.find(tid);
    if (found != threads_.end() && found->second.back().to == kOpen) {
        found->second.back().to = time;
    }
}

void TraceBuilder::module(std::uint64_t time, std::uint32_t pid, std::uint64_t base, std::uint64_t size, std::string path, bool running) {
    std::vector<Module>& lives = modules_[{pid, base}];
    if (running && !lives.empty() && lives.back().to == kOpen && lives.back().path == path) {
        return;   // listed again
    }
    std::uint64_t from = time;
    if (!lives.empty()) {
        if (lives.back().to == kOpen) {
            lives.back().to = time;
        }
        from = running ? lives.back().to : time;
    } else if (running) {
        from = 0;
    }
    Module module;
    module.path = std::move(path);
    module.pid = pid;
    module.base = base;
    module.size = size;
    module.from = from;
    module.to = kOpen;
    lives.push_back(std::move(module));
}

void TraceBuilder::moduleUnloaded(std::uint64_t time, std::uint32_t pid, std::uint64_t base) {
    const auto found = modules_.find({pid, base});
    if (found != modules_.end() && found->second.back().to == kOpen) {
        found->second.back().to = time;
    }
}

void TraceBuilder::pdb(std::uint32_t pid, std::uint64_t base, std::uint64_t time, const PdbId& id, std::string path) {
    pdbs_.push_back({pid, base, time, id, std::move(path)});
}

void TraceBuilder::sample(std::uint64_t time, std::uint32_t tid, std::uint64_t /*address: the stack has it too*/) {
    if (tid == 0) {
        return;   // the idle threads, one for each core
    }
    Sample sample;
    sample.time = time;
    sample.tid = tid;
    samples_.push_back(sample);
}

void TraceBuilder::stack(std::uint64_t eventTime, std::uint32_t pid, std::uint32_t tid, const std::vector<std::uint64_t>& addresses) {
    if (tid == 0) {
        return;
    }
    Stack& stack = stacks_[{eventTime, tid}];
    stack.pid = pid;
    // Of two halves, the one that begins in the kernel is the inner one, whichever comes first.
    const bool inner = !stack.frames.empty() && !addresses.empty() && isKernelAddress(addresses.front()) && !isKernelAddress(stack.frames.front());
    stack.frames.insert(inner ? stack.frames.begin() : stack.frames.end(), addresses.begin(), addresses.end());
}

Trace TraceBuilder::finish() {
    Trace trace;
    trace.processes = std::move(processes_);
    trace.sampleNs = sampleNs_;
    trace.lostEvents = lost_;

    for (const PdbSeen& seen : pdbs_) {
        const auto found = modules_.find({seen.pid, seen.base});
        if (found == modules_.end()) {
            continue;
        }
        for (Module& module : found->second) {
            if (module.from <= seen.time && seen.time <= module.to) {
                module.hasPdb = true;
                module.pdb = seen.id;
                module.pdbPath = seen.path;
            }
        }
    }
    for (auto& entry : modules_) {
        for (Module& module : entry.second) {
            trace.modules.push_back(std::move(module));
        }
    }

    std::stable_sort(samples_.begin(), samples_.end(), [](const Sample& a, const Sample& b) { return a.time < b.time; });
    for (Sample sample : samples_) {
        const auto stack = stacks_.find({sample.time, sample.tid});
        if (stack != stacks_.end()) {
            sample.pid = stack->second.pid;
            sample.firstFrame = trace.frames.size();
            sample.frameCount = stack->second.frames.size();
            trace.frames.insert(trace.frames.end(), stack->second.frames.begin(), stack->second.frames.end());
            stacks_.erase(stack);
        } else {
            const auto lives = threads_.find(sample.tid);
            const Life* owner = nullptr;
            if (lives != threads_.end()) {
                for (const Life& life : lives->second) {
                    if (life.from <= sample.time && sample.time <= life.to) {
                        owner = &life;   // the later one where two meet
                    }
                }
            }
            if (owner == nullptr) {
                ++trace.unknownThreads;
                continue;
            }
            sample.pid = owner->pid;
        }
        trace.samples.push_back(sample);
    }
    trace.otherStacks = stacks_.size();
    return trace;
}

} // namespace profile
