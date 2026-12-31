// What a remote::HostTerminal shows, for the tests.
#pragma once

#include <remote/terminal.h>

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace remotehost {

struct Screen {
    explicit Screen(remote::Agent& agent, remote::HostTerminal::Size size = {100, 25})
        : terminal(std::make_shared<remote::HostTerminal>(std::shared_ptr<remote::Agent>(std::shared_ptr<remote::Agent>(), &agent))) {
        terminal->show(size, [this](std::string_view bytes, bool) {
            std::lock_guard<std::mutex> lock(mutex);
            text += bytes;
            changed.notify_all();
        }, [this](int exitCode) {
            std::lock_guard<std::mutex> lock(mutex);
            code = exitCode;
            changed.notify_all();
        });
    }
    ~Screen() { terminal->close(); }
    bool has(const std::string& what) {
        std::unique_lock<std::mutex> lock(mutex);
        return changed.wait_for(lock, std::chrono::seconds(20), [&]() { return text.find(what) != std::string::npos; });
    }
    std::optional<int> end() {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait_for(lock, std::chrono::seconds(20), [&]() { return code.has_value(); });
        return code;
    }

    std::mutex mutex;
    std::condition_variable changed;
    std::string text;
    std::optional<int> code;
    std::shared_ptr<remote::HostTerminal> terminal;
};

} // namespace remotehost
