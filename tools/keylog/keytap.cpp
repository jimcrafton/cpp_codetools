// Loaded into the watched program by key_watch's thread hooks: writes down each keyboard message its window thread
// takes off its queue (or only looks at), and the calls that took it. See README.md.
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <share.h>

// Shared by every process the DLL is loaded into.
#pragma data_seg(".shared")
wchar_t logPath[MAX_PATH] = L"";
#pragma data_seg()
#pragma comment(linker, "/SECTION:.shared,RWS")

namespace {

FILE* logFile() {
    static FILE* file = _wfsopen(logPath, L"ab", _SH_DENYNO);
    return file;
}

double milliseconds() {
    LARGE_INTEGER now;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return 1000.0 * double(now.QuadPart) / double(frequency.QuadPart);
}

// " module+offset" for each caller, innermost first.
void writeStack(FILE* file) {
    void* frames[30];
    const USHORT count = CaptureStackBackTrace(2, 30, frames, nullptr);
    for (USHORT i = 0; i < count; ++i) {
        HMODULE module = nullptr;
        char path[MAX_PATH] = "?";
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           static_cast<LPCSTR>(frames[i]), &module);
        if (module != nullptr) {
            GetModuleFileNameA(module, path, MAX_PATH);
        }
        const char* slash = strrchr(path, '\\');
        fprintf(file, " %s+%llx", slash != nullptr ? slash + 1 : path,
                static_cast<unsigned long long>(static_cast<char*>(frames[i]) - reinterpret_cast<char*>(module)));
    }
}

} // namespace

extern "C" __declspec(dllexport) void setLogPath(const wchar_t* path) {
    wcscpy_s(logPath, path);
}

// WH_GETMESSAGE: "<pid> <ms> G take|look <message> <wParam> <lParam> t<sent at> q<queue status> <stack>"
extern "C" __declspec(dllexport) LRESULT CALLBACK onGetMessage(int code, WPARAM removed, LPARAM data) {
    const MSG* message = reinterpret_cast<const MSG*>(data);
    if (code == HC_ACTION && message->message >= WM_KEYFIRST && message->message <= WM_KEYLAST && logFile() != nullptr) {
        fprintf(logFile(), "%lu %.3f G %s %x %llx %llx t%lu q%lx", GetCurrentProcessId(), milliseconds(),
                removed == PM_REMOVE ? "take" : "look", message->message, static_cast<unsigned long long>(message->wParam),
                static_cast<unsigned long long>(message->lParam), message->time, GetQueueStatus(0));
        if (removed == PM_REMOVE) {
            writeStack(logFile());
        }
        fputc('\n', logFile());
        fflush(logFile());
    }
    return CallNextHookEx(nullptr, code, removed, data);
}

// WH_KEYBOARD: "<pid> <ms> K take|look <virtual key> <lParam> <stack>"
extern "C" __declspec(dllexport) LRESULT CALLBACK onKeyboard(int code, WPARAM key, LPARAM data) {
    if (code >= 0 && logFile() != nullptr) {
        fprintf(logFile(), "%lu %.3f K %s %llx %llx", GetCurrentProcessId(), milliseconds(), code == HC_ACTION ? "take" : "look",
                static_cast<unsigned long long>(key), static_cast<unsigned long long>(data));
        if (code == HC_ACTION) {
            writeStack(logFile());
        }
        fputc('\n', logFile());
        fflush(logFile());
    }
    return CallNextHookEx(nullptr, code, key, data);
}
