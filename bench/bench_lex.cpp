// Lexing / highlighting phase.
//
// What the editor does today (HighlightController + analyzeCpp): after typing pauses for 50 ms, a worker builds a new
// lex::SyntaxHighlighter over the whole document and asks for the spans of every line. lex::SyntaxHighlighter can
// also be kept and edited (replace() marks only the touched lines dirty; spans() re-lexes lazily). This phase times
// both, so the numbers say whether keeping one highlighter per document (tracker CCE-11) is worth doing.
//
// Not timed here: the folds (cppFoldsFor) and turning spans into newui style ranges, which the editor's pass also does.

#include "bench_phases.h"

#include <lex/cpp_language.h>
#include <lex/highlight.h>

#include <algorithm>
#include <cstdio>
#include <iostream>

namespace bench {

namespace {

namespace fs = std::filesystem;

struct LexedFile {
    fs::path path;
    std::size_t bytes = 0;
    std::size_t lines = 0;
    double fullPassMs = 0.0;   // best of three whole-document passes
};

// Keeps the compiler from dropping the span lookups.
volatile std::size_t g_sink = 0;

// Spans of lines [first, last), as the editor's paint or pass asks for them.
void touchLines(lex::SyntaxHighlighter& highlighter, std::size_t first, std::size_t last) {
    std::size_t spans = 0;
    const std::size_t count = highlighter.lineCount();
    const std::size_t end = last < count ? last : count;
    for (std::size_t line = first; line < end; ++line) {
        spans += highlighter.spans(line).size();
    }
    g_sink = g_sink + spans;
}

// One whole-document pass, as analyzeCpp() runs it: a new highlighter, every line's spans.
double fullPass(const std::wstring& text, std::size_t& lines) {
    return timeMs([&]() {
        lex::SyntaxHighlighter highlighter(lex::cppLanguage());
        highlighter.setText(text);
        touchLines(highlighter, 0, highlighter.lineCount());
        lines = highlighter.lineCount();
    });
}

constexpr std::size_t kViewportLines = 60;

} // namespace

void runLexPhase(const Options& options, Json& out) {
    const std::vector<std::string> extensions = { ".h", ".hpp", ".hh", ".hxx", ".inc", ".inl", ".ipp", ".tcc",
                                                  ".c", ".cc", ".cpp", ".cxx" };
    std::cout << "lex: listing files under " << pathText(options.source) << "\n";
    const std::vector<fs::path> all = listFiles(options.source, extensions, options.skipFolders);

    // The sample: spread over the tree, plus the largest files (the ones that hurt).
    std::vector<std::pair<std::uintmax_t, fs::path>> bySize;
    bySize.reserve(all.size());
    for (const fs::path& path : all) {
        std::error_code ec;
        const std::uintmax_t size = fs::file_size(path, ec);
        if (!ec) {
            bySize.emplace_back(size, path);
        }
    }
    std::sort(bySize.begin(), bySize.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<fs::path> sample = spreadSample(all, options.lexLimit);
    for (std::size_t i = 0; i < bySize.size() && i < 20; ++i) {
        if (std::find(sample.begin(), sample.end(), bySize[i].second) == sample.end()) {
            sample.push_back(bySize[i].second);
        }
    }
    std::cout << "lex: " << all.size() << " files, lexing " << sample.size() << "\n";

    std::vector<LexedFile> lexed;
    std::vector<double> passMs;
    std::size_t totalBytes = 0;
    double totalMs = 0.0;
    for (const fs::path& path : sample) {
        bool ok = false;
        const std::string bytes = readFile(path, ok);
        if (!ok) {
            continue;
        }
        const std::wstring text = utf8ToWide(bytes);
        LexedFile file;
        file.path = path;
        file.bytes = bytes.size();
        double best = 0.0;
        for (std::size_t run = 0; run < 3; ++run) {
            const double ms = fullPass(text, file.lines);
            if (run == 0 || ms < best) {
                best = ms;
            }
        }
        file.fullPassMs = best;
        passMs.push_back(best);
        totalBytes += file.bytes;
        totalMs += best;
        lexed.push_back(file);
    }

    std::sort(lexed.begin(), lexed.end(), [](const LexedFile& a, const LexedFile& b) { return a.fullPassMs > b.fullPassMs; });
    const Stats passStats = summarize(passMs);
    const double mbPerSecond = totalMs > 0.0 ? (static_cast<double>(totalBytes) / (1024.0 * 1024.0)) / (totalMs / 1000.0) : 0.0;

    out.beginObject("lex");
    out.value("filesInTree", all.size());
    out.value("filesLexed", lexed.size());
    out.value("bytesLexed", totalBytes);
    out.value("throughputMBps", mbPerSecond);
    out.stats("fullPassMs", passStats);
    out.beginArray("slowestFiles");
    for (std::size_t i = 0; i < lexed.size() && i < 10; ++i) {
        out.beginObject();
        out.value("file", pathText(lexed[i].path));
        out.value("kb", static_cast<double>(lexed[i].bytes) / 1024.0);
        out.value("lines", lexed[i].lines);
        out.value("fullPassMs", lexed[i].fullPassMs);
        out.endObject();
    }
    out.endArray();

    std::printf("lex: %zu files, %.1f MB/s; whole-document pass median %.2f ms, p95 %.2f ms, max %.2f ms\n",
                lexed.size(), mbPerSecond, passStats.median, passStats.p95, passStats.max);

    // Incremental: the five largest files, one kept highlighter each.
    std::vector<fs::path> largest;
    for (std::size_t i = 0; i < bySize.size() && largest.size() < 5; ++i) {
        largest.push_back(bySize[i].second);
    }
    out.beginArray("incremental");
    for (const fs::path& path : largest) {
        bool ok = false;
        const std::string bytes = readFile(path, ok);
        if (!ok) {
            continue;
        }
        const std::wstring text = utf8ToWide(bytes);
        std::size_t lines = 0;
        const double whole = fullPass(text, lines);

        lex::SyntaxHighlighter highlighter(lex::cppLanguage());
        highlighter.setText(text);
        touchLines(highlighter, 0, highlighter.lineCount());

        // Typing in the middle of the file: one character, then the viewport's spans.
        const std::size_t middle = highlighter.lineCount() / 2;
        const std::size_t first = middle > kViewportLines / 2 ? middle - kViewportLines / 2 : 0;
        std::size_t offset = highlighter.lineStart(middle);
        std::vector<double> keystrokeMs;
        const std::size_t relexedBefore = highlighter.relexedLineCount();
        for (std::size_t k = 0; k < options.keystrokes; ++k) {
            keystrokeMs.push_back(timeMs([&]() {
                highlighter.replace(offset, 0, L"x");
                touchLines(highlighter, first, first + kViewportLines);
            }));
            ++offset;
        }
        const std::size_t relexedTyping = highlighter.relexedLineCount() - relexedBefore;

        // The worst edit: a raw string literal opened on the first line and never closed turns the rest of the file
        // into a string (a block comment would stop at the next */, often a few lines on). The viewport at the top,
        // then the rest of the file, then taking it out again (the whole file back to code).
        const std::wstring opener = L"R\"bench(";
        const std::size_t relexedBeforeOpen = highlighter.relexedLineCount();
        const double openTop = timeMs([&]() {
            highlighter.replace(0, 0, opener);
            touchLines(highlighter, 0, kViewportLines);
        });
        const double openAll = timeMs([&]() { touchLines(highlighter, 0, highlighter.lineCount()); });
        const std::size_t relexedOpen = highlighter.relexedLineCount() - relexedBeforeOpen;
        const double closeAll = timeMs([&]() {
            highlighter.replace(0, opener.size(), L"");
            touchLines(highlighter, 0, highlighter.lineCount());
        });

        const Stats typing = summarize(keystrokeMs);
        out.beginObject();
        out.value("file", pathText(path));
        out.value("kb", static_cast<double>(bytes.size()) / 1024.0);
        out.value("lines", lines);
        out.value("wholeDocumentPassMs", whole);
        out.stats("keptHighlighterKeystrokeMs", typing);
        out.value("linesRelexedWhileTyping", relexedTyping);
        out.value("openRawStringAtTopViewportMs", openTop);
        out.value("openRawStringAtTopRestOfFileMs", openAll);
        out.value("openRawStringLinesRelexed", relexedOpen);
        out.value("closeRawStringAtTopWholeFileMs", closeAll);
        out.endObject();

        std::printf("lex: %s (%zu lines): whole pass %.2f ms; kept highlighter %.3f ms/keystroke (p95 %.3f); "
                    "unclosed raw string at top: viewport %.2f ms, rest %.2f ms (%zu lines), undo %.2f ms\n",
                    pathText(path.filename()).c_str(), lines, whole, typing.median, typing.p95, openTop, openAll,
                    relexedOpen, closeAll);
    }
    out.endArray();
    out.endObject();
}

} // namespace bench
