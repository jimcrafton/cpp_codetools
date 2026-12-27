// sent_keys <log>: writes down simulated (SendInput) keys as Windows gets them, and whether another program's hook
// blocked them. A person's own keys are never written. Ends when <log>.stop exists. See README.md.
#include <windows.h>

#include <cstdio>
#include <share.h>
#include <string>

namespace {

FILE* logFile = nullptr;
HHOOK hook = nullptr;

double milliseconds() {
    LARGE_INTEGER now;
    LARGE_INTEGER frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return 1000.0 * double(now.QuadPart) / double(frequency.QuadPart);
}

LRESULT CALLBACK onKey(int code, WPARAM message, LPARAM data) {
    const KBDLLHOOKSTRUCT key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);   // the next hook may change it
    const double at = milliseconds();
    const LRESULT result = CallNextHookEx(hook, code, message, data);
    if (code == HC_ACTION && (key.flags & LLKHF_INJECTED) != 0) {
        fprintf(logFile, "%.2f HOOK vk=%lx scan=%lx flags=%lx blocked=%d took=%.2f\n", at, key.vkCode, key.scanCode, key.flags,
                result != 0 ? 1 : 0, milliseconds() - at);
    }
    return result;
}

} // namespace

int wmain(int count, wchar_t** arguments) {
    if (count != 2 || (logFile = _wfsopen(arguments[1], L"w", _SH_DENYNO)) == nullptr) {
        printf("sent_keys <log>\n");
        return 2;
    }
    setvbuf(logFile, nullptr, _IOFBF, 1 << 16);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);   // every key on the computer waits for a hook like this
    hook = SetWindowsHookExW(WH_KEYBOARD_LL, onKey, GetModuleHandleW(nullptr), 0);
    if (hook == nullptr) {
        printf("no hook\n");
        return 1;
    }
    const std::wstring stop = std::wstring(arguments[1]) + L".stop";
    SetTimer(nullptr, 1, 500, nullptr);
    MSG message;
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        if (message.message == WM_TIMER) {
            fflush(logFile);
            if (GetFileAttributesW(stop.c_str()) != INVALID_FILE_ATTRIBUTES) {
                break;
            }
        }
    }
    UnhookWindowsHookEx(hook);
    fclose(logFile);
    return 0;
}
