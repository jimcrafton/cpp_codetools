// For the tests with the real agent in WSL. The host's home folder is one made for the test, so the user's ~/.codetools isn't touched.
#pragma once

#include "wslssh.h"

#include <remote/agent.h>
#include <remote/shell.h>

#include <gtest/gtest.h>

#include <condition_variable>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>

namespace remotehost {

using namespace remote;

inline bool hasProgram() {
    std::error_code ec;
    return wslssh::hasWsl() && std::filesystem::exists(std::filesystem::path(AGENT_PROGRAMS) / "codetools_agent-linux-x86_64", ec);
}

inline std::string wsl(const std::string& script) {
    std::string out = wslssh::outputOf("wsl.exe -e sh -c \"" + script + "\" 2>nul");
    while (!out.empty() && out.back() == '\n') {
        out.pop_back();
    }
    return out;
}

class Home {
public:
    Home() : folder_(wsl("mktemp -d /tmp/codetools-home-XXXXXX")) {}
    ~Home() {
        if (folder_.rfind("/tmp/codetools-home-", 0) == 0) {
            wsl("rm -rf " + folder_);
        }
    }
    const std::string& folder() const { return folder_; }

private:
    std::string folder_;
};

class Connected {
public:
    Connected(const HostConnection& host, const std::string& home, const std::filesystem::path& programs = AGENT_PROGRAMS, bool proceed = true) {
        Agent::Options options;
        options.args = host.run((home.empty() ? "" : "export HOME=" + shellQuote(home) + "; ") + Agent::script(), false);
        options.env = build::currentEnvironment();
        for (const auto& [name, value] : host.environment()) {
            options.env[name] = value;
        }
        options.programs = programs;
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

inline const WslHost& wslHost() {
    static const WslHost host("wsl.exe", "");
    return host;
}

} // namespace remotehost

#define NEEDS_AGENT()                                                      \
    if (!hasProgram()) {                                                   \
        GTEST_SKIP() << "no WSL, or codetools_agent wasn't built with it"; \
    }
