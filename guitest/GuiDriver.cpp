#include "GuiDriver.h"

#include <dwmapi.h>
#include <psapi.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <thread>

namespace guitest {

namespace {

// Pixel coordinates from newui are physical, so this process must be per-monitor DPI aware too.
struct DpiAwareness {
    DpiAwareness() { ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); }
};
const DpiAwareness dpiAwareness;

void appendUtf8(std::string& out, unsigned code) {
    if (code < 0x80) {
        out += static_cast<char>(code);
    } else if (code < 0x800) {
        out += static_cast<char>(0xC0 | (code >> 6));
        out += static_cast<char>(0x80 | (code & 0x3F));
    } else {
        out += static_cast<char>(0xE0 | (code >> 12));
        out += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (code & 0x3F));
    }
}

std::wstring widen(const std::string& text) {
    if (text.empty()) {
        return std::wstring();
    }
    int length = ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(length), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), wide.data(), length);
    return wide;
}

std::string quoteJson(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        if (c == '"' || c == '\\') {
            out += '\\';
        }
        out += c;
    }
    return out + "\"";
}

bool isExtendedKey(WORD key) {
    switch (key) {
    case VK_PRIOR: case VK_NEXT: case VK_END: case VK_HOME: case VK_LEFT: case VK_UP:
    case VK_RIGHT: case VK_DOWN: case VK_INSERT: case VK_DELETE:
        return true;
    default:
        return false;
    }
}

}

size_t Reply::valueStart(const std::string& key) const {
    size_t at = line_.find("\"" + key + "\":");
    return at == std::string::npos ? at : at + key.size() + 3;
}

bool Reply::ok() const {
    return flag("ok");
}

bool Reply::flag(const std::string& key) const {
    size_t at = valueStart(key);
    return at != std::string::npos && line_.compare(at, 4, "true") == 0;
}

double Reply::number(const std::string& key, double fallback) const {
    size_t at = valueStart(key);
    return at == std::string::npos ? fallback : std::strtod(line_.c_str() + at, nullptr);
}

std::string Reply::text(const std::string& key) const {
    return stringAt(valueStart(key));
}

// The row texts of a tree reply, in order: every "text" inside the "rows" array.
std::vector<std::string> Reply::rowTexts() const {
    std::vector<std::string> rows;
    size_t at = valueStart("rows");
    while (at != std::string::npos && (at = line_.find("\"text\":", at)) != std::string::npos) {
        at += 7;
        rows.push_back(stringAt(at));
    }
    return rows;
}

std::vector<TreeRowInfo> Reply::rows() const {
    std::vector<TreeRowInfo> rows;
    const std::string marker = "{\"depth\":";
    size_t at = line_.find(marker, valueStart("rows"));
    while (at != std::string::npos) {
        size_t next = line_.find(marker, at + marker.size());
        Reply one(line_.substr(at, next == std::string::npos ? std::string::npos : next - at));
        TreeRowInfo row;
        row.text = one.text("text");
        row.depth = static_cast<int>(one.number("depth"));
        row.expanded = one.flag("expanded");
        row.hasChildren = one.flag("hasChildren");
        row.selected = one.flag("selected");
        row.x = one.number("x");
        row.y = one.number("y");
        row.w = one.number("w");
        row.h = one.number("h");
        rows.push_back(row);
        at = next;
    }
    return rows;
}

std::string Reply::stringAt(size_t at) const {
    std::string out;
    if (at == std::string::npos || at >= line_.size() || line_[at] != '"') {
        return out;
    }
    for (size_t i = at + 1; i < line_.size() && line_[i] != '"'; ++i) {
        if (line_[i] != '\\' || i + 1 >= line_.size()) {
            out += line_[i];
            continue;
        }
        char escaped = line_[++i];
        switch (escaped) {
        case 'n': out += '\n'; break;
        case 'r': out += '\r'; break;
        case 't': out += '\t'; break;
        case 'u':
            if (i + 4 < line_.size()) {
                appendUtf8(out, static_cast<unsigned>(std::strtoul(line_.substr(i + 1, 4).c_str(), nullptr, 16)));
                i += 4;
            }
            break;
        default: out += escaped;
        }
    }
    return out;
}

std::string Reply::error() const {
    return text("error");
}

namespace {

std::string randomPipeName() {
    return "codetools_guitest_" + std::to_string(::GetCurrentProcessId()) + "_" + std::to_string(::GetTickCount64());
}

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeFile(const std::string& path, const std::string& text) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text;
}

// settings.json is a flat JSON object after one comment line. Returns it with `key` set to `value`.
std::string withSetting(std::string text, const std::string& key, const std::string& value) {
    if (text.find("\"" + key + "\"") != std::string::npos) {
        throw std::runtime_error("settings.json already sets " + key + " (a previous run did not restore it?)");
    }
    size_t closeAt = text.rfind('}');
    const std::string entry = "  \"" + key + "\": \"" + value + "\"";
    if (closeAt == std::string::npos) {
        return "{\n" + entry + "\n}\n";
    }
    size_t before = text.find_last_not_of(" \t\r\n", closeAt - 1);
    std::string insert = (before != std::string::npos && text[before] != '{' && text[before] != ',') ? "," : "";
    insert += "\n" + entry;
    text.insert(before + 1, insert);
    return text;
}

}

App::App(const VisualStudio& vs) {
    namespace fs = std::filesystem;
    const char* local = std::getenv("LOCALAPPDATA");
    if (local == nullptr) {
        throw std::runtime_error("LOCALAPPDATA is not set");
    }
    fs::path root = fs::path(local) / "Microsoft" / "VisualStudio";
    std::string hive = vs.hiveFolder;
    if (hive.empty()) {
        fs::file_time_type newest{};
        for (const fs::directory_entry& entry : fs::directory_iterator(root)) {
            std::string name = entry.path().filename().string();
            if (name.rfind("18.0_", 0) == 0 && name.size() > 3 && name.compare(name.size() - 3, 3, "Exp") == 0
                && fs::exists(entry.path() / "settings.json") && entry.last_write_time() >= newest
                && [&entry]() {   // only a hive the extension is deployed to (not a junk one from a wrong /rootsuffix)
                       std::error_code ignored;
                       for (const fs::directory_entry& ext : fs::directory_iterator(entry.path() / "Extensions", ignored)) {
                           if (fs::exists(ext.path() / "CodeToolsVsix.dll")) return true;
                       }
                       return false;
                   }()) {
                newest = entry.last_write_time();
                hive = name;
            }
        }
    }
    if (hive.empty() || !fs::exists(root / hive / "settings.json")) {
        throw std::runtime_error("no Experimental instance with a settings.json under " + root.string());
    }
    // The hive is 18.0_<8-char instance id><root suffix>, and /rootsuffix wants only the last part ("Exp").
    std::string suffix = vs.rootSuffix;
    if (suffix.empty()) {
        size_t afterId = hive.find('_') + 1 + 8;
        suffix = afterId < hive.size() ? hive.substr(afterId) : std::string("Exp");
    }

    std::string pipeName = randomPipeName();
    settingsPath_ = (root / hive / "settings.json").string();
    settingsOriginal_ = readFile(settingsPath_);
    writeFile(settingsPath_, withSetting(settingsOriginal_, "CodeTools.automation.pipe", pipeName));
    settingsEdited_ = true;

    std::string commandLine = "\"" + vs.devenv + "\" /rootsuffix " + suffix;
    if (!vs.openPath.empty()) {
        commandLine += " \"" + vs.openPath + "\"";
    }
    try {
        launch(commandLine, pipeName, std::chrono::minutes(3));
    } catch (...) {
        writeFile(settingsPath_, settingsOriginal_);
        settingsEdited_ = false;
        throw;
    }
}

