// Between the IDE, which sends the saves that wait to a host's folder, and a build there, which starts once they are (docs/remote-host-plan.md, RH-6d).
#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>

namespace remote {

class SaveGate {
public:
    // The IDE's thread.
    void begin();
    void end(const std::string& problem);   // empty: the host has everything
    bool waiting() const;

    // The build's thread. False, and why: not everything is there, or cancelled.
    bool wait(const std::atomic<bool>& cancel, std::string& error) const;

private:
    mutable std::mutex mutex_;
    mutable std::condition_variable changed_;
    bool waiting_ = false;
    std::string problem_;
};

} // namespace remote
