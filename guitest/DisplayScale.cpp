#include "DisplayScale.h"

#include <shellscalingapi.h>

#include <stdexcept>

#pragma comment(lib, "shcore.lib")
#pragma comment(lib, "user32.lib")

namespace guitest {

namespace {

constexpr int kScales[] = { 100, 125, 150, 175, 200, 225, 250, 300, 350, 400, 450, 500 };
constexpr int kScaleCount = static_cast<int>(sizeof(kScales) / sizeof(kScales[0]));

// The undocumented DISPLAYCONFIG_DEVICE_INFO_TYPE values used by Settings.
constexpr int kGetDpiScale = -3;
constexpr int kSetDpiScale = -4;

struct DpiScaleGet {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    INT32 minRel;   // <= 0: how far below the recommended scale the monitor goes
    INT32 curRel;
    INT32 maxRel;
};

struct DpiScaleSet {
    DISPLAYCONFIG_DEVICE_INFO_HEADER header;
    INT32 rel;      // scale index relative to the recommended one
};

template <typename T>
void fill(T& info, int type, const LUID& adapter, UINT32 source) {
    info.header.type = static_cast<DISPLAYCONFIG_DEVICE_INFO_TYPE>(type);
    info.header.size = sizeof(T);
    info.header.adapterId = adapter;
    info.header.id = source;
}

BOOL CALLBACK collect(HMONITOR monitor, HDC, LPRECT, LPARAM param) {
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (!::GetMonitorInfoW(monitor, &mi)) {
        return TRUE;
    }
    MonitorInfo info;
    info.handle = monitor;
    info.deviceName = mi.szDevice;
    info.bounds = mi.rcMonitor;
    info.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    UINT x = 96, y = 96;
    ::GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y);
    info.dpi = x;
    reinterpret_cast<std::vector<MonitorInfo>*>(param)->push_back(info);
    return TRUE;
}

}

std::vector<MonitorInfo> monitors() {
    std::vector<MonitorInfo> found;
    ::EnumDisplayMonitors(nullptr, nullptr, collect, reinterpret_cast<LPARAM>(&found));
    return found;
}

ScopedMonitorScale::ScopedMonitorScale(const std::wstring& deviceName, int percent) {
    UINT32 pathCount = 0, modeCount = 0;
    if (::GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS) {
        throw std::runtime_error("GetDisplayConfigBufferSizes failed");
    }
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
    if (::QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS) {
        throw std::runtime_error("QueryDisplayConfig failed");
    }
    bool found = false;
    for (UINT32 i = 0; i < pathCount && !found; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name = {};
        name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        name.header.size = sizeof(name);
        name.header.adapterId = paths[i].sourceInfo.adapterId;
        name.header.id = paths[i].sourceInfo.id;
        if (::DisplayConfigGetDeviceInfo(&name.header) == ERROR_SUCCESS && deviceName == name.viewGdiDeviceName) {
            adapter_ = paths[i].sourceInfo.adapterId;
            sourceId_ = paths[i].sourceInfo.id;
            found = true;
        }
    }
    if (!found) {
        throw std::runtime_error("no active display path for that monitor");
    }

    DpiScaleGet get = {};
    fill(get, kGetDpiScale, adapter_, sourceId_);
    if (::DisplayConfigGetDeviceInfo(&get.header) != ERROR_SUCCESS) {
        throw std::runtime_error("could not read the monitor's display scale");
    }
    recommendedIndex_ = -get.minRel;
    originalRel_ = get.curRel;
    int originalIndex = recommendedIndex_ + get.curRel;
    if (originalIndex < 0 || originalIndex >= kScaleCount) {
        throw std::runtime_error("the monitor reports an unknown display scale");
    }
    originalPercent_ = kScales[originalIndex];

    int targetIndex = -1;
    for (int i = 0; i < kScaleCount; ++i) {
        if (kScales[i] == percent) {
            targetIndex = i;
        }
    }
    int targetRel = targetIndex - recommendedIndex_;
    if (targetIndex < 0 || targetRel < get.minRel || targetRel > get.maxRel) {
        throw std::runtime_error("the monitor does not support that display scale");
    }
    if (targetRel == get.curRel) {
        return;
    }
    DpiScaleSet set = {};
    fill(set, kSetDpiScale, adapter_, sourceId_);
    set.rel = targetRel;
    if (::DisplayConfigSetDeviceInfo(&set.header) != ERROR_SUCCESS) {
        throw std::runtime_error("could not change the monitor's display scale");
    }
}

ScopedMonitorScale::~ScopedMonitorScale() {
    DpiScaleSet set = {};
    fill(set, kSetDpiScale, adapter_, sourceId_);
    set.rel = originalRel_;
    ::DisplayConfigSetDeviceInfo(&set.header);   // best effort; nothing to do if it fails
}

}
