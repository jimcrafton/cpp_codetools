#include "build/devenv.h"

#include "text.h"

#include <chrono>
#include <fstream>

namespace build {

namespace {

constexpr const char* kCacheHeader = "codetools-devenv 1";

std::filesystem::path vcvarsOf(const std::filesystem::path& install) {
    return install / "VC" / "Auxiliary" / "Build" / "vcvars64.bat";
}

// What identifies a capture: the install and when its vcvars64.bat changed (a VS update rewrites it).
std::string cacheKey(const std::filesystem::path& install) {
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(vcvarsOf(install), ec);
    return text::lower(install.u8string()) + "|" + std::to_string(ec ? 0 : time.time_since_epoch().count());
}

std::optional<DevEnvironment> readCache(const std::filesystem::path& file, const std::filesystem::path& install) {
    std::ifstream in(file, std::ios::binary);
    std::string header;
    std::string key;
    if (!in || !std::getline(in, header) || header != kCacheHeader || !std::getline(in, key) || key != cacheKey(install)) {
        return std::nullopt;
    }
    DevEnvironment env;
    env.installPath = install;
    for (std::string line; std::getline(in, line);) {
        const size_t eq = line.find('=');
        if (eq != std::string::npos && eq > 0) {
            env.changes[line.substr(0, eq)] = line.substr(eq + 1);
        }
    }
    return env;
}

void writeCache(const std::filesystem::path& file, const DevEnvironment& env) {
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out << kCacheHeader << "\n" << cacheKey(env.installPath) << "\n";
    for (const auto& [name, value] : env.changes) {
        out << name << "=" << value << "\n";
    }
}

} // namespace

Environment DevEnvironment::apply(const Environment& base) const {
    Environment env = base;
    for (const auto& [name, value] : changes) {
        env[name] = value;
    }
    return env;
}

std::filesystem::path findVisualStudio() {
    const std::string programFiles = text::getEnv("ProgramFiles(x86)");
    if (programFiles.empty()) {
        return {};
    }
    const std::filesystem::path vswhere = std::filesystem::u8path(programFiles) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
    std::error_code ec;
    if (!std::filesystem::exists(vswhere, ec)) {
        return {};
    }
    ProcessOptions options;
    options.args = {vswhere.u8string(), "-latest", "-prerelease", "-products", "*", "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                    "-property", "installationPath", "-utf8"};
    options.lowPriority = false;
    std::vector<std::string> lines;
    std::string error;
    if (runAndCapture(options, lines, error) != 0) {
        return {};
    }
    for (const std::string& line : lines) {
        const std::string path = text::trim(line);
        if (!path.empty() && std::filesystem::exists(vcvarsOf(std::filesystem::u8path(path)), ec)) {
            return std::filesystem::u8path(path);
        }
    }
    return {};
}

std::optional<DevEnvironment> captureDevEnvironment(const std::filesystem::path& cacheFile, std::string& error) {
    const std::filesystem::path install = findVisualStudio();
    if (install.empty()) {
        error = "no Visual Studio with the C++ x64 tools was found (vswhere)";
        return std::nullopt;
    }
    if (!cacheFile.empty()) {
        if (std::optional<DevEnvironment> cached = readCache(cacheFile, install)) {
            return cached;
        }
    }
    // cmd's own quoting: /s strips the outer quotes and keeps the rest as typed.
    ProcessOptions options;
    options.rawCommandLine = "cmd.exe /d /s /c \"\"" + vcvarsOf(install).u8string() + "\" >nul 2>&1 && set\"";
    options.lowPriority = false;
    std::vector<std::string> lines;
    if (runAndCapture(options, lines, error) != 0) {
        if (error.empty()) {
            error = "vcvars64.bat failed (" + vcvarsOf(install).u8string() + ")";
        }
        return std::nullopt;
    }
    const Environment before = currentEnvironment();
    DevEnvironment env;
    env.installPath = install;
    for (const std::string& line : lines) {
        const size_t eq = line.find('=');
        if (eq == std::string::npos || eq == 0) {
            continue;
        }
        const std::string name = line.substr(0, eq);
        const std::string value = line.substr(eq + 1);
        auto it = before.find(name);
        if (it == before.end() || it->second != value) {
            env.changes[name] = value;
        }
    }
    if (env.changes.find("VCToolsInstallDir") == env.changes.end() && before.find("VCToolsInstallDir") == before.end()) {
        error = "vcvars64.bat did not set up the compiler (" + vcvarsOf(install).u8string() + ")";
        return std::nullopt;
    }
    if (!cacheFile.empty()) {
        writeCache(cacheFile, env);
    }
    return env;
}

bool DevEnvironmentSource::captured() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return env_.has_value();
}

std::optional<DevEnvironment> DevEnvironmentSource::get(std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!env_) {
        env_ = captureDevEnvironment(cacheFile_, error);
    }
    return env_;
}

} // namespace build
