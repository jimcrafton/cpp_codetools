#include <profile/usagesampler.h>

#include <stdexcept>
#include <utility>

namespace profile {

namespace {

double coresOf(std::chrono::nanoseconds cpu, Clock::duration elapsed) {
    if (cpu.count() <= 0) {
        return 0.0;
    }
    return std::chrono::duration<double>(cpu).count() / std::chrono::duration<double>(elapsed).count();
}

} // namespace

std::optional<UsagePoint> UsageMeter::add(const UsageReading& reading) {
    if (!last_) {
        last_ = reading;
        return std::nullopt;
    }
    const Clock::duration elapsed = reading.at - last_->at;
    if (elapsed <= Clock::duration::zero()) {
        return std::nullopt;
    }
    UsagePoint point;
    point.at = reading.at;
    point.cores = coresOf(reading.cpuTime - last_->cpuTime, elapsed);
    point.privateBytes = reading.privateBytes;
    point.workingSet = reading.workingSet;
    point.counts = reading.counts;
    for (const UsageReading::Process& process : reading.processes) {
        std::chrono::nanoseconds before{0};   // one that wasn't there has used all its time since
        for (const UsageReading::Process& earlier : last_->processes) {
            if (earlier.pid == process.pid && earlier.startTime == process.startTime) {
                before = earlier.cpuTime;
                break;
            }
        }
        UsagePoint::Process used;
        used.pid = process.pid;
        used.startTime = process.startTime;
        used.name = process.name;
        used.cores = coresOf(process.cpuTime - before, elapsed);
        used.privateBytes = process.privateBytes;
        used.workingSet = process.workingSet;
        point.processes.push_back(std::move(used));
    }
    last_ = reading;
    return point;
}

UsageSampler::~UsageSampler() {
    stop();
}

void UsageSampler::start(Reader reader, PointHandler onPoint, std::chrono::milliseconds interval) {
    if (worker_.joinable()) {
        throw std::runtime_error("UsageSampler::start: already running");
    }
    if (interval <= std::chrono::milliseconds::zero()) {
        throw std::runtime_error("UsageSampler::start: the interval isn't positive");
    }
    stopping_ = false;
    worker_ = std::thread([this, reader = std::move(reader), onPoint = std::move(onPoint), interval]() { run(reader, onPoint, interval); });
}

void UsageSampler::stop() {
    if (!worker_.joinable()) {
        return;
    }
    if (worker_.get_id() == std::this_thread::get_id()) {
        throw std::runtime_error("UsageSampler::stop: called on its own thread");
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    worker_.join();
}

void UsageSampler::run(const Reader& reader, const PointHandler& onPoint, std::chrono::milliseconds interval) {
    UsageMeter meter;
    Clock::time_point next = Clock::now();
    for (;;) {
        if (const std::optional<UsageReading> reading = reader()) {
            if (const std::optional<UsagePoint> point = meter.add(*reading)) {
                onPoint(*point);
            }
        }
        next += interval;
        const Clock::time_point now = Clock::now();
        if (next < now) {
            next = now + interval;   // held up (a slow reading, the computer slept): readings missed aren't made up for
        }
        std::unique_lock<std::mutex> lock(mutex_);
        if (wake_.wait_until(lock, next, [this]() { return stopping_; })) {
            return;
        }
    }
}

} // namespace profile
