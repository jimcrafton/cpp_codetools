#include <profile/etlevents.h>
#include <profile/recording.h>

#include "unzip.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <evntcons.h>
#include <evntrace.h>
#include <objbase.h>

#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <type_traits>

namespace profile {

namespace {

// A folder of our own, gone with this object.
class TemporaryFolder {
public:
    TemporaryFolder() {
        GUID id{};
        wchar_t text[40] = {};
        if (FAILED(::CoCreateGuid(&id)) || ::StringFromGUID2(id, text, 40) == 0) {
            throw std::runtime_error("TemporaryFolder::TemporaryFolder: no GUID");
        }
        path_ = std::filesystem::temp_directory_path() / (L"codetools_profile_" + std::wstring(text));
        std::filesystem::create_directory(path_);
    }
    ~TemporaryFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }
    TemporaryFolder(const TemporaryFolder&) = delete;
    TemporaryFolder& operator=(const TemporaryFolder&) = delete;
    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

// TRACEHANDLE is a number, not a pointer.
class OpenedTrace {
public:
    explicit OpenedTrace(EVENT_TRACE_LOGFILEW& file) : handle_(::OpenTraceW(&file)) {}
    ~OpenedTrace() {
        if (ok()) {
            ::CloseTrace(handle_);
        }
    }
    OpenedTrace(const OpenedTrace&) = delete;
    OpenedTrace& operator=(const OpenedTrace&) = delete;
    bool ok() const { return handle_ != INVALID_PROCESSTRACE_HANDLE; }
    TRACEHANDLE handle() const { return handle_; }

private:
    TRACEHANDLE handle_;
};

struct Reading {
    TraceBuilder builder;
    std::size_t used = 0;
    std::size_t damaged = 0;
    bool cachedStacks = false;
    bool not64Bit = false;
    std::exception_ptr error;   // nothing may be thrown through ProcessTrace
};

void WINAPI onEvent(EVENT_RECORD* record) {
    Reading& reading = *static_cast<Reading*>(record->UserContext);
    if (reading.error) {
        return;
    }
    try {
        EtlEvent event;
        event.provider = record->EventHeader.ProviderId.Data1;
        event.opcode = record->EventHeader.EventDescriptor.Opcode;
        event.version = record->EventHeader.EventDescriptor.Version;
        event.time = static_cast<std::uint64_t>(record->EventHeader.TimeStamp.QuadPart);
        event.data = static_cast<const std::uint8_t*>(record->UserData);
        event.size = record->UserDataLength;
        if ((record->EventHeader.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) != 0) {
            reading.not64Bit = true;
            return;
        }
        switch (addEtlEvent(event, reading.builder)) {
        case EtlResult::Used: ++reading.used; break;
        case EtlResult::Damaged: ++reading.damaged; break;
        case EtlResult::CachedStack: reading.cachedStacks = true; break;
        case EtlResult::Ignored: break;
        }
    } catch (...) {
        reading.error = std::current_exception();
    }
}

std::string windowsMessage(DWORD error) {
    return std::system_category().message(static_cast<int>(error));
}

Trace readEtl(const std::filesystem::path& path) {
    Reading reading;
    std::wstring name = path.wstring();
    EVENT_TRACE_LOGFILEW file{};
    file.LogFileName = name.data();
    // The times as they are in the file: a stack names its sample by that number, exactly.
    file.ProcessTraceMode = PROCESS_TRACE_MODE_EVENT_RECORD | PROCESS_TRACE_MODE_RAW_TIMESTAMP;
    file.EventRecordCallback = onEvent;
    file.Context = &reading;
    const OpenedTrace trace(file);
    if (!trace.ok()) {
        throw std::runtime_error("can't read the trace: " + windowsMessage(::GetLastError()));
    }
    TRACEHANDLE handle = trace.handle();
    const ULONG result = ::ProcessTrace(&handle, 1, nullptr, nullptr);
    if (reading.error) {
        std::rethrow_exception(reading.error);
    }
    if (result != ERROR_SUCCESS) {
        throw std::runtime_error("can't read the trace: " + windowsMessage(result));
    }
    if (reading.not64Bit) {
        throw std::runtime_error("the trace is from 32-bit Windows, which isn't supported");
    }
    if (reading.cachedStacks) {
        throw std::runtime_error("the trace stores its stacks in a way that isn't supported yet (cached stacks)");
    }
    if (reading.damaged != 0) {
        throw std::runtime_error("the trace has " + std::to_string(reading.damaged) + " events that can't be read");
    }
    reading.builder.lostEvents(file.LogfileHeader.EventsLost);
    Trace made = reading.builder.finish();
    constexpr ULONG kPerformanceCounter = 1;   // else the times are in 100 ns, or in cycles, which no collector we know uses
    if (file.LogfileHeader.ReservedFlags == kPerformanceCounter && file.LogfileHeader.PerfFreq.QuadPart > 0) {
        made.ticksPerSecond = static_cast<std::uint64_t>(file.LogfileHeader.PerfFreq.QuadPart);
    }
    constexpr std::int64_t kFrom1601To1970 = 11644473600;   // seconds
    const std::int64_t started = file.LogfileHeader.StartTime.QuadPart / 10000000 - kFrom1601To1970;
    made.startedAt = started > 0 ? static_cast<std::uint64_t>(started) : 0;
    return made;
}

} // namespace

Trace readRecording(const std::filesystem::path& file) {
    if (!std::filesystem::is_regular_file(file)) {
        throw std::runtime_error("there is no such file");
    }
    if (::_wcsicmp(file.extension().c_str(), L".etl") == 0) {
        return readEtl(file);
    }
    const TemporaryFolder folder;
    const std::filesystem::path etl = folder.path() / L"trace.etl";
    unzipLargest(file, ".etl", etl);
    return readEtl(etl);
}

} // namespace profile
