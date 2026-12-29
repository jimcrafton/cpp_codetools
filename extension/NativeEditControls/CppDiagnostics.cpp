#include "CppDiagnostics.h"
#include "Settings.h"
#include "TextEncoding.h"
#include "WorkspaceInfo.h"

#include <cpptools/localfiles.h>
#include <cpptools_analysis/macroanalysis.h>
#include <lex/cpp_lexer.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <thread>

namespace CodeToolsVsix
{
    namespace
    {
        bool wanted(const cpptools::Diagnostic& diagnostic, const DiagnosticFilter& filter)
        {
            if (!diagnostic.fromMainFile) {
                return false;
            }
            const bool error = diagnostic.severity == cpptools::Severity::Error || diagnostic.severity == cpptools::Severity::Fatal;
            const bool warning = diagnostic.severity == cpptools::Severity::Warning && filter.warnings;
            if (!error && !warning) {
                return false;
            }
            if (!filter.syntaxOnly) {
                return true;
            }
            if (diagnostic.message.find("file not found") != std::string::npos) {
                return false;
            }
            return diagnostic.category == "Parse Issue" || diagnostic.category == "Lexical or Preprocessor Issue";
        }

        bool skippable(const lex::Token& token)
        {
            return lex::isTrivia(token.cls) || token.cls == lex::TokenClass::Comment;
        }
    }

