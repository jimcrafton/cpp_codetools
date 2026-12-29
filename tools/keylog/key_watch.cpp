// key_watch <exe name> <log>: puts keytap.dll's hooks on the window thread of each such process as it appears.
// Ends when <log>.stop exists. See README.md.
#include <windows.h>

#include <cstdio>
#include <map>
#include <string>
#include <utility>

namespace {

struct Watched {
    std::wstring exeName;
    std::map<std::pair<DWORD, DWORD>, bool> threads;   // (process, thread): hooked. Windows reuses thread ids.
};

BOOL CALLBACK addWindow(HWND window, LPARAM data) {
    Watched& watched = *reinterpret_cast<Watched*>(data);
    DWORD process = 0;
    const DWORD thread = GetWindowThreadProcessId(window, &process);
    if (!IsWindowVisible(window) || watched.threads.count({ process, thread }) != 0) {
        return TRUE;
    }
    if (HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process)) {
        wchar_t path[MAX_PATH];
        DWORD length = MAX_PATH;
        if (QueryFullProcessImageNameW(handle, 0, path, &length)) {
            const wchar_t* slash = wcsrchr(path, L'\\');
            if (slash != nullptr && watched.exeName == slash + 1) {
                watched.threads[{ process, thread }] = false;
            }
        }
        CloseHandle(handle);
    }
    return TRUE;
}

} // namespace

int wmain(int count, wchar_t** arguments) {
    if (count != 3) {
        printf("key_watch <exe name> <log>\n");
        return 2;
    }
    HMODULE tap = LoadLibraryW(L"keytap.dll");
    if (tap == nullptr) {
        printf("no keytap.dll\n");
        return 1;
    }
    reinterpret_cast<void (*)(const wchar_t*)>(GetProcAddress(tap, "setLogPath"))(arguments[2]);
    const auto onGetMessage = reinterpret_cast<HOOKPROC>(GetProcAddress(tap, "onGetMessage"));
    const auto onKeyboard = reinterpret_cast<HOOKPROC>(GetProcAddress(tap, "onKeyboard"));
    const std::wstring stop = std::wstring(arguments[2]) + L".stop";
    Watched watched{ arguments[1], {} };
    int hooked = 0;
    while (GetFileAttributesW(stop.c_str()) == INVALID_FILE_ATTRIBUTES) {
        EnumWindows(addWindow, reinterpret_cast<LPARAM>(&watched));
        for (auto& entry : watched.threads) {
            if (!entry.second) {
                const DWORD thread = entry.first.second;
                const bool both = SetWindowsHookExW(WH_GETMESSAGE, onGetMessage, tap, thread) != nullptr &&
                                  SetWindowsHookExW(WH_KEYBOARD, onKeyboard, tap, thread) != nullptr;
                entry.second = true;
                if (both) {
                    ++hooked;
                } else {
                    printf("thread %lu: no hook\n", thread);
                }
            }
        }
        Sleep(25);
    }
    printf("watched %d windows' threads\n", hooked);   // the hooks go with this process
    return 0;
}
