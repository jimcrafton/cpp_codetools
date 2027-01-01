#include "remote/savegate.h"

#include <chrono>

namespace remote {

namespace {

constexpr std::chrono::milliseconds kPoll{50};   // for cancel, which can't wake it

} // namespace

void SaveGate::begin() {
    std::lock_guard<std::mutex> lock(mutex_);
    waiting_ = true;
    problem_.clear();
}

void SaveGate::end(const std::string& problem) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!waiting_) {
            return;
        }
        waiting_ = false;
        problem_ = problem;
    }
    changed_.notify_all();
}

bool SaveGate::waiting() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return waiting_;
}

bool SaveGate::wait(const std::atomic<bool>& cancel, std::string& error) const {
    std::unique_lock<std::mutex> lock(mutex_);
    while (waiting_ && !cancel) {
        changed_.wait_for(lock, kPoll);
    }
    error = waiting_ ? "stopped" : problem_;
    return error.empty();
}

} // namespace remote
