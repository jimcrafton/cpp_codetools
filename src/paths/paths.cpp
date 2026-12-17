#include "paths/paths.h"

#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <cctype>
#include <cwctype>
#include <filesystem>

namespace paths {

namespace {

DriveTypeFunction gDriveType = nullptr;
TouchObserver gTouch = nullptr;

void touched(const std::wstring& path) {
    if (gTouch != nullptr) {
        gTouch(path);
    }
}

unsigned realDriveType(wchar_t letter) {
    const wchar_t root[] = {letter, L':', L'\\', L'\0'};
    return ::GetDriveTypeW(root);
}

unsigned driveType(wchar_t letter) {
    return gDriveType != nullptr ? gDriveType(letter) : realDriveType(letter);
}

bool startsWith(const std::wstring& text, const std::wstring& prefix) {
    return text.size() >= prefix.size() && std::equal(prefix.begin(), prefix.end(), text.begin(), [](wchar_t a, wchar_t b) {
               return std::towlower(a) == std::towlower(b);
           });
}

// X:\...
bool isDrivePath(const std::wstring& text) {
    return text.size() >= 3 && std::iswalpha(text[0]) && text[1] == L':' && text[2] == L'\\';
}

std::wstring normal(const std::wstring& text) {
    std::wstring out = std::filesystem::path(text).lexically_normal().wstring();
    std::replace(out.begin(), out.end(), L'/', L'\\');
    return out;
}

// The kind from the text alone; `path` gets the normal form (drive paths without \\?\, UNC as \\server\...).
PathKind lexical(std::wstring text, std::wstring& path) {
    path.clear();
    if (text.empty()) {
        return PathKind::Empty;
    }
    if (text.find(L"://") != std::wstring::npos) {
        return PathKind::Url;
    }
    std::replace(text.begin(), text.end(), L'/', L'\\');
    if (startsWith(text, L"\\\\?\\UNC\\") || startsWith(text, L"\\??\\UNC\\")) {
        path = normal(L"\\\\" + text.substr(8));
        return PathKind::Unc;
    }
    if (startsWith(text, L"\\\\?\\") || startsWith(text, L"\\??\\")) {
        const std::wstring rest = text.substr(4);
        if (!isDrivePath(rest)) {
            path = text;
            return PathKind::Device;
        }
        text = rest;
    } else if (startsWith(text, L"\\\\.\\")) {
        path = text;
        return PathKind::Device;
    } else if (startsWith(text, L"\\\\")) {
        path = normal(text);
        return PathKind::Unc;
    }
    if (!isDrivePath(text)) {
        return PathKind::Relative;
    }
    path = normal(text);
    path[0] = static_cast<wchar_t>(std::towupper(path[0]));
    return driveType(path[0]) == DRIVE_REMOTE ? PathKind::RemoteDrive : PathKind::LocalDrive;
}

// FSCTL_GET_REPARSE_POINT's buffer (REPARSE_DATA_BUFFER is a driver-kit type).
struct ReparseData {
    ULONG tag;
    USHORT dataLength;
    USHORT reserved;
    USHORT substituteOffset;
    USHORT substituteLength;
    USHORT printOffset;
    USHORT printLength;
    // Symlinks have a ULONG of flags here; junctions start the names.

