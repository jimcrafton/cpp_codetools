#include <profile/pdbsymbols.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <stdexcept>
#include <system_error>

namespace profile {

namespace {

bool onDriveLetter(const std::string& path) {
    const char letter = path.empty() ? '\0' : path[0];
    return path.size() > 3 && ((letter >= 'a' && letter <= 'z') || (letter >= 'A' && letter <= 'Z')) && path[1] == ':' && path[2] == '\\';
}

// "\Device\HarddiskVolume3\folder\a.dll" as "C:\folder\a.dll"; empty when no drive letter is that device.
std::filesystem::path withDriveLetter(const std::string& devicePath) {
    const std::wstring path = std::filesystem::u8path(devicePath).wstring();
    for (wchar_t letter = L'A'; letter <= L'Z'; ++letter) {
        const wchar_t drive[] = {letter, L':', L'\0'};
        wchar_t device[512] = {};
        if (::QueryDosDeviceW(drive, device, 512) == 0) {
            continue;
        }
        const std::wstring start = std::wstring(device) + L"\\";
        if (start.rfind(L"\\Device\\HarddiskVolume", 0) == 0 && path.compare(0, start.size(), start) == 0) {
            return std::wstring(drive) + L"\\" + path.substr(start.size());
        }
    }
    return {};
}

} // namespace

PdbSymbols::PdbSymbols(std::vector<std::filesystem::path> folders) : folders_(std::move(folders)) {}

std::vector<Location> PdbSymbols::at(const Module& module, std::uint64_t offset) {
    PdbFile* const file = fileFor(module);
    if (file == nullptr || offset > 0xFFFFFFFFu) {
        return {};
    }
    return file->at(static_cast<std::uint32_t>(offset));
}

Checksum PdbSymbols::checksum(const Module& module, const std::string& file) {
    PdbFile* const pdb = fileFor(module);
    return pdb == nullptr ? Checksum{} : pdb->checksum(file);
}

PdbFile* PdbSymbols::fileFor(const Module& module) {
    if (!module.hasPdb) {
        return nullptr;
    }
    const auto [found, added] = files_.try_emplace({module.pdb.guid, module.pdbPath});
    if (added) {
        found->second = find(module);
    }
    return found->second.get();
}

std::unique_ptr<PdbFile> PdbSymbols::find(const Module& module) {
    const std::filesystem::path name = std::filesystem::u8path(module.pdbPath).filename();
    std::vector<std::filesystem::path> places;
    for (const std::filesystem::path& folder : folders_) {
        places.push_back(folder / name);
    }
    if (onDriveLetter(module.pdbPath)) {
        places.push_back(std::filesystem::u8path(module.pdbPath));
    }
    const std::filesystem::path binary = withDriveLetter(module.path);
    if (!binary.empty()) {
        places.push_back(binary.parent_path() / name);
    }
    std::vector<std::string> problems;
    for (const std::filesystem::path& place : places) {
        std::error_code ignored;
        if (!std::filesystem::is_regular_file(place, ignored)) {
            continue;
        }
        try {
            std::unique_ptr<PdbFile> file = openPdb(place);
            if (file->id().guid == module.pdb.guid) {
                return file;   // not the age: an incremental link raises it in one of the two files only
            }
            problems.push_back(place.u8string() + " doesn't match " + module.name() + ": it is from another build");
        } catch (const std::exception& e) {
            problems.push_back(place.u8string() + " can't be read: " + e.what());
        }
    }
    problems_.insert(problems_.end(), problems.begin(), problems.end());
    return nullptr;
}

} // namespace profile
