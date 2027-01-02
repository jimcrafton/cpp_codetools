#include "build/fileusers.h"

#include "text.h"

#include <windows.h>

#include <RestartManager.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <regex>
#include <system_error>

namespace build {

namespace {

// A Restart Manager session, which only asks: nothing is ever shut down with it.
class RestartSession {
public:
    RestartSession() {
        wchar_t key[CCH_RM_SESSION_KEY + 1] = {};
        open_ = ::RmStartSession(&handle_, 0, key) == ERROR_SUCCESS;
    }
    ~RestartSession() {
        if (open_) {
            ::RmEndSession(handle_);
        }
    }
    RestartSession(const RestartSession&) = delete;
    RestartSession& operator=(const RestartSession&) = delete;

    bool open() const { return open_; }
    DWORD get() const { return handle_; }

private:
    DWORD handle_ = 0;
    bool open_ = false;
};

struct CloseProcess {
    void operator()(void* handle) const { ::CloseHandle(handle); }
};

std::string programName(const RM_PROCESS_INFO& info) {
    const std::unique_ptr<void, CloseProcess> process(::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, info.Process.dwProcessId));
    std::wstring path(32768, L'\0');
    DWORD length = static_cast<DWORD>(path.size());
    if (process && ::QueryFullProcessImageNameW(process.get(), 0, path.data(), &length)) {
        path.resize(length);
        return text::narrow(path.substr(path.find_last_of(L'\\') + 1));
    }
    return text::narrow(info.strAppName);
}

// The file the tool says it couldn't write.
std::optional<std::string> unwrittenFile(const Diagnostic& problem) {
    static const std::regex quoted("'([^']+)'");
    static const std::regex forWriting("cannot open (.+) for writing");   // LNK1168, without quotes
    const bool linker = problem.code == "LNK1104" || problem.code == "LNK1168" || problem.code == "LNK1201";
    if (problem.severity != Severity::Error || !(linker || text::lower(problem.message).find("permission denied") != std::string::npos)) {
        return std::nullopt;
    }
    std::smatch m;
    if (std::regex_search(problem.message, m, quoted) || std::regex_search(problem.message, m, forWriting)) {
        return text::trim(m[1].str());
    }
    return std::nullopt;
}

} // namespace

std::vector<FileUser> usersOf(const std::filesystem::path& file) {
    std::vector<FileUser> users;
    const RestartSession session;
    const std::wstring name = std::filesystem::path(file).make_preferred().wstring();
    LPCWSTR names[] = { name.c_str() };
    if (!session.open() || ::RmRegisterResources(session.get(), 1, names, 0, nullptr, 0, nullptr) != ERROR_SUCCESS) {
        return users;
    }
    std::vector<RM_PROCESS_INFO> found(8);
    for (int tries = 0; tries < 4; ++tries) {   // more may have started since the size was asked
        UINT needed = 0;
        UINT count = static_cast<UINT>(found.size());
        DWORD reasons = RmRebootReasonNone;
        const DWORD result = ::RmGetList(session.get(), &needed, &count, found.data(), &reasons);
        if (result == ERROR_MORE_DATA) {
            found.resize(static_cast<std::size_t>(needed) + 4);
            continue;
        }
        if (result == ERROR_SUCCESS) {
            for (UINT i = 0; i < count; ++i) {
                users.push_back({ found[i].Process.dwProcessId, programName(found[i]) });
            }
        }
        break;
    }
    return users;
}

std::string whyNotWritten(const Diagnostic& problem, const std::vector<std::filesystem::path>& folders) {
    const std::optional<std::string> name = unwrittenFile(problem);
    if (!name) {
        return {};
    }
    std::error_code ec;
    std::filesystem::path file = std::filesystem::u8path(*name);
    for (std::size_t i = 0; file.is_relative() && i < folders.size(); ++i) {
        if (!folders[i].empty() && std::filesystem::is_regular_file(folders[i] / file, ec)) {
            file = folders[i] / file;
        }
    }
    if (file.is_relative() || !std::filesystem::is_regular_file(file, ec)) {
        return {};   // not there at all: the tool's own words say it
    }
    const std::vector<FileUser> users = usersOf(file);
    if (users.empty()) {
        return {};
    }
    const std::string shown = file.filename().u8string();
    std::string by;
    for (const FileUser& user : users) {
        if (user.pid == ::GetCurrentProcessId()) {
            return shown + " is in use by this codetools window: close it and build from another copy of codetools, or build another preset";
        }
        by += (by.empty() ? "" : ", ") + user.name + " (process " + std::to_string(user.pid) + ")";
    }
    return shown + " is in use by " + by + ": end it and build again";
}

} // namespace build