    static constexpr ULONG kSymlinkRelative = 1;   // SYMLINK_FLAG_RELATIVE
};

enum class Link { None, Target, Unreadable };

// What the reparse point at `path` (whose parent is `parent`) leads to, read without following it.
Link readLink(const std::wstring& path, const std::wstring& parent, std::wstring& target) {
    touched(path);
    HANDLE handle = ::CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                  OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        return Link::Unreadable;
    }
    std::vector<unsigned char> buffer(MAXIMUM_REPARSE_DATA_BUFFER_SIZE);
    DWORD got = 0;
    const BOOL ok = ::DeviceIoControl(handle, FSCTL_GET_REPARSE_POINT, nullptr, 0, buffer.data(), static_cast<DWORD>(buffer.size()), &got, nullptr);
    ::CloseHandle(handle);
    if (!ok || got < sizeof(ReparseData)) {
        return Link::Unreadable;
    }
    const auto* data = reinterpret_cast<const ReparseData*>(buffer.data());
    if (!IsReparseTagNameSurrogate(data->tag)) {
        return Link::None;   // a placeholder (cloud files, dedup): the path itself, not a link
    }
    std::size_t names = sizeof(ReparseData);
    ULONG flags = 0;
    if (data->tag == IO_REPARSE_TAG_SYMLINK) {
        if (got < names + sizeof(ULONG)) {
            return Link::Unreadable;
        }
        flags = *reinterpret_cast<const ULONG*>(buffer.data() + names);
        names += sizeof(ULONG);
    } else if (data->tag != IO_REPARSE_TAG_MOUNT_POINT) {
        return Link::Unreadable;   // another kind of link: where it goes is unknown
    }
    if (names + data->substituteOffset + data->substituteLength > got) {
        return Link::Unreadable;
    }
    target.assign(reinterpret_cast<const wchar_t*>(buffer.data() + names + data->substituteOffset), data->substituteLength / sizeof(wchar_t));
    if ((flags & ReparseData::kSymlinkRelative) != 0) {
        target = parent + L"\\" + target;
    }
    return Link::Target;
}

// A LocalDrive path: walks its existing parts from the root and follows each link's target, without opening anything
// through a link. `target` gets where it leads.
PathKind resolve(const std::wstring& path, std::wstring& target, int links) {
    std::vector<std::wstring> parts;
    for (std::size_t start = 3; start < path.size();) {
        const std::size_t slash = path.find(L'\\', start);
        const std::size_t end = slash == std::wstring::npos ? path.size() : slash;
        if (end > start) {
            parts.push_back(path.substr(start, end - start));
        }
        start = end + 1;
    }
    std::wstring current = path.substr(0, 3);
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const std::wstring next = (current.back() == L'\\' ? current : current + L"\\") + parts[i];
        touched(next);
        const DWORD attributes = ::GetFileAttributesW(next.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES) {
            break;   // the rest doesn't exist: nothing more to follow
        }
        if ((attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
            std::wstring linked;
            const Link link = readLink(next, current, linked);
            if (link == Link::Unreadable || links >= CheckedPath::kMaxLinks) {
                target = next;
                return PathKind::Device;
            }
            if (link == Link::Target) {
                for (std::size_t j = i + 1; j < parts.size(); ++j) {
                    linked += L"\\" + parts[j];
                }
                std::wstring linkedPath;
                const PathKind kind = lexical(linked, linkedPath);
                if (kind == PathKind::LocalDrive) {
                    return resolve(linkedPath, target, links + 1);
                }
                target = linkedPath;
                return kind == PathKind::Relative || kind == PathKind::Empty ? PathKind::Device : kind;
            }
        }
        current = next;
    }
    target = path;
    return PathKind::LocalDrive;
}

std::wstring wide(const std::string& text) {
    try {
        return std::filesystem::u8path(text).wstring();
    } catch (const std::exception&) {
        return L"?";   // not UTF-8: a relative name, so not local
    }
}

std::string trim(const std::string& text) {
    const std::size_t first = text.find_first_not_of(" \t");
    const std::size_t last = text.find_last_not_of(" \t");
    return first == std::string::npos ? std::string() : text.substr(first, last - first + 1);
}

std::vector<std::string> split(const std::string& text, char separator) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    for (std::size_t at = text.find(separator); at != std::string::npos; at = text.find(separator, start)) {
        parts.push_back(text.substr(start, at - start));
        start = at + 1;
    }
    parts.push_back(text.substr(start));
    return parts;
}

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool microsoftServer(std::string text) {
    text = lower(text);
    while (!text.empty() && text.back() == '/') {
        text.pop_back();
    }
    return text == "https://msdl.microsoft.com/download/symbols";
}

} // namespace

