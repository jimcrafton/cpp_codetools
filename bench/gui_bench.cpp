// codetools_bench_gui: how the editor in the real IDE responds, driven like the GUI tests (real input through
// SendInput, questions over the automation pipe; see guitest/GuiDriver.h).
//
//   codetools_bench_gui --file <large source file> [--small <small source file>] [--flags <compile_flags.txt>]
//                       [--keystrokes N] [--key-gap-ms N] [--pages N] [--settle-ms N] [--exe <codetools.exe>]
//                       [--no-control] [--label name] [--out results.json] [--unattended]
//
// Each file (a small one first, as the control, then the large one) gets its own IDE: a temp folder holding a copy of
// the file (and the flags, so libclang parses it as in its own tree), opened from the explorer. Then: page down, type,
// press Enter, delete, jump to the end and back, each timed from the input to the app being idle again. Last, at the top
// and then at the end of the file: letters and Enter with --key-gap-ms between them (time for a highlight pass to land),
// and fast typing, where "behind" is how long after the last key the app is idle again.
//
// The times include the driver's own overhead (bringing the window forward, SendInput, the pipe's round trip). The
// "idle" baseline measures that overhead alone; "net" figures subtract its median. Compare the large file with the
// small one: the difference is what the file's size costs.
//
// Needs a desktop nobody is using while it runs (it moves the real cursor and types). --unattended turns off the
// driver's check for someone else's input, for a VM or a build machine.

#include "GuiDriver.h"
#include "bench_util.h"

#include <timeapi.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;

struct GuiOptions {
    fs::path file;
    fs::path control;
    fs::path flags;
    std::size_t keystrokes = 100;
    std::size_t pages = 40;
    std::size_t settleMs = 3000;
    std::size_t keyGapMs = 0;       // between two of the letters typed at the top and the end
    std::string exe = CODETOOLS_EXE;
    bool withControl = true;
    std::string label;
    std::string out;
};

void usage() {
    std::cerr << "usage: codetools_bench_gui --file <large source file> [--small <small source file>]\n"
                 "         [--flags <compile_flags.txt>] [--keystrokes N] [--key-gap-ms N] [--pages N] [--settle-ms N]\n"
                 "         [--exe <codetools.exe>] [--no-control]\n"
                 "         [--label name] [--out results.json] [--unattended]\n";
}

const char* kSmallSource =
    "#include <string>\n"
    "#include <vector>\n"
    "\n"
    "namespace bench {\n"
    "\n"
    "struct Item {\n"
    "    std::string name;\n"
    "    int count = 0;\n"
    "};\n"
    "\n"
    "int total(const std::vector<Item>& items) {\n"
    "    int sum = 0;\n"
    "    for (const Item& item : items) {\n"
    "        sum += item.count;\n"
    "    }\n"
    "    return sum;\n"
    "}\n"
    "\n"
    "} // namespace bench\n";

// A temp folder with one project in it, removed again.
class BenchFolder {
public:
    BenchFolder() {
        path_ = fs::temp_directory_path() / ("codetools_bench_" + std::to_string(::GetTickCount64()));
        fs::create_directories(path_ / "project");
    }
    ~BenchFolder() {
        std::error_code ignored;
        fs::remove_all(path_, ignored);
    }
    BenchFolder(const BenchFolder&) = delete;
    BenchFolder& operator=(const BenchFolder&) = delete;

    fs::path project() const { return path_ / "project"; }
    fs::path session() const { return path_ / "session.json5"; }

private:
    fs::path path_;
};

double ms(std::chrono::steady_clock::time_point start) {
    return bench::msSince(start);
}

