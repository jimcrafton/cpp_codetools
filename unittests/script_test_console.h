#pragma once

// The one interpreter of scripting_tests, and a stand-in for the IDE's run loop.

#include <scripting/scriptconsole.h>

#include <chrono>
#include <deque>
#include <filesystem>
#include <functional>
#include <mutex>
#include <thread>

// One per process, as in the IDE.
inline scripting::ScriptConsole& console() {
    static scripting::ScriptConsole shared{std::filesystem::path(PYTHON_HOME_DIR)};
    return shared;
}

// What the IDE's run loop does for the console: tasks posted from the script's thread run on the test (main) thread when it
// pumps.
class MainQueue : public scripting::ScriptConsoleHost {
public:
    void postToMainThread(std::function<void()> task) override {
        std::lock_guard<std::mutex> lock(mutex_);
        tasks_.push_back(std::move(task));
    }
    void scriptFinished(const scripting::ScriptResult& ended) override {
        result = ended;
        finished = true;
    }

    bool pump() {
        std::deque<std::function<void()>> batch;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            batch.swap(tasks_);
        }
        for (auto& task : batch) {
            task();
        }
        return !batch.empty();
    }

    bool pumpUntil(const std::function<bool()>& done, std::chrono::seconds limit = std::chrono::seconds(10)) {
        const auto end = std::chrono::steady_clock::now() + limit;
        while (!done()) {
            if (std::chrono::steady_clock::now() > end) {
                return false;
            }
            if (!pump()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        return true;
    }

    scripting::ScriptResult result;
    bool finished = false;

private:
    std::mutex mutex_;
    std::deque<std::function<void()>> tasks_;
};