const char* kindName(PathKind kind) {
    switch (kind) {
    case PathKind::LocalDrive:
        return "local drive";
    case PathKind::RemoteDrive:
        return "network drive";
    case PathKind::Unc:
        return "network share";
    case PathKind::Device:
        return "device";
    case PathKind::Url:
        return "URL";
    case PathKind::Relative:
        return "relative";
    case PathKind::Empty:
        return "empty";
    }
    return "?";
}

CheckedPath::CheckedPath(std::wstring text, std::wstring target, PathKind kind)
    : text_(std::move(text)), target_(std::move(target)), kind_(kind) {}

CheckedPath CheckedPath::check(std::wstring text) {
    std::wstring path;
    PathKind kind = lexical(text, path);
    std::wstring target = path;
    if (kind == PathKind::LocalDrive) {
        kind = resolve(path, target, 0);
    }
    return CheckedPath(std::move(text), std::move(target), kind);
}

bool isUnder(const std::wstring& path, const std::wstring& folder) {
    const auto key = [](const std::wstring& p) {
        std::wstring text = std::filesystem::path(p).lexically_normal().generic_wstring();
        std::transform(text.begin(), text.end(), text.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        while (text.size() > 1 && text.back() == L'/' && text[text.size() - 2] != L':') {   // keep "c:/"
            text.pop_back();
        }
        return text;
    };
    if (path.empty() || folder.empty()) {
        return false;
    }
    const std::wstring inner = key(path);
    const std::wstring outer = key(folder);
    if (!std::filesystem::path(inner).is_absolute() || !std::filesystem::path(outer).is_absolute()) {
        return false;
    }
    return inner == outer || (inner.size() > outer.size() && inner.compare(0, outer.size(), outer) == 0 &&
                              (outer.back() == L'/' || inner[outer.size()] == L'/'));
}

bool isUnder(const CheckedPath& path, const CheckedPath& folder) {
    const auto onDisk = [](PathKind kind) {
        return kind == PathKind::LocalDrive || kind == PathKind::RemoteDrive || kind == PathKind::Unc;
    };
    if (!onDisk(path.kind()) || !onDisk(folder.kind())) {
        return false;
    }
    return isUnder(path.target(), folder.target());
}

LocalPath::LocalPath(std::wstring text) : text_(std::move(text)) {}

std::optional<LocalPath> LocalPath::from(const CheckedPath& path) {
    if (!path.isLocal()) {
        return std::nullopt;
    }
    return LocalPath(path.target());
}

SymbolPath SymbolPath::parse(const std::string& text) {
    SymbolPath out;
    out.text_ = text;
    for (const std::string& raw : split(text, ';')) {
        const std::string element = trim(raw);
        if (element.empty()) {
            continue;
        }
        if (element.find('*') == std::string::npos) {
            if (!CheckedPath::check(wide(element)).isLocal()) {
                out.remote_.push_back(element);
            }
            continue;
        }
        const std::vector<std::string> parts = split(element, '*');
        const std::string kind = lower(trim(parts.front()));
        if (kind != "srv" && kind != "cache") {
            out.remote_.push_back(element);   // symsrv*<dll>*...: another symbol server
            continue;
        }
        for (std::size_t i = 1; i < parts.size(); ++i) {
            const std::string part = trim(parts[i]);
            if (!part.empty() && !microsoftServer(part) && !CheckedPath::check(wide(part)).isLocal()) {
                out.remote_.push_back(part);
            }
        }
    }
    return out;
}

TouchObserver setTouchObserver(TouchObserver observer) {
    const TouchObserver previous = gTouch;
    gTouch = observer;
    return previous;
}

DriveTypeFunction setDriveTypeFunction(DriveTypeFunction function) {
    const DriveTypeFunction previous = gDriveType;
    gDriveType = function;
    return previous;
}

} // namespace paths
