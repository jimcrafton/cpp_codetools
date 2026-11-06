#pragma once
// Changes a monitor's Windows display scaling (Settings > Display > Scale) for the life of the object and
// puts it back in the destructor. Uses the undocumented DisplayConfig info types -3 / -4 that the Settings
// page itself uses; the real system setting changes, so screens flicker and other windows rescale.
#include <windows.h>

#include <string>
#include <vector>

namespace guitest {

struct MonitorInfo {
    HMONITOR handle = nullptr;
    std::wstring deviceName;   // e.g. \\.\DISPLAY1
    RECT bounds{};             // physical pixels (this process is per-monitor DPI aware)
    bool primary = false;
    UINT dpi = 96;
};

std::vector<MonitorInfo> monitors();

class ScopedMonitorScale {
public:
    // Throws std::runtime_error if the monitor or the scale is unavailable. `percent` must be one of
    // 100,125,150,175,200,225,250,300,350,400,450,500 and within the monitor's supported range.
    ScopedMonitorScale(const std::wstring& deviceName, int percent);
    ~ScopedMonitorScale();
    ScopedMonitorScale(const ScopedMonitorScale&) = delete;
    ScopedMonitorScale& operator=(const ScopedMonitorScale&) = delete;

    int originalPercent() const { return originalPercent_; }

private:
    LUID adapter_{};
    UINT32 sourceId_ = 0;
    int recommendedIndex_ = 0;
    int originalPercent_ = 100;
    int originalRel_ = 0;
};

}