App::App(const std::string& exe, const std::vector<std::string>& args) {
    std::string pipeName = randomPipeName();

    std::string commandLine = "\"" + exe + "\"";
    for (const std::string& arg : args) {
        commandLine += " \"" + arg + "\"";
    }
    commandLine += " --automation " + pipeName;
    launch(commandLine, pipeName, kConnectTimeout);
}

void App::launch(const std::string& commandLine, const std::string& pipeName, std::chrono::milliseconds timeout) {
    const std::string exe = commandLine;

    // The job kills the app when this process or the App goes away, however the test ends.
    job_ = ::CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    ::SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

    std::wstring wideCommand = widen(commandLine);
    STARTUPINFOW startup = { sizeof(startup) };
    PROCESS_INFORMATION info = {};
    if (!::CreateProcessW(nullptr, wideCommand.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED, nullptr, nullptr, &startup, &info)) {
        ::CloseHandle(job_);
        throw std::runtime_error("could not start " + exe + " (error " + std::to_string(::GetLastError()) + ")");
    }
    ::AssignProcessToJobObject(job_, info.hProcess);
    ::ResumeThread(info.hThread);
    ::CloseHandle(info.hThread);
    process_ = info.hProcess;
    pid_ = info.dwProcessId;

    std::wstring pipePath = L"\\\\.\\pipe\\" + widen(pipeName);
    auto deadline = std::chrono::steady_clock::now() + timeout;
    while (pipe_ == INVALID_HANDLE_VALUE) {
        pipe_ = ::CreateFileW(pipePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe_ != INVALID_HANDLE_VALUE) {
            break;
        }
        if (!running() || std::chrono::steady_clock::now() > deadline) {
            DWORD exitCode = 0;
            ::GetExitCodeProcess(process_, &exitCode);
            std::string why = running() ? "timed out waiting for its automation pipe"
                                        : "it exited (code " + std::to_string(exitCode) + ") before opening its automation pipe";
            ::CloseHandle(job_);
            ::CloseHandle(process_);
            throw std::runtime_error(exe + ": " + why);
        }
        ::Sleep(50);
    }

    Reply hello = ask("{\"cmd\":\"hello\"}");
    if (!hello.ok() || hello.number("protocol") != 1) {
        throw std::runtime_error("unexpected automation protocol: " + hello.raw());
    }
}

App::~App() {
    if (pipe_ != INVALID_HANDLE_VALUE) {
        ::CloseHandle(pipe_);
    }
    if (job_ != nullptr) {
        ::CloseHandle(job_);   // kills the app
    }
    if (process_ != nullptr) {
        ::WaitForSingleObject(process_, 5000);
        ::CloseHandle(process_);
    }
    if (settingsEdited_) {
        writeFile(settingsPath_, settingsOriginal_);   // the instance is gone; leave its options as they were
    }
}

App::ProcessUse App::processUse() const {
    ProcessUse use;
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    if (::GetProcessMemoryInfo(process_, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
        use.privateBytes = counters.PrivateUsage;
        use.workingSet = counters.WorkingSetSize;
    }
    DWORD handles = 0;
    if (::GetProcessHandleCount(process_, &handles)) {
        use.handles = handles;
    }
    use.userObjects = ::GetGuiResources(process_, GR_USEROBJECTS);
    use.gdiObjects = ::GetGuiResources(process_, GR_GDIOBJECTS);
    return use;
}

bool App::running() const {
    return process_ != nullptr && ::WaitForSingleObject(process_, 0) == WAIT_TIMEOUT;
}

unsigned long App::exitCode() const {
    DWORD code = 0;
    ::GetExitCodeProcess(process_, &code);
    return code;
}

Reply App::ask(const std::string& requestJson) {
    std::string line = requestJson + "\n";
    DWORD done = 0;
    if (!::WriteFile(pipe_, line.data(), static_cast<DWORD>(line.size()), &done, nullptr)) {
        throw std::runtime_error("the app's automation pipe is closed");
    }
    std::string answer;
    std::vector<char> chunk(64 * 1024);   // a byte at a time takes 20 s for a 10 MB text
    auto deadline = std::chrono::steady_clock::now() + kReplyTimeout;
    for (;;) {
        // Wait for a byte rather than blocking in ReadFile: an app stuck in a modal loop answers nothing.
        DWORD available = 0;
        if (!::PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr)) {
            break;
        }
        if (available == 0) {
            if (std::chrono::steady_clock::now() > deadline) {
                throw std::runtime_error("the app did not answer " + requestJson + " within " +
                                         std::to_string(kReplyTimeout.count() / 1000) + " s (a modal loop, or a hang?)");
            }
            ::Sleep(2);
            continue;
        }
        const DWORD size = available < chunk.size() ? available : static_cast<DWORD>(chunk.size());
        if (!::ReadFile(pipe_, chunk.data(), size, &done, nullptr) || done == 0) {
            break;
        }
        answer.append(chunk.data(), done);
        if (answer.back() == '\n') {   // one line per request, so nothing comes after it
            answer.pop_back();
            return Reply(answer);
        }
    }
    throw std::runtime_error("the app's automation pipe closed while waiting for a reply to " + requestJson);
}

void App::waitIdle() {
    Reply reply = ask("{\"cmd\":\"idle\"}");
    if (!reply.ok()) {
        throw std::runtime_error("idle failed: " + reply.raw());
    }
}

