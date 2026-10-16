#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

// Global, like the other host callbacks (HostEditorBridge.h): it is part of the DLL's C ABI.
// path is only valid for the duration of the call - the host copies it before returning. line and
// column are 1-based, the column in UTF-16 units (what VS's text buffers count in, once it takes
// away the 1).
typedef void(__stdcall* HostOpenLocationCallback)(const wchar_t* path, std::size_t pathLength,
                                                  std::uint64_t line, std::uint64_t column);

// What an open asks the editor to highlight once it lands (only an editor that can show one does).
enum class HostMark : std::uint64_t
{
    Lines = 1,   // the lines line..endLine (1-based, inclusive)
    Span = 2,    // the exact text line:column .. endLine:endColumn (the end just past the last character)
};

// The same, plus a highlight; endColumn is only meaningful for HostMark::Span.
typedef void(__stdcall* HostOpenRangeCallback)(const wchar_t* path, std::size_t pathLength,
                                               std::uint64_t line, std::uint64_t column, std::uint64_t endLine,
                                               std::uint64_t endColumn, std::uint64_t mark);

namespace CodeToolsVsix
{
    // Where a native editor sends "open this file in an editor, at this line" when it is hosted in VS
    // (the Designer's Open in editor on a controller header problem): the managed host registers a
    // callback in the HostServices table (NativeEditControl_SetHost), and open() calls it. A fire-and-forget
    // request, like every call from the edit thread out to the host - the callback must return at once
    // and do the real work on VS's UI thread (see HostDocumentEditor.cs for why). With no host connected
    // (the testharness) open() reports false, and the caller falls back to something else.
    class HostLocationOpener
    {
    public:
        static HostLocationOpener& instance();

        // Null disconnects. From the host's own init thread.
        void setCallback(HostOpenLocationCallback callback) { callback_ = callback; }
        void setRangeCallback(HostOpenRangeCallback callback) { rangeCallback_ = callback; }
        bool connected() const { return callback_.load() != nullptr; }

        // Asks the host to open path at line:column, and to highlight what `mark` says - line..endLine, or the
        // exact text (a host without the range callback just opens). False if no host is connected; true means
        // the request went out, not that the file opened.
        bool open(const std::wstring& path, std::size_t line, std::size_t column, std::size_t endLine = 0,
                  std::size_t endColumn = 0, std::uint64_t mark = 0) const;

    private:
        std::atomic<HostOpenLocationCallback> callback_{ nullptr };
        std::atomic<HostOpenRangeCallback> rangeCallback_{ nullptr };
    };
}
