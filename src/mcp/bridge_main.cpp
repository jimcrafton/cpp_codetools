// codetools_mcp: what an MCP client starts (stdio). Relays newline-delimited JSON-RPC between stdio and the running codetools
// IDE's pipe, and starts codetools (next to this exe) when none is running.
//   codetools_mcp [--no-launch] [--pipe <name>]
#include "mcp/json.h"
#include "mcp/pipe.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace {

constexpr int kConnectMs = 2000;
constexpr int kStartupMs = 30000;   // codetools loads its window and indexes before it serves
constexpr int kDrainMs = 120000;    // after stdin ends, how long answers still owed are waited for

// Requests (lines with an id) sent minus reply lines received.
std::atomic<int> g_owed{0};

bool isRequest(const std::string& line) {
    json5::document doc;
    return !json5::from_string(line, doc) && doc.is_object() && !mcp::jget(doc, "id").is_null();
}

std::wstring exeFolder() {
    wchar_t path[MAX_PATH] = L"";
    ::GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring folder(path);
    const std::size_t slash = folder.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : folder.substr(0, slash);
}

bool launchIde() {
    const std::wstring folder = exeFolder();
    std::wstring command = L"\"" + folder + L"\\codetools.exe\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // Its own console: stdio here belongs to the MCP client.
    if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, folder.c_str(), &si, &pi)) {
        return false;
    }
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return true;
}

} // namespace

int main(int argc, char** argv) {
    bool launch = true;
    std::wstring name = mcp::userPipeName(L"codetools-mcp");
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--no-launch") {
            launch = false;
        } else if (arg == "--pipe" && i + 1 < argc) {
            const std::string value = argv[++i];
            name = std::wstring(value.begin(), value.end());
        } else {
            std::fprintf(stderr, "codetools_mcp: unknown argument %s\n", arg.c_str());
            return 2;
        }
    }

    if (name.empty()) {
        std::fprintf(stderr, "codetools_mcp: cannot read the user name for the pipe name\n");
        return 1;
    }
    // Only an IDE running as this user, from a codetools.exe (docs/ide-mcp-security.md §1).
    mcp::PipeClient::ConnectOptions options;
    options.serverImageName = L"codetools.exe";
    mcp::PipeClient pipe;
    if (!pipe.connect(name, kConnectMs, options)) {
        // A refused server still owns the name: launching another IDE would not help.
        if (pipe.refused() || !launch || !launchIde() || !pipe.connect(name, kStartupMs, options)) {
            const std::string why = pipe.refused() ? pipe.error() : "codetools is not running and could not be started";
            std::fprintf(stderr, "codetools_mcp: %s\n", why.c_str());
            return 1;
        }
    }

    HANDLE in = ::GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    // The IDE's replies to stdout; ends the process when the IDE goes.
    std::thread replies([&pipe, out]() {
        char buffer[8192];
        std::size_t got = 0;
        while (pipe.read(buffer, sizeof(buffer), got)) {
            for (std::size_t i = 0; i < got; ++i) {
                if (buffer[i] == '\n') {
                    --g_owed;
                }
            }
            DWORD written = 0;
            if (!::WriteFile(out, buffer, static_cast<DWORD>(got), &written, nullptr)) {
                break;
            }
        }
        ::ExitProcess(0);
    });
    replies.detach();

    char buffer[8192];
    DWORD got = 0;
    std::string line;
    while (::ReadFile(in, buffer, sizeof(buffer), &got, nullptr) && got > 0) {
        for (DWORD i = 0; i < got; ++i) {
            if (buffer[i] != '\n') {
                line += buffer[i];
            } else {
                if (isRequest(line)) {
                    ++g_owed;
                }
                line.clear();
            }
        }
        if (!pipe.write(buffer, got)) {
            return 1;
        }
    }
    // Input ended: wait for the answers still owed before hanging up (the reply thread exits the process if the IDE goes).
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kDrainMs);
    while (g_owed.load() > 0 && std::chrono::steady_clock::now() < deadline) {
        ::Sleep(20);
    }
    pipe.close();
    return 0;
}