ScreenRect App::find(const std::string& name) {
    Reply reply = ask("{\"cmd\":\"findView\",\"name\":" + quoteJson(name) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    ScreenRect rect;
    rect.x = reply.number("x");
    rect.y = reply.number("y");
    rect.w = reply.number("w");
    rect.h = reply.number("h");
    rect.visible = reply.flag("visible");
    rect.enabled = reply.flag("enabled");
    return rect;
}

unsigned App::colorOf(const std::string& name) {
    ScreenRect rect = find(name);
    if (!rect.visible) {
        throw std::runtime_error("'" + name + "' is not visible");
    }
    HDC screen = ::GetDC(nullptr);
    COLORREF pixel = ::GetPixel(screen, static_cast<int>(rect.x) + 3, static_cast<int>(rect.y) + 3);
    ::ReleaseDC(nullptr, screen);
    if (pixel == CLR_INVALID) {
        throw std::runtime_error("could not read the pixel of '" + name + "'");
    }
    return (GetRValue(pixel) << 16) | (GetGValue(pixel) << 8) | GetBValue(pixel);
}

std::string App::textOf(const std::string& name) {
    Reply reply = ask("{\"cmd\":\"getText\",\"name\":" + quoteJson(name) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    return reply.text("text");
}

Reply App::scrollInfo(const std::string& name) {
    Reply reply = ask("{\"cmd\":\"scrollInfo\",\"name\":" + quoteJson(name) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    return reply;
}

Reply App::segment(const std::string& name, int index) {
    Reply reply = ask("{\"cmd\":\"segment\",\"name\":" + quoteJson(name) + ",\"index\":" + std::to_string(index) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    return reply;
}

POINT App::textPoint(const std::string& name, std::size_t offset) {
    Reply reply = ask("{\"cmd\":\"textPoint\",\"name\":" + quoteJson(name) + ",\"offset\":" + std::to_string(offset) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    return POINT{ static_cast<LONG>(reply.number("x")), static_cast<LONG>(reply.number("y") + reply.number("h") / 2) };
}

Reply App::caret(const std::string& name) {
    Reply reply = ask("{\"cmd\":\"caret\",\"name\":" + quoteJson(name) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    return reply;
}

Reply App::textStyles(const std::string& name) {
    Reply reply = ask("{\"cmd\":\"textStyles\",\"name\":" + quoteJson(name) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    return reply;
}

std::string App::property(const std::string& name, const std::string& property) {
    Reply reply = ask("{\"cmd\":\"get\",\"name\":" + quoteJson(name) + ",\"property\":" + quoteJson(property) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    size_t at = reply.raw().find("\"value\":");
    return at == std::string::npos ? std::string() : reply.raw().substr(at + 8, reply.raw().size() - at - 9);
}

TreeRowInfo App::findRow(const std::string& tree, const std::string& text, int limit) {
    for (const TreeRowInfo& row : this->tree(tree, limit).rows()) {
        if (row.text.find(text) != std::string::npos) {
            return row;
        }
    }
    throw std::runtime_error("no row containing '" + text + "' in " + tree);
}

void App::clickRow(const std::string& tree, const std::string& text) {
    TreeRowInfo row = findRow(tree, text);
    // A bit in from the left: the row's own icon/toggle sits at its indent, the label further right.
    clickAt(POINT{ static_cast<LONG>(row.x + row.w * 0.6), static_cast<LONG>(row.y + row.h / 2) });
}

void App::toggleRow(const std::string& tree, const std::string& text) {
    TreeRowInfo row = findRow(tree, text);
    // newui TreeView: the triangle is kTreeGlyphWidth (12) wide at kTreeIndentWidth (16) per level; click its middle.
    const double indentPerLevel = 16;
    clickAt(POINT{ static_cast<LONG>(row.x + 6 + indentPerLevel * (row.depth - 1)), static_cast<LONG>(row.y + row.h / 2) });
}

void App::doubleClickRow(const std::string& tree, const std::string& text) {
    TreeRowInfo row = findRow(tree, text);
    doubleClickAt(POINT{ static_cast<LONG>(row.x + row.w * 0.6), static_cast<LONG>(row.y + row.h / 2) });
}

Reply App::tree(const std::string& name, int limit) {
    Reply reply = ask("{\"cmd\":\"tree\",\"name\":" + quoteJson(name) + ",\"limit\":" + std::to_string(limit) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    return reply;
}

std::vector<DrawnItem> App::items(const std::string& name) {
    Reply reply = ask("{\"cmd\":\"items\",\"name\":" + quoteJson(name) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    std::vector<DrawnItem> out;
    for (const Reply& one : reply.objects("items")) {
        DrawnItem item;
        item.kind = one.text("kind");
        item.text = one.text("text");
        item.detail = one.text("detail");
        item.parent = one.text("parent");
        item.selected = one.flag("selected");
        item.folded = one.flag("folded");
        item.muted = one.flag("muted");
        item.x = one.number("x");
        item.y = one.number("y");
        item.w = one.number("w");
        item.h = one.number("h");
        out.push_back(item);
    }
    return out;
}

Reply App::table(const std::string& name, int limit) {
    Reply reply = ask("{\"cmd\":\"table\",\"name\":" + quoteJson(name) + ",\"limit\":" + std::to_string(limit) + "}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    return reply;
}

void App::clickTableRow(const std::string& name, const std::string& text) {
    // As a user would: wheel the row into view first (a row's rect is where it is, scrolled out or not).
    double wheeledDownFrom = -1.0e9;
    std::string where;
    for (int attempt = 0; attempt < kMaxRowScrolls; ++attempt) {
        const ScreenRect box = find(name);
        bool found = false;
        for (const Reply& row : table(name, 500).objects("rows")) {
            if (row.text("text").find(text) == std::string::npos) {
                continue;
            }
            found = true;
            const double top = row.number("y");
            const double height = row.number("h");
            if (top < box.y + height) {   // under the header row, or above it
                wheel(name, 1);
            } else if (top + 2 * height > box.y + box.h && !(top == wheeledDownFrom && top + height <= box.y + box.h)) {
                // Under the bottom edge (or a scrollbar there); the last row, in view and scrolled as far as it goes, is not.
                wheeledDownFrom = top;
                where = "row at " + std::to_string(top) + "+" + std::to_string(height) + ", table at " + std::to_string(box.y) + "+" +
                        std::to_string(box.h);
                wheel(name, -1);
            } else {
                clickAt(POINT{ static_cast<LONG>(row.number("x") + row.number("w") / 2), static_cast<LONG>(top + height / 2) });
                return;
            }
            break;
        }
        if (!found) {
            throw std::runtime_error("no row containing '" + text + "' in " + name);
        }
    }
    throw std::runtime_error("could not scroll the row containing '" + text + "' into view in " + name + (where.empty() ? "" : " (" + where + ")"));
}

void App::clickSegment(const std::string& name, int index) {
    Reply reply = segment(name, index);
    clickAt(POINT{ static_cast<LONG>(reply.number("x") + reply.number("w") / 2),
                   static_cast<LONG>(reply.number("y") + reply.number("h") / 2) });
}

std::string App::focusedName() {
    return ask("{\"cmd\":\"focused\"}").text("name");
}

namespace {
constexpr const wchar_t* kTooltipClass = L"ViewhoverTooltip";   // CodeToolsVsix::HoverTooltip's window

// The app's visible newui popup window, or null (WS_POPUP + layered + topmost; not a #32768 menu or a tooltip, which the mouse goes through).
HWND findPopupWindow(DWORD pid) {
    struct Search { DWORD pid; HWND found; } search = { pid, nullptr };
    ::EnumWindows([](HWND window, LPARAM param) -> BOOL {
        auto* s = reinterpret_cast<Search*>(param);
        DWORD owner = 0;
        ::GetWindowThreadProcessId(window, &owner);
        if (owner != s->pid || !::IsWindowVisible(window)) {
            return TRUE;
        }
        const LONG_PTR style = ::GetWindowLongPtrW(window, GWL_STYLE);
        const LONG_PTR ex = ::GetWindowLongPtrW(window, GWL_EXSTYLE);
        wchar_t cls[16] = {};
        ::GetClassNameW(window, cls, 16);
        if ((style & WS_POPUP) && (ex & WS_EX_LAYERED) && (ex & WS_EX_TOPMOST) && !(ex & WS_EX_TRANSPARENT) && wcscmp(cls, L"#32768") != 0) {
            s->found = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}
}

bool App::popupOpen() const {
    return findPopupWindow(pid_) != nullptr;
}

bool App::popupIsForeground() const {
    HWND popup = findPopupWindow(pid_);
    return popup != nullptr && ::GetForegroundWindow() == popup;
}

bool App::mainWindowIsForeground() const {
    HWND window = mainWindow();
    return window != nullptr && ::GetAncestor(::GetForegroundWindow(), GA_ROOT) == window;
}

HWND App::mainWindow() const {
    // The app's frame is owned by a hidden helper window, so "titled and visible" picks it out; Visual Studio also
    // has a splash screen and tool windows of its own, so the largest of those wins.
    struct Search { DWORD pid; HWND found; long area; } search = { pid_, nullptr, 0 };
    ::EnumWindows([](HWND window, LPARAM param) -> BOOL {
        auto* s = reinterpret_cast<Search*>(param);
        DWORD pid = 0;
        ::GetWindowThreadProcessId(window, &pid);
        if (pid == s->pid && ::IsWindowVisible(window) && ::GetWindowTextLengthW(window) > 0) {
            RECT r = {};
            ::GetWindowRect(window, &r);
            long area = (r.right - r.left) * (r.bottom - r.top);
            if (area > s->area) {
                s->found = window;
                s->area = area;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

unsigned App::windowDpi() const {
    HWND window = mainWindow();
    if (window == nullptr) {
        throw std::runtime_error("the app has no visible window");
    }
    return ::GetDpiForWindow(window);
}

RECT App::windowRect() const {
    HWND window = mainWindow();
    if (window == nullptr) {
        throw std::runtime_error("the app has no visible window");
    }
    RECT rect = {};
    ::GetWindowRect(window, &rect);
    return rect;
}

void App::moveWindowTo(POINT topLeft) {
    HWND window = mainWindow();
    if (window == nullptr) {
        throw std::runtime_error("the app has no visible window");
    }
    ::SetWindowPos(window, nullptr, topLeft.x, topLeft.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    waitIdle();
}

void App::resizeWindow(int width, int height) {
    HWND window = mainWindow();
    if (window == nullptr) {
        throw std::runtime_error("the app has no visible window");
    }
    MONITORINFO monitor = { sizeof(monitor) };
    ::GetMonitorInfoW(::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor);
    const RECT& work = monitor.rcWork;
    const int w = width < work.right - work.left ? width : work.right - work.left;
    const int h = height < work.bottom - work.top ? height : work.bottom - work.top;
    ::SetWindowPos(window, nullptr, work.left, work.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    waitIdle();
}

DWORD App::lastInputTick() {
    LASTINPUTINFO info = { sizeof(info) };
    ::GetLastInputInfo(&info);
    return info.dwTime;
}

void App::waitForQuietUser() {
    if (!userInputGuard) {
        return;
    }
    auto deadline = std::chrono::steady_clock::now() + kQuietTimeout;
    for (;;) {
        DWORD last = lastInputTick();
        bool ours = haveOwnInput_ && last == ownInput_;   // our own injection is not a person
        bool recent = ::GetTickCount() - last < static_cast<DWORD>(kQuietPeriod.count());
        if (ours || !recent) {
            break;
        }
        if (std::chrono::steady_clock::now() > deadline) {
            throw std::runtime_error("someone is using the mouse or keyboard; the GUI test will not inject input over them");
        }
        ::Sleep(100);
    }
    ownInput_ = lastInputTick();   // from here, any input that is not ours is someone else's
    haveOwnInput_ = true;
}

void App::requireNoInterruption() {
    if (userInputGuard && haveOwnInput_ && lastInputTick() != ownInput_) {
        throw std::runtime_error("mouse or keyboard input from outside the test was detected; stopping");
    }
}

void App::bringToFront() {
    waitForQuietUser();   // before taking the foreground from whatever a person is doing
    // The pipe opens before the frame is shown, so give the window a moment to appear.
    HWND window = mainWindow();
    for (int i = 0; i < 100 && window == nullptr; ++i) {
        ::Sleep(50);
        window = mainWindow();
    }
    if (window == nullptr) {
        throw std::runtime_error("the app has no visible window");
    }
    if (popupIsForeground()) {
        return;   // a popup that has the keyboard goes away when the main window takes it
    }
    if (::IsIconic(window)) {
        ::ShowWindow(window, SW_RESTORE);
    }
    // A modal dialog disables its owner: the dialog (the enabled visible window it owns, not a tooltip) is the one to bring
    // forward.
    if (!::IsWindowEnabled(window)) {
        struct Owned { HWND owner; HWND found; } owned = { window, nullptr };
        ::EnumWindows([](HWND candidate, LPARAM param) -> BOOL {
            auto* o = reinterpret_cast<Owned*>(param);
            wchar_t name[32] = {};
            ::GetClassNameW(candidate, name, 32);
            if (std::wstring(name) == kTooltipClass) {
                return TRUE;   // an editor's hover text outlives the dialog's opening by a moment, and is above it
            }
            if (::GetWindow(candidate, GW_OWNER) == o->owner && ::IsWindowVisible(candidate) && ::IsWindowEnabled(candidate)) {
                o->found = candidate;
                return FALSE;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&owned));
        if (owned.found != nullptr) {
            window = owned.found;
        }
    }
    // Windows only lets the foreground thread hand over the foreground; attach to it for the call.
    HWND current = ::GetForegroundWindow();
    DWORD currentThread = current != nullptr ? ::GetWindowThreadProcessId(current, nullptr) : 0;
    DWORD ourThread = ::GetCurrentThreadId();
    if (currentThread != 0 && currentThread != ourThread) {
        ::AttachThreadInput(ourThread, currentThread, TRUE);
    }
    ::SetForegroundWindow(window);
    if (currentThread != 0 && currentThread != ourThread) {
        ::AttachThreadInput(ourThread, currentThread, FALSE);
    }
    auto inFront = [window]() { return ::GetAncestor(::GetForegroundWindow(), GA_ROOT) == window; };
    for (int attempt = 0; attempt < 3 && !inFront(); ++attempt) {
        for (int i = 0; i < 20 && !inFront(); ++i) {
            ::Sleep(25);
        }
        if (!inFront()) {
            // The foreground lock sometimes refuses; minimizing and restoring the window gets past it.
            ::ShowWindow(window, SW_MINIMIZE);
            ::ShowWindow(window, SW_RESTORE);
            ::SetForegroundWindow(window);
        }
    }
    if (!inFront()) {
        throw std::runtime_error("could not bring the app to the foreground");
    }
}

// Its class, place and program. Not its title, which may be private.
static std::string describeWindow(HWND window) {
    if (window == nullptr) {
        return "none";
    }
    window = ::GetAncestor(window, GA_ROOT);
    char name[100] = {};
    ::GetClassNameA(window, name, static_cast<int>(std::size(name)));
    RECT r{};
    ::GetWindowRect(window, &r);
    DWORD pid = 0;
    ::GetWindowThreadProcessId(window, &pid);
    char program[MAX_PATH] = {};
    DWORD size = MAX_PATH;
    if (HANDLE process = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        ::QueryFullProcessImageNameA(process, 0, program, &size);
        ::CloseHandle(process);
    }
    return std::string(name) + " (" + std::to_string(r.left) + "," + std::to_string(r.top) + ")-(" + std::to_string(r.right) + "," + std::to_string(r.bottom) + ") of " + program;
}

void App::requireVisibleAt(POINT screen) {
    HWND hit = ::WindowFromPoint(screen);
    DWORD pid = 0;
    if (hit != nullptr) {
        ::GetWindowThreadProcessId(hit, &pid);
    }
    if (pid != pid_) {
        throw std::runtime_error("another window covers (" + std::to_string(screen.x) + "," + std::to_string(screen.y) + "): " + describeWindow(hit) + "; the app's window: " +
                                 describeWindow(mainWindow()));
    }
}

void App::send(INPUT* inputs, UINT count) {
    requireNoInterruption();
    if (::SendInput(count, inputs, sizeof(INPUT)) != count) {
        throw std::runtime_error("SendInput was blocked (error " + std::to_string(::GetLastError()) + ")");
    }
    ownInput_ = lastInputTick();
    haveOwnInput_ = true;
}

void App::moveTo(POINT screen) {
    int left = ::GetSystemMetrics(SM_XVIRTUALSCREEN);
    int top = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
    int width = ::GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int height = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
    INPUT input = {};
    input.type = INPUT_MOUSE;
    input.mi.dx = static_cast<LONG>((screen.x - left) * 65535.0 / (width - 1) + 0.5);
    input.mi.dy = static_cast<LONG>((screen.y - top) * 65535.0 / (height - 1) + 0.5);
    input.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    send(&input, 1);
}

void App::clickAt(POINT screen, bool toFront, bool settle) {
    if (toFront) {
        bringToFront();
    } else {
        waitForQuietUser();   // inside an open menu: taking the foreground would close it
    }
    requireVisibleAt(screen);
    moveTo(screen);
    INPUT inputs[2] = {};
    inputs[0].type = INPUT_MOUSE;
    inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs[1].type = INPUT_MOUSE;
    inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    send(inputs, 2);
    if (settle) {
        waitIdle();
    }
}

void App::chooseContextMenuItem(POINT screen, const std::string& item) {
    bringToFront();
    requireVisibleAt(screen);
    moveTo(screen);
    INPUT inputs[2] = {};
    inputs[0].type = INPUT_MOUSE;
    inputs[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
    inputs[1].type = INPUT_MOUSE;
    inputs[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    send(inputs, 2);
    choosePopupItem(item);
}

void App::chooseContextSubmenuItem(POINT screen, const std::string& item, const std::string& entry) {
    bringToFront();
    requireVisibleAt(screen);
    moveTo(screen);
    INPUT inputs[2] = {};
    inputs[0].type = INPUT_MOUSE;
    inputs[0].mi.dwFlags = MOUSEEVENTF_RIGHTDOWN;
    inputs[1].type = INPUT_MOUSE;
    inputs[1].mi.dwFlags = MOUSEEVENTF_RIGHTUP;
    send(inputs, 2);
    std::vector<MenuEntry> outer;
    for (int i = 0; i < 100 && outer.empty(); ++i) {
        ::Sleep(50);
        outer = popupEntries();
    }
    for (const MenuEntry& e : outer) {
        std::string text = e.text;
        text.erase(std::remove(text.begin(), text.end(), '&'), text.end());
        if (text != item || !e.hasSubmenu) {
            continue;
        }
        clickAt(e.box.center(), false, false);
        for (int i = 0; i < 100; ++i) {
            const std::vector<MenuEntry> inner = popupEntries();   // the submenu is above its parent
            if (!inner.empty() && (inner.size() != outer.size() || inner.front().text != outer.front().text)) {
                for (const MenuEntry& in : inner) {
                    if (!in.separator && in.text == entry && in.enabled) {
                        clickAt(in.box.center(), false, false);
                        waitIdle();
                        return;
                    }
                }
                closeMenu(2);
                throw std::runtime_error("no item '" + entry + "' in the submenu '" + item + "'");
            }
            ::Sleep(50);
        }
        closeMenu(2);
        throw std::runtime_error("the submenu '" + item + "' did not open");
    }
    closeMenu();
    throw std::runtime_error("no submenu '" + item + "' in the context menu");
}

std::vector<MenuEntry> App::openPopupBy(const std::string& name) {
    const ScreenRect box = find(name);
    bringToFront();
    requireVisibleAt(box.center());
    clickAt(box.center(), true, false);   // the menu's modal loop: no wait for idle
    std::vector<MenuEntry> entries;
    for (int i = 0; i < 100 && entries.empty(); ++i) {
        ::Sleep(50);
        entries = popupEntries();
    }
    if (entries.empty()) {
        throw std::runtime_error("no menu opened from " + name);
    }
    return entries;
}

std::vector<MenuEntry> App::openPopupByKey(WORD virtualKey, bool ctrl, bool shift) {
    pressKey(virtualKey, ctrl, shift, false);   // the menu's modal loop: no wait for idle
    std::vector<MenuEntry> entries;
    for (int i = 0; i < 100 && entries.empty(); ++i) {
        ::Sleep(50);
        entries = popupEntries();
    }
    if (entries.empty()) {
        throw std::runtime_error("no menu opened by key " + std::to_string(virtualKey));
    }
    return entries;
}

void App::choosePopupItem(const std::string& item, bool waitForIdle) {
    std::vector<MenuEntry> entries;
    for (int i = 0; i < 100 && entries.empty(); ++i) {
        ::Sleep(50);
        entries = popupEntries();
    }
    if (entries.empty()) {
        throw std::runtime_error("no context menu opened");
    }
    for (const MenuEntry& entry : entries) {
        std::string text = entry.text;
        text.erase(std::remove(text.begin(), text.end(), '&'), text.end());
        if (entry.separator || text != item) {
            continue;
        }
        if (!entry.enabled) {
            closeMenu();
            throw std::runtime_error("the context menu item '" + item + "' is disabled");
        }
        clickAt(entry.box.center(), false, false);
        if (waitForIdle) {
            waitIdle();
        }
        return;
    }
    std::string seen;
    for (const MenuEntry& entry : entries) {
        if (!entry.separator) {
            seen += (seen.empty() ? "" : ", ") + entry.text;
        }
    }
    closeMenu();
    throw std::runtime_error("no item '" + item + "' in the context menu (it has: " + seen + ")");
}

std::vector<Reply> Reply::objects(const std::string& key) const {
    std::vector<Reply> found;
    size_t at = valueStart(key);
    if (at == std::string::npos || at >= line_.size() || line_[at] != '[') {
        return found;
    }
    int depth = 0;
    bool inString = false;
    size_t begin = 0;
    for (size_t i = at + 1; i < line_.size(); ++i) {
        char c = line_[i];
        if (inString) {
            if (c == '\\') ++i;
            else if (c == '"') inString = false;
        } else if (c == '"') {
            inString = true;
        } else if (c == '{') {
            if (depth++ == 0) begin = i;
        } else if (c == '}') {
            if (--depth == 0) found.push_back(Reply(line_.substr(begin, i - begin + 1)));
        } else if (c == ']' && depth == 0) {
            break;
        }
    }
    return found;
}

std::vector<MenuEntry> App::popupEntries() {
    std::vector<MenuEntry> entries;
    Reply popup = ask("{\"cmd\":\"popupMenu\"}");
    if (!popup.ok()) {
        return entries;
    }
    for (const Reply& item : popup.objects("items")) {
        MenuEntry entry;
        entry.text = item.text("text");
        entry.separator = item.flag("separator");
        entry.enabled = item.flag("enabled");
        entry.checked = item.flag("checked");
        entry.hasSubmenu = item.flag("hasSubmenu");
        entry.box = ScreenRect{ item.number("x"), item.number("y"), item.number("w"), item.number("h"), true };
        entries.push_back(entry);
    }
    return entries;
}

std::vector<MenuEntry> App::openMenu(const std::string& bar, const std::string& menu) {
    Reply buttons = ask("{\"cmd\":\"menuBar\",\"name\":" + quoteJson(bar) + "}");
    if (!buttons.ok()) {
        throw std::runtime_error(buttons.error());
    }
    for (const Reply& button : buttons.objects("menus")) {
        if (button.text("text") != menu) {
            continue;
        }
        // The dropdown runs a modal loop, so there is no waitIdle after opening it: poll for the popup.
        const POINT centre{ static_cast<LONG>(button.number("x") + button.number("w") / 2),
                            static_cast<LONG>(button.number("y") + button.number("h") / 2) };
        clickAt(centre, true, false);
        for (int i = 0; i < 100; ++i) {
            // A click can be lost while the window is still activating (seen in long runs): one more, only if no
            // popup has come up after half the wait.
            if (i == 50 && !ask("{\"cmd\":\"popupMenu\"}").ok()) {
                clickAt(centre, true, false);
            }
            std::vector<MenuEntry> entries = popupEntries();
            if (!entries.empty()) {
                return entries;
            }
            ::Sleep(50);
        }
        throw std::runtime_error("the '" + menu + "' menu did not open");
    }
    throw std::runtime_error("no menu named '" + menu + "' in " + bar);
}

void App::chooseMenuItem(const std::string& bar, const std::string& menu, const std::string& item) {
    std::vector<MenuEntry> entries = openMenu(bar, menu);
    for (const MenuEntry& entry : entries) {
        if (entry.separator || entry.text != item) {
            continue;
        }
        if (!entry.enabled) {
            closeMenu();
            throw std::runtime_error("the menu item '" + item + "' is disabled");
        }
        clickAt(entry.box.center(), false, false);
        waitIdle();   // the menu has closed and the command has run
        return;
    }
    closeMenu();
    throw std::runtime_error("no item '" + item + "' in the '" + menu + "' menu");
}

std::vector<MenuEntry> App::openSubmenu(const std::string& bar, const std::string& menu, const std::string& item) {
    const std::vector<MenuEntry> outer = openMenu(bar, menu);
    for (const MenuEntry& entry : outer) {
        if (entry.text != item || !entry.hasSubmenu) {
            continue;
        }
        clickAt(entry.box.center(), false, false);
        for (int i = 0; i < 100; ++i) {
            const std::vector<MenuEntry> inner = popupEntries();   // the submenu is above its parent
            if (!inner.empty() && (inner.size() != outer.size() || inner.front().text != outer.front().text)) {
                return inner;
            }
            ::Sleep(50);
        }
        closeMenu();
        throw std::runtime_error("the submenu '" + item + "' did not open");
    }
    closeMenu();
    throw std::runtime_error("no submenu '" + item + "' in the '" + menu + "' menu");
}

void App::chooseSubmenuItem(const std::string& bar, const std::string& menu, const std::string& item, const std::string& entry) {
    for (const MenuEntry& inner : openSubmenu(bar, menu, item)) {
        if (inner.separator || inner.text != entry) {
            continue;
        }
        if (!inner.enabled) {
            closeMenu(2);
            throw std::runtime_error("the menu item '" + entry + "' is disabled");
        }
        clickAt(inner.box.center(), false, false);
        waitIdle();
        return;
    }
    closeMenu(2);
    throw std::runtime_error("no item '" + entry + "' in the '" + item + "' submenu");
}

void App::closeMenu(int levels) {
    waitForQuietUser();   // no bringToFront: the menu is open and taking the foreground would close it anyway
    for (int level = 0; level < levels; ++level) {
        INPUT inputs[2] = {};
        for (INPUT& input : inputs) {
            input.type = INPUT_KEYBOARD;
            input.ki.wVk = VK_ESCAPE;
        }
        inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
        send(inputs, 2);
    }
    waitIdle();
}

bool App::closeWindow(std::chrono::milliseconds timeout) {
    ::PostMessageW(mainWindow(), WM_CLOSE, 0, 0);
    return ::WaitForSingleObject(process_, static_cast<DWORD>(timeout.count())) == WAIT_OBJECT_0;
}

void App::click(const std::string& name) {
    clickAt(find(name).center());
}

void App::modifiedClickAt(POINT screen, bool ctrl, bool shift, bool alt) {
    bringToFront();
    requireVisibleAt(screen);
    moveTo(screen);
    std::vector<WORD> modifiers;
    if (ctrl) modifiers.push_back(VK_CONTROL);
    if (shift) modifiers.push_back(VK_SHIFT);
    if (alt) modifiers.push_back(VK_MENU);
    auto makeKey = [](WORD key, bool up) {
        INPUT input = {};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = key;
        input.ki.wScan = static_cast<WORD>(::MapVirtualKeyW(key, MAPVK_VK_TO_VSC));
        input.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        return input;
    };
    std::vector<INPUT> inputs;
    for (WORD m : modifiers) inputs.push_back(makeKey(m, false));
    INPUT mouse = {};
    mouse.type = INPUT_MOUSE;
    mouse.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs.push_back(mouse);
    mouse.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    inputs.push_back(mouse);
    for (auto m = modifiers.rbegin(); m != modifiers.rend(); ++m) inputs.push_back(makeKey(*m, true));
    send(inputs.data(), static_cast<UINT>(inputs.size()));
    waitIdle();
}

void App::doubleClickAt(POINT screen) {
    bringToFront();
    requireVisibleAt(screen);
    moveTo(screen);
    INPUT inputs[4] = {};
    for (INPUT& input : inputs) {
        input.type = INPUT_MOUSE;
    }
    inputs[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    inputs[2].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    inputs[3].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    send(inputs, 4);
    waitIdle();
}

void App::doubleClick(const std::string& name) {
    doubleClickAt(find(name).center());
}

void App::type(const std::wstring& text) {
    bringToFront();
    for (wchar_t c : text) {
        INPUT inputs[2] = {};
        for (INPUT& input : inputs) {
            input.type = INPUT_KEYBOARD;
            input.ki.wScan = c;
            input.ki.dwFlags = KEYEVENTF_UNICODE;
        }
        inputs[1].ki.dwFlags |= KEYEVENTF_KEYUP;
        send(inputs, 2);
    }
    waitIdle();
}

void App::key(WORD virtualKey, bool ctrl, bool shift, bool alt) {
    pressKey(virtualKey, ctrl, shift, alt);
    waitIdle();
}

void App::pressKey(WORD virtualKey, bool ctrl, bool shift, bool alt) {
    bringToFront();
    std::vector<WORD> modifiers;
    if (ctrl) modifiers.push_back(VK_CONTROL);
    if (shift) modifiers.push_back(VK_SHIFT);
    if (alt) modifiers.push_back(VK_MENU);

    auto makeKey = [](WORD key, bool up) {
        INPUT input = {};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = key;
        input.ki.wScan = static_cast<WORD>(::MapVirtualKeyW(key, MAPVK_VK_TO_VSC));
        input.ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | (isExtendedKey(key) ? KEYEVENTF_EXTENDEDKEY : 0);
        return input;
    };

    std::vector<INPUT> inputs;
    for (WORD m : modifiers) inputs.push_back(makeKey(m, false));
    inputs.push_back(makeKey(virtualKey, false));
    inputs.push_back(makeKey(virtualKey, true));
    for (auto m = modifiers.rbegin(); m != modifiers.rend(); ++m) inputs.push_back(makeKey(*m, true));
    send(inputs.data(), static_cast<UINT>(inputs.size()));
}

void App::holdKey(WORD virtualKey, int repeats, int intervalMs) {
    bringToFront();
    INPUT down = {};
    down.type = INPUT_KEYBOARD;
    down.ki.wVk = virtualKey;
    down.ki.wScan = static_cast<WORD>(::MapVirtualKeyW(virtualKey, MAPVK_VK_TO_VSC));
    down.ki.dwFlags = isExtendedKey(virtualKey) ? KEYEVENTF_EXTENDEDKEY : 0;
    INPUT up = down;
    up.ki.dwFlags |= KEYEVENTF_KEYUP;

    // Key-down again with no key-up between: Windows marks each as an auto-repeat (lParam bit 30).
    if (intervalMs <= 0) {
        // One batch: the app can't drain the queue in between, so Windows folds the repeats into one
        // message whose repeat count is `repeats`.
        std::vector<INPUT> inputs(static_cast<size_t>(repeats > 1 ? repeats : 1), down);
        inputs.push_back(up);
        send(inputs.data(), static_cast<UINT>(inputs.size()));
    } else {
        for (int i = 0; i < repeats; ++i) {
            send(&down, 1);
            ::Sleep(static_cast<DWORD>(intervalMs));
        }
        send(&up, 1);
    }
    waitIdle();
}

void App::hoverText(const std::string& name, std::size_t offset) {
    POINT at = textPoint(name, offset);
    at.x += kHoverInset;
    hoverAt(at);
}

void App::hoverAt(POINT at) {
    bringToFront();
    requireVisibleAt(at);
    moveTo(POINT{ at.x + 1, at.y });   // two positions: the app hears of a move even if the pointer was there
    moveTo(at);
    waitIdle();
}

std::string App::messageBoxText() const {
    struct Search { DWORD pid; std::string text; } search = { pid_, {} };
    ::EnumWindows([](HWND window, LPARAM param) -> BOOL {
        auto* s = reinterpret_cast<Search*>(param);
        DWORD pid = 0;
        wchar_t name[16] = {};
        ::GetWindowThreadProcessId(window, &pid);
        ::GetClassNameW(window, name, 16);
        if (pid != s->pid || !::IsWindowVisible(window) || std::wstring(name) != L"#32770") {
            return TRUE;
        }
        ::EnumChildWindows(window, [](HWND child, LPARAM out) -> BOOL {
            wchar_t childClass[16] = {};
            ::GetClassNameW(child, childClass, 16);
            if (std::wstring(childClass) == L"Static") {
                char text[2048] = {};
                ::SendMessageTimeoutA(child, WM_GETTEXT, sizeof(text), reinterpret_cast<LPARAM>(text), SMTO_ABORTIFHUNG, 2000, nullptr);
                *reinterpret_cast<std::string*>(out) += text;
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&s->text));
        return s->text.empty() ? TRUE : FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.text;
}

void App::requestClose() {
    ::PostMessageW(mainWindow(), WM_CLOSE, 0, 0);
}

bool App::agreesToShutdown(std::wstring& reason) const {
    reason.clear();
    DWORD_PTR answer = 0;
    if (!::SendMessageTimeoutW(mainWindow(), WM_QUERYENDSESSION, 0, 0, SMTO_ABORTIFHUNG, 5000, &answer)) {
        throw std::runtime_error("no answer to WM_QUERYENDSESSION");
    }
    wchar_t text[256] = {};
    DWORD size = 256;
    if (::ShutdownBlockReasonQuery(mainWindow(), text, &size)) {
        reason = text;
    }
    return answer != 0;
}

void App::cancelShutdown() const {
    DWORD_PTR answer = 0;
    ::SendMessageTimeoutW(mainWindow(), WM_ENDSESSION, FALSE, 0, SMTO_ABORTIFHUNG, 5000, &answer);
}

std::string App::tooltipText() const {
    struct Search { DWORD pid; std::string text; } search = { pid_, {} };
    ::EnumWindows([](HWND window, LPARAM param) -> BOOL {
        auto* s = reinterpret_cast<Search*>(param);
        DWORD pid = 0;
        wchar_t name[64] = {};
        ::GetWindowThreadProcessId(window, &pid);
        ::GetClassNameW(window, name, 64);
        if (pid != s->pid || !::IsWindowVisible(window) || std::wstring(name) != kTooltipClass) {
            return TRUE;
        }
        char text[1024] = {};
        ::SendMessageTimeoutA(window, WM_GETTEXT, sizeof(text), reinterpret_cast<LPARAM>(text), SMTO_ABORTIFHUNG, 2000, nullptr);
        s->text = text;
        return s->text.empty() ? TRUE : FALSE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.text;
}

void App::wheel(const std::string& name, int notches) {
    POINT center = find(name).center();
    bringToFront();
    requireVisibleAt(center);
    moveTo(center);
    INPUT input = {};
    input.type = INPUT_MOUSE;
    input.mi.dwFlags = MOUSEEVENTF_WHEEL;
    input.mi.mouseData = static_cast<DWORD>(notches * WHEEL_DELTA);
    send(&input, 1);
    waitIdle();
}

void App::drag(POINT from, POINT to, bool shift, bool settle) {
    bringToFront();
    requireVisibleAt(from);
    moveTo(from);
    INPUT down = {};
    down.type = INPUT_MOUSE;
    down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    send(&down, 1);
    const int steps = 10;   // a real drag passes through points; some controls need the moves
    try {
        for (int i = 1; i <= steps; ++i) {
            moveTo(POINT{ from.x + (to.x - from.x) * i / steps, from.y + (to.y - from.y) * i / steps });
            waitIdle();
        }
    } catch (...) {
        INPUT release = {};   // never leave the button held, whatever stopped the drag
        release.type = INPUT_MOUSE;
        release.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        ::SendInput(1, &release, sizeof(INPUT));
        throw;
    }
    INPUT shiftKey = {};
    shiftKey.type = INPUT_KEYBOARD;
    shiftKey.ki.wVk = VK_SHIFT;
    if (shift) {
        send(&shiftKey, 1);
        ::Sleep(60);
    }
    INPUT up = {};
    up.type = INPUT_MOUSE;
    up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    send(&up, 1);
    if (shift) {
        ::Sleep(60);
        shiftKey.ki.dwFlags = KEYEVENTF_KEYUP;
        send(&shiftKey, 1);
    }
    if (settle) {
        waitIdle();
    }
}

void App::dragAndDrop(POINT from, POINT to, bool shift) {
    bringToFront();
    requireVisibleAt(from);
    moveTo(from);
    INPUT down = {};
    down.type = INPUT_MOUSE;
    down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    send(&down, 1);
    const int steps = 20;
    try {
        for (int i = 1; i <= steps; ++i) {
            moveTo(POINT{ from.x + (to.x - from.x) * i / steps, from.y + (to.y - from.y) * i / steps });
            ::Sleep(40);
        }
        ::Sleep(150);   // let the target see the hover before the drop
    } catch (...) {
        INPUT release = {};
        release.type = INPUT_MOUSE;
        release.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        ::SendInput(1, &release, sizeof(INPUT));
        throw;
    }
    INPUT shiftKey = {};
    shiftKey.type = INPUT_KEYBOARD;
    shiftKey.ki.wVk = VK_SHIFT;
    if (shift) {
        send(&shiftKey, 1);
        ::Sleep(60);
    }
    INPUT up = {};
    up.type = INPUT_MOUSE;
    up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    send(&up, 1);
    if (shift) {
        ::Sleep(60);
        shiftKey.ki.dwFlags = KEYEVENTF_KEYUP;
        send(&shiftKey, 1);
    }
    ::Sleep(200);
    waitIdle();
}

void App::dragWindowBy(int dx, int dy) {
    RECT rect = windowRect();
    UINT dpi = windowDpi();
    dragFrame({ (rect.left + rect.right) / 2, rect.top + static_cast<LONG>(12 * dpi / 96) }, dx, dy);   // inside the title bar
}

void App::dragCornerBy(int dx, int dy) {
    RECT rect = {};   // without the invisible border
    ::DwmGetWindowAttribute(mainWindow(), DWMWA_EXTENDED_FRAME_BOUNDS, &rect, sizeof(rect));
    dragFrame({ rect.right - 2, rect.bottom - 2 }, dx, dy);
}

void App::dragFrame(POINT from, int dx, int dy) {
    bringToFront();
    requireVisibleAt(from);
    moveTo(from);
    INPUT down = {};
    down.type = INPUT_MOUSE;
    down.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    send(&down, 1);
    // This runs the OS's modal move or size loop, which `idle` can't answer in: pace with sleeps instead.
    const int steps = 20;
    try {
        for (int i = 1; i <= steps; ++i) {
            moveTo(POINT{ from.x + dx * i / steps, from.y + dy * i / steps });
            ::Sleep(40);
        }
    } catch (...) {
        INPUT release = {};
        release.type = INPUT_MOUSE;
        release.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        ::SendInput(1, &release, sizeof(INPUT));
        throw;
    }
    INPUT up = {};
    up.type = INPUT_MOUSE;
    up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    send(&up, 1);
    ::Sleep(200);
    waitIdle();
}

void App::drag(const std::string& name, int dx, int dy) {
    POINT from = find(name).center();
    drag(from, POINT{ from.x + dx, from.y + dy });
}

}
