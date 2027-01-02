// For the tests with the real agent in WSL. The host's home folder is one made for the test, so the user's ~/.codetools isn't touched.
// CODETOOLS_TEST_HOST=me@mac runs them on that computer over ssh instead (CODETOOLS_TEST_SSH_CONFIG: a file for ssh's -F); what only WSL has is skipped.
#pragma once

#include "wslssh.h"

#include <remote/agent.h>
#include <build/process.h>
#include <remote/shell.h>

#include <gtest/gtest.h>

#include <condition_variable>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>

namespace remotehost {

using namespace remote;

inline const HostConnection& wslHost() {
    static const std::unique_ptr<HostConnection> host = []() -> std::unique_ptr<HostConnection> {
        const char* other = std::getenv("CODETOOLS_TEST_HOST");
        if (other == nullptr) {
            return std::make_unique<WslHost>("wsl.exe", "");
        }
        const char* config = std::getenv("CODETOOLS_TEST_SSH_CONFIG");
        return std::make_unique<SshHost>("C:/Windows/System32/OpenSSH/ssh.exe", other, config == nullptr ? "" : config);
    }();
    return *host;
}

inline bool otherHost() {
    return std::getenv("CODETOOLS_TEST_HOST") != nullptr;
}

// What a script prints there; "" when it fails.
inline std::string outputThere(const std::string& script) {
    std::string out;
    int code = -1;
    std::string error;
    build::ProcessOptions options;
    options.args = wslHost().run(script, false);
    options.env = build::currentEnvironment();
    options.rawOutput = [&out](const char* data, std::size_t size) { out.append(data, size); };
    options.errorLines = [](const std::string&) {};
    build::Process process;
    if (!process.start(options, {}, [&code](int exitCode) { code = exitCode; }, error)) {
        return {};
    }
    process.wait();
    return code == 0 ? out : std::string();
}

inline std::string wsl(const std::string& script) {
    std::string out = otherHost() ? outputThere(script) : wslssh::outputOf("wsl.exe -e sh -c \"" + script + "\" 2>nul");
    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

inline const std::string& hostSystem() {
    static const std::string system = otherHost() ? wsl("uname -s") : "Linux";
    return system;
}
inline const std::string& hostMachine() {
    static const std::string machine = otherHost() ? wsl("uname -m") : "x86_64";
    return machine;
}
inline bool onMac() {
    return hostSystem() == "Darwin";
}
inline std::string hostProgram() {
    HostInfo info;
    info.system = hostSystem();
    info.machine = hostMachine();
    return Agent::programName(info);
}

// A small text file of ours, put there.
inline void copyThere(const std::filesystem::path& from, const std::string& to) {
    static constexpr const char* kDigits = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::ifstream in(from, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    std::string text;
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        const std::size_t left = bytes.size() - i;
        const auto at = [&](std::size_t n) { return n < left ? static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[i + n])) : 0u; };
        const std::uint32_t three = at(0) << 16 | at(1) << 8 | at(2);
        text += kDigits[three >> 18];
        text += kDigits[three >> 12 & 63];
        text += left > 1 ? kDigits[three >> 6 & 63] : '=';
        text += left > 2 ? kDigits[three & 63] : '=';
    }
    wsl("printf %s " + text + " | base64 -d > '" + to + "'");
}

inline bool hasProgram() {
    std::error_code ec;
    if (otherHost()) {
        return !hostProgram().empty() && std::filesystem::exists(std::filesystem::path(AGENT_PROGRAMS) / hostProgram(), ec);
    }
    return wslssh::hasWsl() && std::filesystem::exists(std::filesystem::path(AGENT_PROGRAMS) / "codetools_agent-linux-x86_64", ec);
}

class Home {
public:
    Home() : folder_(wsl("cd $(mktemp -d /tmp/codetools-home-XXXXXX) && pwd -P")) {}
    ~Home() {
        if (folder_.rfind("/tmp/codetools-home-", 0) == 0 || folder_.rfind("/private/tmp/codetools-home-", 0) == 0) {
            wsl("rm -rf " + folder_);
        }
    }
    const std::string& folder() const { return folder_; }

private:
    std::string folder_;
};

class Connected {
public:
    Connected(const HostConnection& host, const std::string& home, const std::filesystem::path& programs = AGENT_PROGRAMS, bool proceed = true,
              const std::vector<std::string>& toolFolders = {}) {
        Agent::Options options;
        options.args = host.run((home.empty() ? "" : "export HOME=" + shellQuote(home) + "; ") + Agent::script(), false);
        options.env = build::currentEnvironment();
        for (const auto& [name, value] : host.environment()) {
            options.env[name] = value;
        }
        options.programs = programs;
        options.toolFolders = toolFolders;
        Agent::Events events;
        events.probed = [this, proceed](const HostInfo& info, bool wasMissing) {
            {
                std::lock_guard<std::mutex> lock(mutex_);
                probed = true;
                missing = wasMissing;
                system = info.system;
            }
            changed_.notify_all();
            if (proceed) {
                agent.proceed();
            }
        };
        events.ready = [this]() {
            std::lock_guard<std::mutex> lock(mutex_);
            ready = true;
            changed_.notify_all();
        };
        events.closed = [this](const std::string& text) {
            std::lock_guard<std::mutex> lock(mutex_);
            ++closed;
            problem = text;
            changed_.notify_all();
        };
        std::string error;
        EXPECT_TRUE(agent.start(options, events, error)) << error;
    }
    ~Connected() { agent.stop(); }
    bool wait(const std::function<bool()>& done) {
        std::unique_lock<std::mutex> lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(20), done);
    }
    bool started() {
        return wait([this]() { return ready || closed > 0; }) && ready;
    }

    bool probed = false;
    bool missing = false;
    bool ready = false;
    int closed = 0;
    std::string system;
    std::string problem;

private:
    std::mutex mutex_;
    std::condition_variable changed_;

public:
    Agent agent;   // ends first
};

} // namespace remotehost

#define NEEDS_AGENT()                                                      \
    if (!hasProgram()) {                                                   \
        GTEST_SKIP() << "no WSL, or codetools_agent wasn't built with it"; \
    }
#define NOT_ON_A_MAC(why)                     \
    if (hasProgram() && onMac()) {            \
        GTEST_SKIP() << "on a Mac: " << why;  \
    }
