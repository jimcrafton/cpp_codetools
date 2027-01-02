#include <profile/machine.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <filesystem>

namespace profile {

std::string thisMachine() {
    wchar_t name[128] = {};
    DWORD size = sizeof(name) - sizeof(wchar_t);
    ::RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString", RRF_RT_REG_SZ, nullptr, name, &size);
    std::string text = std::filesystem::path(name).u8string();
    text.erase(text.find_last_not_of(' ') + 1);
    return text + ", " + std::to_string(::GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)) + " threads";
}

} // namespace profile