// Polls `done` every 100 ms until it is true or `timeout` passes; exceptions count as "not yet" (as in the GUI tests).
template <typename F>
bool waitFor(std::chrono::milliseconds timeout, F&& done) {
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        try {
            if (done()) {
                return true;
            }
        } catch (const std::exception&) {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

// The first non-blank line of `text` (without its line end), at most 60 bytes: what to look for in the editor.
std::string firstLine(const std::string& text) {
    std::size_t start = 0;
    while (start < text.size()) {
        std::size_t end = text.find('\n', start);
        if (end == std::string::npos) {
            end = text.size();
        }
        std::string line = text.substr(start, end - start);
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.find_first_not_of(" \t") != std::string::npos) {
            return line.size() > 60 ? line.substr(0, 60) : line;
        }
        start = end + 1;
    }
    return std::string();
}

template <typename F>
std::vector<double> repeat(std::size_t count, F&& step) {
    std::vector<double> samples;
    samples.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto start = std::chrono::steady_clock::now();
        step();
        samples.push_back(ms(start));
    }
    return samples;
}

void writeProcess(bench::Json& out, const std::string& key, const guitest::App::ProcessUse& use) {
    out.beginObject(key);
    out.value("privateMB", static_cast<double>(use.privateBytes) / (1024.0 * 1024.0));
    out.value("workingSetMB", static_cast<double>(use.workingSet) / (1024.0 * 1024.0));
    out.value("handles", static_cast<std::size_t>(use.handles));
    out.value("userObjects", static_cast<std::size_t>(use.userObjects));
    out.value("gdiObjects", static_cast<std::size_t>(use.gdiObjects));
    out.endObject();
}

// Net figures: the samples' median and p95 less the idle round trip's median.
void writeTimed(bench::Json& out, const std::string& key, const std::vector<double>& samples, double idleMedian) {
    const bench::Stats stats = bench::summarize(samples);
    out.beginObject(key);
    out.value("count", stats.count);
    out.value("median", stats.median);
    out.value("p95", stats.p95);
    out.value("max", stats.max);
    out.value("netMedian", stats.median > idleMedian ? stats.median - idleMedian : 0.0);
    out.value("netP95", stats.p95 > idleMedian ? stats.p95 - idleMedian : 0.0);
    out.endObject();
}

constexpr int kFastKeys = 40;
constexpr int kFastKeyIntervalMs = 33;

// Letters, Enters and fast typing where the caret is.
void typeAt(const GuiOptions& options, guitest::App& app, const std::string& where, double idleMedian, bench::Json& out) {
    const auto spaced = [&](std::size_t count, auto&& press) {
        std::vector<double> samples;
        for (std::size_t i = 0; i < count; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(options.keyGapMs));
            const auto start = std::chrono::steady_clock::now();
            press();
            samples.push_back(ms(start));
        }
        return samples;
    };
    app.key(VK_END);
    writeTimed(out, "letter" + where + "Ms", spaced(options.keystrokes, [&]() { app.type(L"x"); }), idleMedian);
    std::this_thread::sleep_for(std::chrono::milliseconds(options.settleMs));
    app.waitIdle();
    const auto start = std::chrono::steady_clock::now();
    app.holdKey('X', kFastKeys, kFastKeyIntervalMs);
    out.value("fast" + where + "BehindMs", ms(start) - static_cast<double>((kFastKeys - 1) * kFastKeyIntervalMs));
    // Last: the letters above stay on the line the caret was on (a file that starts and ends with a comment has every
    // pass change that comment's font run).
    writeTimed(out, "enter" + where + "Ms", spaced(options.keystrokes / 2, [&]() { app.key(VK_RETURN); }), idleMedian);
    std::this_thread::sleep_for(std::chrono::milliseconds(options.settleMs));
    app.waitIdle();
}

