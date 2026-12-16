#include "dbg/codeview.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <vector>

namespace dbg {

namespace {

constexpr uint32_t kMaxDebugEntries = 32;
constexpr uint32_t kRsdsHeader = 24;   // 'RSDS', GUID, age
constexpr uint32_t kMaxPath = 4096;

template <typename T>
bool readAt(const ImageReader& read, uint64_t rva, T& out) {
    return read(rva, &out, sizeof out);
}

} // namespace

std::string recordedPdbPath(const ImageReader& read) {
    IMAGE_DOS_HEADER dos = {};
    if (!readAt(read, 0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0) {
        return {};
    }
    DWORD signature = 0;
    IMAGE_FILE_HEADER file = {};
    const uint64_t nt = static_cast<uint64_t>(dos.e_lfanew);
    if (!readAt(read, nt, signature) || signature != IMAGE_NT_SIGNATURE || !readAt(read, nt + sizeof signature, file)) {
        return {};
    }
    const uint64_t optional = nt + sizeof signature + sizeof file;
    WORD magic = 0;
    if (!readAt(read, optional, magic)) {
        return {};
    }
    IMAGE_DATA_DIRECTORY directory = {};
    if (magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        IMAGE_OPTIONAL_HEADER64 header = {};
        if (file.SizeOfOptionalHeader < sizeof header || !readAt(read, optional, header) ||
            header.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_DEBUG) {
            return {};
        }
        directory = header.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    } else if (magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        IMAGE_OPTIONAL_HEADER32 header = {};
        if (file.SizeOfOptionalHeader < sizeof header || !readAt(read, optional, header) ||
            header.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_DEBUG) {
            return {};
        }
        directory = header.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    } else {
        return {};
    }
    const uint32_t entries = (std::min<uint32_t>)(directory.Size / sizeof(IMAGE_DEBUG_DIRECTORY), kMaxDebugEntries);
    for (uint32_t i = 0; i < entries; ++i) {
        IMAGE_DEBUG_DIRECTORY entry = {};
        if (!readAt(read, directory.VirtualAddress + uint64_t(i) * sizeof entry, entry)) {
            return {};
        }
        if (entry.Type != IMAGE_DEBUG_TYPE_CODEVIEW || entry.AddressOfRawData == 0 || entry.SizeOfData <= kRsdsHeader) {
            continue;
        }
        const uint32_t size = (std::min<uint32_t>)(entry.SizeOfData, kRsdsHeader + kMaxPath);
        std::vector<char> data(size);
        if (!read(entry.AddressOfRawData, data.data(), size) || std::memcmp(data.data(), "RSDS", 4) != 0) {
            continue;
        }
        std::string path(data.data() + kRsdsHeader, size - kRsdsHeader);
        const std::size_t end = path.find('\0');
        if (end == std::string::npos) {
            continue;   // no terminator in range
        }
        path.resize(end);
        return path;
    }
    return {};
}

} // namespace dbg
