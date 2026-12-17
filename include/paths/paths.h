// paths: what a path really leads to (a local drive, a mapped network drive, a \\server share, a device, a URL), worked
// out before anything opens it (docs/ide-mcp-security.md §2). A \\server path, or a link that leads to one, makes
// Windows send the user's NTLM credentials to that host. Operations that would touch such a path take these types, not
// strings, so every caller has had to check. std-only header; Win32 stays in the .cpp.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace paths {

enum class PathKind {
    LocalDrive,    // X:\... on a drive that is not a network drive (\\?\X:\... too)
    RemoteDrive,   // a drive letter mapped to a share
    Unc,           // \\server\share, \\?\UNC\..., \??\UNC\...
    Device,        // \\.\..., other \\?\ and \??\ forms, and links whose target can't be read
    Url,           // anything with "://"
    Relative,
    Empty
};

const char* kindName(PathKind kind);

// A path and its kind, fixed when it is built. check() is the only way to get one.
class CheckedPath {
public:
    static constexpr int kMaxLinks = 32;   // a longer chain of links is classified as Device

    // Links (symlinks and junctions) in the part of the path that exists are read, never opened through, and the path
    // is classified by where they lead: C:\syms -> \\server\share is Unc. Nothing on a network is touched.
    static CheckedPath check(std::wstring text);

    PathKind kind() const { return kind_; }
    bool isLocal() const { return kind_ == PathKind::LocalDrive; }
    // As given.
    const std::wstring& str() const { return text_; }
    operator const std::wstring&() const { return text_; }
    // Where it leads: links replaced, "." and ".." resolved, backslashes. Empty for Url, Relative and Empty.
    const std::wstring& target() const { return target_; }

private:
    CheckedPath(std::wstring text, std::wstring target, PathKind kind);

    std::wstring text_;
    std::wstring target_;
    PathKind kind_;
};

// `path` is `folder` or inside it. Lexical: ".." is resolved, case and separators ignored, links are not followed. False
// unless both are absolute.
bool isUnder(const std::wstring& path, const std::wstring& folder);
// isUnder on where both really lead (their target()). False unless both are on disk (LocalDrive, RemoteDrive, Unc).
bool isUnder(const CheckedPath& path, const CheckedPath& folder);

// A path known to be on a local drive; only from() makes one. It holds where the path led when it was checked
// (CheckedPath::target()), not the text given, so a link changed after the check can't redirect it.
class LocalPath {
public:
    static std::optional<LocalPath> from(const CheckedPath& path);

    const std::wstring& str() const { return text_; }
    operator const std::wstring&() const { return text_; }

private:
    explicit LocalPath(std::wstring text);

    std::wstring text_;
};

// A dbgeng symbol path: ';'-separated elements. A plain element is a folder; srv*... and cache*... elements are split on
// '*' and each part is checked (an empty part, the default cache, is fine). Local means every folder is a LocalDrive
// and the only server is https://msdl.microsoft.com/download/symbols. symsrv*<dll>*... and any other server are not.
class SymbolPath {
public:
    SymbolPath() = default;   // empty: the engine's default
    static SymbolPath parse(const std::string& text);

    bool isLocal() const { return remote_.empty(); }
    bool empty() const { return text_.empty(); }
    // The elements or parts that are not local, for the user's question and error messages.
    const std::vector<std::string>& remoteParts() const { return remote_; }
    // UTF-8, as given.
    const std::string& str() const { return text_; }

private:
    std::string text_;
    std::vector<std::string> remote_;
};

// The drive type lookup (a GetDriveTypeW value for "X:\"), replaceable so tests can fake a mapped drive. Returns the
// previous function; null restores the real one.
using DriveTypeFunction = unsigned (*)(wchar_t letter);
DriveTypeFunction setDriveTypeFunction(DriveTypeFunction function);

// Tests: called with each path check() asks the filesystem about (attributes, link targets). Returns the previous one.
using TouchObserver = void (*)(const std::wstring& path);
TouchObserver setTouchObserver(TouchObserver observer);

} // namespace paths