// One IDE, one file: open it, then the timed steps. Writes one object into `out`.
void benchFile(const GuiOptions& options, const std::string& role, const fs::path& source, const std::string& text,
               bench::Json& out) {
    BenchFolder folder;
    const std::string name = source.filename().u8string();
    {
        std::ofstream copy(folder.project() / name, std::ios::binary);
        copy << text;
    }
    if (!options.flags.empty()) {
        fs::copy_file(options.flags, folder.project() / "compile_flags.txt", fs::copy_options::overwrite_existing);
    }

    out.beginObject();
    out.value("role", role);
    out.value("file", bench::pathText(source));
    out.value("kb", static_cast<double>(text.size()) / 1024.0);
    std::size_t lines = 1;
    for (char c : text) {
        if (c == '\n') {
            ++lines;
        }
    }
    out.value("lines", lines);

    auto start = std::chrono::steady_clock::now();
    guitest::App app(options.exe, { folder.project().u8string(), "--session", folder.session().u8string(), "--no-mcp" });
    app.waitIdle();
    out.value("launchToIdleMs", ms(start));
    writeProcess(out, "processAtStart", app.processUse());

    // The driver's own round trip, nothing for the app to do.
    const std::vector<double> idle = repeat(50, [&]() { app.waitIdle(); });
    const double idleMedian = bench::summarize(idle).median;
    out.stats("idleRoundTripMs", bench::summarize(idle));

    // The explorer on Files (a fresh session can start in another of its modes), which it lists in the background.
    app.clickSegment("explorerModes", 0);
    app.waitIdle();
    start = std::chrono::steady_clock::now();
    if (!waitFor(std::chrono::seconds(30), [&]() { app.findRow("explorerTree", name); return true; })) {
        throw std::runtime_error("no row for " + name + " in the explorer after 30 s");
    }
    out.value("explorerReadyMs", ms(start));

    // Open: from the double-click until the editor holds the file's text and the app is idle.
    const std::string expected = firstLine(text);
    start = std::chrono::steady_clock::now();
    app.doubleClickRow("explorerTree", name);
    if (!waitFor(std::chrono::seconds(60), [&]() { return app.textOf("cppEditorText").find(expected) != std::string::npos; })) {
        throw std::runtime_error("the editor did not show " + name + " within 60 s");
    }
    app.waitIdle();
    const double openMs = ms(start);
    out.value("openToIdleMs", openMs);

    // libclang's first parse and the other background passes run after the editor is up; let them finish.
    std::this_thread::sleep_for(std::chrono::milliseconds(options.settleMs));
    app.waitIdle();
    writeProcess(out, "processAfterOpen", app.processUse());

    app.click("cppEditorText");
    app.key(VK_HOME, true);

    const std::vector<double> pageDown = repeat(options.pages, [&]() { app.key(VK_NEXT); });
    app.key(VK_END);
    const std::vector<double> typing = repeat(options.keystrokes, [&]() { app.type(L"x"); });
    const std::vector<double> enter = repeat(20, [&]() { app.key(VK_RETURN); });
    const std::vector<double> backspace = repeat(options.keystrokes + 20, [&]() { app.key(VK_BACK); });
    start = std::chrono::steady_clock::now();
    app.key(VK_END, true);
    const double toEnd = ms(start);
    start = std::chrono::steady_clock::now();
    app.key(VK_HOME, true);
    const double toStart = ms(start);

    writeTimed(out, "pageDownMs", pageDown, idleMedian);
    writeTimed(out, "keystrokeMs", typing, idleMedian);
    writeTimed(out, "enterMs", enter, idleMedian);
    writeTimed(out, "backspaceMs", backspace, idleMedian);
    out.value("ctrlEndMs", toEnd);
    out.value("ctrlHomeMs", toStart);

    typeAt(options, app, "Top", idleMedian, out);
    app.key(VK_END, true);
    typeAt(options, app, "End", idleMedian, out);

    // After the typing: let the reparse settle, then what the process holds.
    std::this_thread::sleep_for(std::chrono::milliseconds(options.settleMs));
    app.waitIdle();
    writeProcess(out, "processAtEnd", app.processUse());
    out.endObject();

    const bench::Stats keys = bench::summarize(typing);
    const bench::Stats pages = bench::summarize(pageDown);
    std::printf("%s %s (%zu lines): open %.0f ms; keystroke median %.1f ms (net %.1f), p95 %.1f; page down median %.1f ms "
                "(net %.1f); idle round trip %.1f ms\n",
                role.c_str(), name.c_str(), lines, openMs, keys.median,
                keys.median > idleMedian ? keys.median - idleMedian : 0.0, keys.p95, pages.median,
                pages.median > idleMedian ? pages.median - idleMedian : 0.0, idleMedian);
    // The app (and its process, through the driver's job object) goes away here, without saving the edits.
}

} // namespace

