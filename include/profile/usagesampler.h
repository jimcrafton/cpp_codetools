// Reads a program's use a few times a second on a thread of its own.
#pragma once

#include <profile/usage.h>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>

namespace profile {

// Turns readings into points. The first reading only sets the baseline.
class UsageMeter {
public:
    // Nullopt for the first reading, and for one that isn't later than the last.
    std::optional<UsagePoint> add(const UsageReading& reading);

private:
    std::optional<UsageReading> last_;
};

class UsageSampler {
public:
    using Reader = std::function<std::optional<UsageReading>()>;     // worker thread; nullopt: nothing to read now, asked again later
    using PointHandler = std::function<void(const UsagePoint&)>;     // worker thread

    static constexpr std::chrono::milliseconds kDefaultInterval{250};

    UsageSampler() = default;
    ~UsageSampler();   // stops
    UsageSampler(const UsageSampler&) = delete;
    UsageSampler& operator=(const UsageSampler&) = delete;

    // The first reading is taken at once. Throws when it already runs, or `interval` isn't positive.
    void start(Reader reader, PointHandler onPoint, std::chrono::milliseconds interval = kDefaultInterval);
    // Returns when the thread has ended: neither function is running or called after it. Not from inside one of them (throws).
    void stop();
    bool running() const { return worker_.joinable(); }

private:
    void run(const Reader& reader, const PointHandler& onPoint, std::chrono::milliseconds interval);

    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;   // under mutex_
    std::thread worker_;
};

} // namespace profile