    std::vector<std::size_t> utf8ToWideOffsets(const std::string& utf8, const std::wstring& wide,
        const std::vector<std::size_t>& byteOffsets)
    {
        std::vector<std::size_t> result(byteOffsets.size(), wide.size());
        std::vector<std::size_t> order(byteOffsets.size());
        std::iota(order.begin(), order.end(), std::size_t(0));
        std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return byteOffsets[a] < byteOffsets[b]; });

        std::size_t byte = 0;
        std::size_t units = 0;   // UTF-16 code units before `byte`
        std::size_t next = 0;
        while (next < order.size()) {
            while (next < order.size() && byteOffsets[order[next]] <= byte) {
                result[order[next]] = units < wide.size() ? units : wide.size();
                ++next;
            }
            if (byte >= utf8.size()) {
                break;
            }
            const unsigned char lead = static_cast<unsigned char>(utf8[byte]);
            std::size_t length = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
            length = length < utf8.size() - byte ? length : utf8.size() - byte;
            byte += length;
            units += length == 4 ? 2 : 1;   // a supplementary character is a surrogate pair
        }
        return result;
    }

    std::vector<newui::text::TextStyleRange> diagnosticRanges(const std::wstring& wide, const std::string& utf8,
        const std::vector<cpptools::Diagnostic>& diagnostics, const DiagnosticFilter& filter)
    {
        std::vector<const cpptools::Diagnostic*> chosen;
        std::vector<std::size_t> byteOffsets;
        for (const cpptools::Diagnostic& diagnostic : diagnostics) {
            if (wanted(diagnostic, filter)) {
                chosen.push_back(&diagnostic);
                byteOffsets.push_back(diagnostic.location.offset);
                byteOffsets.push_back(diagnostic.rangeEndOffset);
            }
        }
        std::vector<newui::text::TextStyleRange> ranges;
        if (chosen.empty()) {
            return ranges;
        }
        const std::vector<std::size_t> offsets = utf8ToWideOffsets(utf8, wide, byteOffsets);

        lex::CppLexer lexer(wide);
        const std::vector<lex::Token> tokens = lexer.tokenize();

        for (std::size_t i = 0; i < chosen.size(); ++i) {
            const std::size_t start = offsets[2 * i];
            const std::size_t rangeEnd = chosen[i]->rangeEndOffset > chosen[i]->location.offset ? offsets[2 * i + 1] : 0;
            std::size_t from = start;
            std::size_t length = 0;
            if (rangeEnd > start) {
                length = rangeEnd - start;
            } else if (chosen[i]->message.find("extra tokens") != std::string::npos) {
                // Reported at the gap before the junk: the junk is the first significant token from
                // there to the end of its line.
                const auto first = std::find_if(std::lower_bound(tokens.begin(), tokens.end(), start,
                        [](const lex::Token& token, std::size_t offset) { return token.end() <= offset; }),
                    tokens.end(), [](const lex::Token& token) { return !skippable(token); });
                if (first != tokens.end()) {
                    from = first->offset;
                    std::size_t end = from;
                    while (end < wide.size() && wide[end] != L'\n' && wide[end] != L'\r') {
                        ++end;
                    }
                    length = end - from;
                }
            } else {
                // The token it points at; or, when that's a gap, the significant token before it.
                // The last token starting at or before the point; if it's whitespace or a comment
                // (or the point is past its end), the significant one before that.
                const auto after = std::upper_bound(tokens.begin(), tokens.end(), start,
                    [](std::size_t offset, const lex::Token& token) { return offset < token.offset; });
                std::ptrdiff_t at = (after - tokens.begin()) - 1;
                while (at >= 0 && skippable(tokens[static_cast<std::size_t>(at)])) {
                    --at;
                }
                if (at >= 0) {
                    from = tokens[static_cast<std::size_t>(at)].offset;
                    length = tokens[static_cast<std::size_t>(at)].length;
                }
            }
            const char* style = chosen[i]->severity == cpptools::Severity::Warning ? kWarningStyleName : kProblemStyleName;
            const auto same = std::find_if(ranges.begin(), ranges.end(), [&](const newui::text::TextStyleRange& range) {
                return range.start == from && range.length == (length != 0 ? length : 1);
            });
            if (same == ranges.end()) {
                const std::size_t before = ranges.size();
                addProblemRange(ranges, wide.size(), from, length, style);
                if (ranges.size() > before) {
                    ranges.back().annotation = chosen[i]->message;   // shown after the line, like an error lens
                }
            } else if (std::string(style) == kProblemStyleName) {
                same->style = style;   // an error and a warning on one spot: the error shows
                same->annotation = chosen[i]->message;   // ... and so does its message
            }
        }
        return ranges;
    }

    std::vector<CppProblem> cppProblems(const std::wstring& wide, const std::string& utf8,
        const std::vector<cpptools::Diagnostic>& diagnostics, const DiagnosticFilter& filter)
    {
        std::vector<const cpptools::Diagnostic*> chosen;
        std::vector<std::size_t> bytes;
        for (const cpptools::Diagnostic& diagnostic : diagnostics) {
            if (!wanted(diagnostic, filter)) {
                continue;
            }
            chosen.push_back(&diagnostic);
            bytes.push_back(diagnostic.location.offset);
            for (const std::vector<cpptools::FixItHint>& fix : diagnostic.fixes) {
                for (const cpptools::FixItHint& hint : fix) {
                    bytes.push_back(hint.offset);
                    bytes.push_back(hint.endOffset);
                }
            }
        }
        std::vector<CppProblem> problems;
        if (chosen.empty()) {
            return problems;
        }
        const std::vector<std::size_t> offsets = utf8ToWideOffsets(utf8, wide, bytes);
        std::vector<std::size_t> starts{ 0 };
        for (std::size_t at = wide.find(L'\n'); at != std::wstring::npos; at = wide.find(L'\n', at + 1)) {
            starts.push_back(at + 1);
        }
        const auto lineOf = [&starts](std::size_t offset) {
            return static_cast<std::size_t>(std::upper_bound(starts.begin(), starts.end(), offset) - starts.begin());
        };
        std::size_t next = 0;
        for (const cpptools::Diagnostic* diagnostic : chosen) {
            CppProblem problem;
            problem.isError = diagnostic->severity != cpptools::Severity::Warning;
            problem.message = diagnostic->message;
            problem.option = diagnostic->option;
            const std::size_t where = offsets[next++];
            problem.line = lineOf(where);
            problem.column = where - starts[problem.line - 1] + 1;
            for (const std::vector<cpptools::FixItHint>& hints : diagnostic->fixes) {
                struct Piece { std::size_t begin; std::size_t end; const std::string* text; };
                std::vector<Piece> pieces;
                for (const cpptools::FixItHint& hint : hints) {
                    pieces.push_back({ offsets[next], offsets[next + 1], &hint.text });
                    next += 2;
                }
                std::stable_sort(pieces.begin(), pieces.end(), [](const Piece& a, const Piece& b) { return a.begin < b.begin; });
                CppFix fix;
                const std::size_t begin = pieces.front().begin;
                std::size_t end = begin;
                bool apart = true;
                for (const Piece& piece : pieces) {
                    if (piece.begin < end) {
                        apart = false;
                        break;
                    }
                    fix.with += wideToUtf8(wide.substr(end, piece.begin - end)) + *piece.text;
                    end = piece.end;
                }
                if (!apart) {
                    continue;
                }
                fix.replace = wideToUtf8(wide.substr(begin, end - begin));
                fix.line = lineOf(begin);
                fix.column = begin - starts[fix.line - 1] + 1;
                fix.endLine = lineOf(end);
                fix.endColumn = end - starts[fix.endLine - 1] + 1;
                const std::size_t from = starts[fix.line - 1];
                std::size_t to = wide.find_first_of(L"\r\n", end);
                to = to == std::wstring::npos ? wide.size() : to;
                fix.context = wideToUtf8(wide.substr(from, to - from));
                problem.fixes.push_back(std::move(fix));
            }
            problems.push_back(std::move(problem));
        }
        return problems;
    }

    std::vector<FunctionRange> functionRanges(const std::wstring& wide, const std::string& utf8,
        const std::vector<cpptools::FunctionExtent>& extents)
    {
        std::vector<std::size_t> byteOffsets;
        byteOffsets.reserve(extents.size() * 2);
        for (const cpptools::FunctionExtent& extent : extents) {
            byteOffsets.push_back(extent.start);
            byteOffsets.push_back(extent.end);
        }
        const std::vector<std::size_t> offsets = utf8ToWideOffsets(utf8, wide, byteOffsets);
        std::vector<FunctionRange> ranges;
        ranges.reserve(extents.size());
        for (std::size_t i = 0; i < extents.size(); ++i) {
            ranges.push_back(FunctionRange{ utf8ToWide(extents[i].name), offsets[2 * i], offsets[2 * i + 1] });
        }
        return ranges;
    }

    std::filesystem::path& CppDocument::testHold()
    {
        static std::filesystem::path file;
        return file;
    }

    void CppDocument::setTestHold(std::filesystem::path file)
    {
        testHold() = std::move(file);
    }

    cpptools::Session& CppDocument::session()
    {
        std::error_code ignored;
        while (!testHold().empty() && std::filesystem::exists(testHold(), ignored)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        return session_;
    }

    void CppDocument::setPath(std::string path)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        path_ = std::move(path);
        flagsValid_ = false;
    }

    bool CppDocument::hasPath() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return !path_.empty();
    }

    cpptools::CompileFlags CppDocument::flags() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // Looked up again when what the explorer read from CMake changed since (it arrives after the build tree is read).
        const unsigned settingsVersion = WorkspaceInfo::instance().compileSettingsVersion();
        if (!flagsValid_ || flagsSettingsVersion_ != settingsVersion) {
            flags_ = path_.empty() ? cpptools::CompileFlags{ cpptools::defaultCompileArgs(), std::string() }
                                   : WorkspaceInfo::instance().compileFlagsFor(path_);
            flagsValid_ = true;
            flagsSettingsVersion_ = settingsVersion;
        }
        return flags_;
    }

    std::string CppDocument::path() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!path_.empty()) {
            return path_;
        }
        if (untitledPath_.empty()) {
            namespace fs = std::filesystem;
            std::error_code error;
            const fs::path file = fs::temp_directory_path(error) / ("codetools_untitled_" +
                std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "_" +
                std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".cpp");
            if (!error) {
                std::ofstream(file, std::ios::binary);   // an empty file
            }
            untitledPath_ = file.string();
        }
        return untitledPath_;
    }

    CppDocument::~CppDocument()
    {
        if (!untitledPath_.empty()) {
            std::error_code ignored;
            std::filesystem::remove(untitledPath_, ignored);
        }
    }

    static std::vector<newui::text::TextStyleRange> inactiveRanges(const std::wstring& text, const cpptools_analysis::MacroAnalysis& analysis,
        bool notes);

    std::vector<newui::text::TextStyleRange> inactiveRanges(const std::wstring& text, const std::string& path, const std::string& utf8,
        const std::vector<std::string>& args, bool notes)
    {
        return inactiveRanges(text, cpptools_analysis::analyzeMacros(utf8, path, cpptools::LocalFiles::instance().guard(path, args)), notes);
    }

    static std::vector<newui::text::TextStyleRange> inactiveRanges(const std::wstring& text, const cpptools_analysis::MacroAnalysis& analysis,
        bool notes)
    {
        std::vector<newui::text::TextStyleRange> ranges;
        if (!analysis.ok || analysis.inactive.empty()) {
            return ranges;
        }
        // where each 1-based line starts, and how long it is without its line break
        std::vector<std::pair<std::size_t, std::size_t>> lines;
        for (std::size_t start = 0; start <= text.size();) {
            std::size_t end = text.find(L'\n', start);
            const std::size_t next = end == std::wstring::npos ? text.size() + 1 : end + 1;
            if (end == std::wstring::npos) end = text.size();
            std::size_t length = end - start;
            if (length > 0 && text[start + length - 1] == L'\r') --length;
            lines.emplace_back(start, length);
            start = next;
        }
        for (const cpptools_analysis::InactiveRegion& region : analysis.inactive) {
            // said once, at the end of the region's first line
            std::string reason = "inactive";
            for (std::size_t i = 0; i < region.macros.size(); ++i) reason += (i == 0 ? ": depends on " : ", ") + region.macros[i];
            for (std::size_t line = region.startLine; line <= region.endLine && line >= 1 && line <= lines.size(); ++line) {
                const auto [start, length] = lines[line - 1];
                // an empty line still carries the tint, on its break
                ranges.push_back({ start, length == 0 ? 1 : length, kInactiveStyleName, notes && line == region.startLine ? reason : std::string() });
            }
        }
        return ranges;
    }

    std::set<std::string> CppDocument::macroNames() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return macroNames_;
    }

    void CppDocument::setMacroNames(std::set<std::string> names)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        macroNames_ = std::move(names);
    }

    std::vector<HighlightDocument::Colors> semanticColors(const std::wstring& wide, const std::vector<cpptools::SemanticToken>& tokens,
        std::size_t from, std::size_t to)
    {
        constexpr std::size_t kStretch = 64 * 1024;   // what the UI thread takes at a time
        std::vector<std::size_t> places;
        places.reserve(tokens.size() * 2);
        for (const cpptools::SemanticToken& token : tokens) {
            places.push_back(token.offset);
            places.push_back(token.offset + token.length);
        }
        const std::vector<std::size_t> offsets = utf16OffsetsOf(wide, places);
        std::vector<HighlightDocument::Colors> stretches;
        std::size_t next = 0;
        while (from < to) {
            HighlightDocument::Colors stretch;
            stretch.from = from;
            stretch.to = to;
            if (to - from > kStretch) {
                const std::size_t line = wide.find(L'\n', from + kStretch);
                stretch.to = line == std::wstring::npos || line + 1 > to ? to : line + 1;
            }
            for (; next < tokens.size() && offsets[2 * next] < stretch.to; ++next) {
                const std::size_t start = offsets[2 * next];
                if (start >= from && offsets[2 * next + 1] <= stretch.to) {
                    stretch.tokens.append({ start, offsets[2 * next + 1] - start,
                        static_cast<std::uint16_t>(EditorAppearance::semanticIndex(tokens[next].kind, tokens[next].modifiers)) });
                }
            }
            from = stretch.to;
            stretches.push_back(std::move(stretch));
        }
        return stretches;
    }

    // What `document`'s session knows of the names in the lines from..to (UTF-16).
    static void giveMeanings(const std::wstring& text, CppDocument& document, const cpptools::MacroPlaces& macros, std::size_t from,
        std::size_t to, const OverlayAsk& ask)
    {
        const std::size_t first = utf8LengthOf(text, from);
        const std::size_t last = utf8LengthOf(text, to);
        for (HighlightDocument::Colors& stretch : semanticColors(text, document.session().semanticTokens(first, last, macros), from, to)) {
            if (ask.stale && ask.stale()) {
                return;
            }
            ask.give(std::move(stretch));
        }
    }

    HighlightOverlay analyzeCppDiagnostics(const std::wstring& text, const std::shared_ptr<CppDocument>& document,
        const DiagnosticFilter& filter, const OverlayAsk& ask)
    {
        HighlightOverlay overlay;
        try {
            const std::string utf8 = wideToUtf8(text);
            const cpptools::CompileFlags flags = document->flags();
            const cpptools::ParseResult result = document->session().update(document->path(), utf8, flags.args);
            if (result.stopped) {   // not the preprocessor below either: it is the same clang, with nothing to recover from a crash
                overlay.extra = CppAnalysis{};
                return overlay;
            }
            const bool meanings = ask.give && Settings::instance().getBool(Settings::kSemanticHighlighting);
            cpptools::MacroPlaces macros;
            if (meanings && ask.visibleTo > ask.visibleFrom && ask.visibleTo <= text.size()) {
                macros.names = document->macroNames();
                giveMeanings(text, *document, macros, ask.visibleFrom, ask.visibleTo, ask);
            }
            // With the project's own flags the includes resolve, so what's left is real.
            DiagnosticFilter effective = filter;
            if (flags.fromProject() && filter.followProjectFlags) {
                effective.syntaxOnly = false;
            }
            overlay.ranges = diagnosticRanges(text, utf8, result.diagnostics, effective);
            const cpptools_analysis::MacroAnalysis preprocessed = cpptools_analysis::analyzeMacros(utf8, document->path(),
                cpptools::LocalFiles::instance().guard(document->path(), flags.args));
            if (meanings && !(ask.stale && ask.stale())) {
                if (preprocessed.ok) {
                    macros.names.clear();
                    for (const cpptools_analysis::MacroNamePlace& place : preprocessed.names) {
                        macros.at[place.offset] = macros.at[place.offset] || place.definition;
                    }
                    std::set<std::string> names;
                    for (const auto& place : macros.at) {
                        std::size_t end = place.first;
                        while (end < utf8.size() && (std::isalnum(static_cast<unsigned char>(utf8[end])) != 0 || utf8[end] == '_')) {
                            ++end;
                        }
                        names.insert(utf8.substr(place.first, end - place.first));
                    }
                    document->setMacroNames(std::move(names));
                }
                giveMeanings(text, *document, macros, 0, text.size(), ask);
            }
            const std::vector<newui::text::TextStyleRange> skipped = inactiveRanges(text, preprocessed,
                Settings::instance().getBool(Settings::kInactiveNotes));
            overlay.ranges.insert(overlay.ranges.end(), skipped.begin(), skipped.end());
            overlay.extra = CppAnalysis{ functionRanges(text, utf8, document->session().functionDefinitions()),
                cppProblems(text, utf8, result.diagnostics, effective) };
        } catch (...) {
            // A failed parse: no squiggles this time.
        }
        return overlay;
    }
}