int main(int argc, char** argv) {
    GuiOptions options;
    try {
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            const bool hasValue = i + 1 < argc;
            if (arg == "--file" && hasValue) {
                options.file = fs::u8path(argv[++i]);
            } else if (arg == "--small" && hasValue) {
                options.control = fs::u8path(argv[++i]);
            } else if (arg == "--flags" && hasValue) {
                options.flags = fs::u8path(argv[++i]);
            } else if (arg == "--keystrokes" && hasValue) {
                options.keystrokes = static_cast<std::size_t>(std::stoull(argv[++i]));
            } else if (arg == "--pages" && hasValue) {
                options.pages = static_cast<std::size_t>(std::stoull(argv[++i]));
            } else if (arg == "--settle-ms" && hasValue) {
                options.settleMs = static_cast<std::size_t>(std::stoull(argv[++i]));
            } else if (arg == "--key-gap-ms" && hasValue) {
                options.keyGapMs = static_cast<std::size_t>(std::stoull(argv[++i]));
            } else if (arg == "--exe" && hasValue) {
                options.exe = argv[++i];
            } else if (arg == "--no-control") {
                options.withControl = false;
            } else if (arg == "--label" && hasValue) {
                options.label = argv[++i];
            } else if (arg == "--out" && hasValue) {
                options.out = argv[++i];
            } else if (arg == "--unattended") {
                guitest::App::userInputGuard = false;
            } else {
                usage();
                return 2;
            }
        }
    } catch (const std::exception&) {
        usage();
        return 2;
    }
    if (options.file.empty()) {
        usage();
        return 2;
    }

    bool ok = false;
    const std::string large = bench::readFile(options.file, ok);
    if (!ok) {
        std::cerr << "cannot read " << bench::pathText(options.file) << "\n";
        return 1;
    }
    std::string controlText = kSmallSource;
    fs::path smallPath = fs::u8path("small_bench.cpp");
    if (!options.control.empty()) {
        controlText = bench::readFile(options.control, ok);
        if (!ok) {
            std::cerr << "cannot read " << bench::pathText(options.control) << "\n";
            return 1;
        }
        smallPath = options.control;
    }

#ifndef NDEBUG
    std::cerr << "warning: this is a Debug build (and so is the codetools it drives); build Release for real numbers.\n";
#endif

    // Sleep() to the millisecond, for the fast typing's pace.
    ::timeBeginPeriod(1);

    bench::Json json;
    json.beginObject();
    json.value("label", options.label.empty() ? options.file.stem().u8string() : options.label);
    json.value("codetools", options.exe);
    json.value("keystrokes", options.keystrokes);
    json.value("pages", options.pages);
    json.value("settleMs", options.settleMs);
    json.value("keyGapMs", options.keyGapMs);
    json.value("flags", !options.flags.empty());
    json.beginArray("files");
    try {
        if (options.withControl) {
            benchFile(options, "control", smallPath, controlText, json);
        }
        benchFile(options, "large", options.file, large, json);
    } catch (const std::exception& e) {
        std::cerr << "codetools_bench_gui: " << e.what() << "\n";
        return 1;
    }
    json.endArray();
    json.endObject();

    if (!options.out.empty()) {
        std::ofstream out(fs::u8path(options.out), std::ios::binary);
        out << json.text() << "\n";
        if (!out) {
            std::cerr << "could not write " << options.out << "\n";
            return 1;
        }
        std::cout << "results: " << options.out << "\n";
    }
    return 0;
}
