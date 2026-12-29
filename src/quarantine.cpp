#include "cpptools/quarantine.h"

#include "cpptools/log.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

namespace cpptools {

namespace {

std::string keyOf(const std::string& path) {
    std::string key = std::filesystem::u8path(path).lexically_normal().generic_u8string();
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return key;
}

std::uint64_t hashOf(const std::string& text) {
    return static_cast<std::uint64_t>(std::hash<std::string>()(text));
}

// (Session's -fspell-checking left out: the same crash for everyone who parses the file.)
std::string joined(const std::vector<std::string>& args) {
    std::string out;
    for (const std::string& arg : args) {
        if (arg == "-fspell-checking") {
            continue;
        }
        out += (out.empty() ? "" : " ") + arg;
    }
    return out;
}

} // namespace

Quarantine& Quarantine::instance() {
    static Quarantine quarantine;
    return quarantine;
}

bool Quarantine::holds(const std::string& path, const std::string& content, const std::vector<std::string>& args, bool shown) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = files_.empty() ? files_.end() : files_.find(keyOf(path));
    if (found == files_.end()) {
        return false;
    }
    File& file = found->second;
    const Text wanted{hashOf(content), hashOf(joined(args))};
    const bool held = std::any_of(file.texts.begin(), file.texts.end(),
                                  [&](const Text& t) { return t.content == wanted.content && t.flags == wanted.flags; });
    if (held && shown && !file.stopped) {
        file.stopped = true;
        ++revision_;
    }
    return held;
}

bool Quarantine::knows(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return !files_.empty() && files_.count(keyOf(path)) != 0;
}

void Quarantine::add(const std::string& call, const std::string& path, const std::string& content, const std::vector<std::string>& args) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        File& file = files_[keyOf(path)];
        file.shown = Stopped{path, call};
        file.stopped = true;
        if (file.texts.size() >= kMaxTextsPerFile) {
            file.texts.erase(file.texts.begin());
        }
        file.texts.push_back(Text{hashOf(content), hashOf(joined(args))});
        ++revision_;
    }
    log(Severity::Error, "libclang crashed (" + call + ") on " + path + "; that file isn't analyzed until its text or flags change. Flags: " + joined(args));
}

void Quarantine::parsed(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = files_.empty() ? files_.end() : files_.find(keyOf(path));
    if (found != files_.end() && found->second.stopped) {
        found->second.stopped = false;
        ++revision_;
    }
}

void Quarantine::release(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (files_.erase(keyOf(path)) != 0) {
        ++revision_;
    }
}

bool Quarantine::isStopped(const std::string& path) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = files_.empty() ? files_.end() : files_.find(keyOf(path));
    return found != files_.end() && found->second.stopped;
}

std::vector<Quarantine::Stopped> Quarantine::stopped() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<Stopped> out;
    for (const auto& file : files_) {
        if (file.second.stopped) {
            out.push_back(file.second.shown);
        }
    }
    return out;
}

std::uint64_t Quarantine::revision() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return revision_;
}

void Quarantine::setTestFault(Fault fault) {
    std::lock_guard<std::mutex> lock(mutex_);
    fault_ = std::move(fault);
}

bool Quarantine::testFault(const std::string& call, const std::string& path, const std::string& content) const {
    Fault fault;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        fault = fault_;
    }
    return fault && fault(call, path, content);
}

} // namespace cpptools
