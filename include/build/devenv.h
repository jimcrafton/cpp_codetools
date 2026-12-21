// The MSVC build environment (what vcvars64.bat sets), so Ninja presets find cl, link, cmake and ninja. Found
// with vswhere, captured once by running vcvars64.bat, and cached on disk keyed by the VS install and the batch
// file's time, since running it takes seconds.
#pragma once

#include "build/process.h"

#include <filesystem>
#include <mutex>
#include <optional>
#include <string>

namespace build {

struct DevEnvironment {
    std::filesystem::path installPath;   // the Visual Studio install
    Environment changes;                 // what vcvars64.bat set or changed

    // The current environment with the changes applied.
    Environment apply(const Environment& base) const;
};

// The newest VS install with the C++ x64 tools; empty when vswhere or the tools are missing.
std::filesystem::path findVisualStudio();

// cacheFile empty: no disk cache. nullopt, with `error`, when there is no VS or vcvars64.bat fails.
std::optional<DevEnvironment> captureDevEnvironment(const std::filesystem::path& cacheFile, std::string& error);

// The environment captured once and kept for the IDE's run (the disk cache keeps it between runs); shared by the
// folders' backends. A failed capture is tried again next time. Thread-safe.
class DevEnvironmentSource {
public:
    explicit DevEnvironmentSource(std::filesystem::path cacheFile = {}) : cacheFile_(std::move(cacheFile)) {}

    bool captured() const;
    std::optional<DevEnvironment> get(std::string& error);

private:
    const std::filesystem::path cacheFile_;
    mutable std::mutex mutex_;
    std::optional<DevEnvironment> env_;
};

} // namespace build
