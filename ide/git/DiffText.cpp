#include "DiffText.h"

#include "Declarations.h"

#include <claudepanel/text_diff.h>

#include <git/alignment.h>

#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <algorithm>
#include <memory>

namespace codetools
{
    using newui::UIColorManager;
    using newui::UIColorRole;

    namespace
    {
        using Kind = git::AlignedLine::Kind;

        // One version's lines as its language has them.
        class Side
        {
        public:
            Side(std::vector<std::wstring> lines, const lex::Language* language) : lines_(std::move(lines))
            {
                if (language != nullptr)
                {
                    std::wstring text;
                    for (const std::wstring& line : lines_)
                    {
                        text += line + L"\n";
                    }
                    std::replace(text.begin(), text.end(), L'\r', L' ');   // not a line end here
                    highlighter_ = std::make_unique<lex::SyntaxHighlighter>(*language);
                    highlighter_->setText(std::move(text));
                }
            }

            const std::wstring& line(std::size_t at) const { return lines_[at]; }
            bool blank(std::size_t at) const { return git::indentOf(lines_[at]) == lines_[at].size(); }
            // Starts inside a string: the spaces before it are part of that.
            bool inString(std::size_t at)
            {
                if (highlighter_ == nullptr || highlighter_->spans(at).empty())
                {
                    return false;
                }
                const lex::HighlightSpan& first = highlighter_->spans(at).front();
                return first.column == 0 && first.style == lex::StyleId::String && (first.flags & lex::TokenFlag_Resumed) != 0;
            }
            void color(std::size_t at, std::size_t offset, std::vector<DiffText::Colored>& out)
            {
                if (highlighter_ == nullptr)
                {
                    return;
                }
                for (const lex::HighlightSpan& span : highlighter_->spans(at))
                {
                    if (span.style != lex::StyleId::Default && span.length > 0)
                    {
                        out.push_back({ offset + span.column, span.length, span.style });
                    }
                }
            }

        private:
            std::vector<std::wstring> lines_;
            std::unique_ptr<lex::SyntaxHighlighter> highlighter_;   // null: no colors
        };

        using Parts = std::vector<std::pair<std::size_t, std::size_t>>;

        Parts takeLast(std::vector<Parts>& all)
        {
            Parts last;
            if (!all.empty())
            {
                last = std::move(all.back());
                all.pop_back();
            }
            return last;
        }

        // For one line that became several, or the other way: what else changed, or `said` that nothing did.
        git::LinesWordChanges joinedWords(Side& old, Side& now, const git::AlignedLine& line, std::string& said)
        {
            std::vector<std::wstring> before;
            std::vector<std::wstring> after;
            bool inString = false;
            for (std::size_t i = 0; i < line.oldCount; ++i)
            {
                before.push_back(old.line(line.oldLine + i));
                inString = inString || (i > 0 && old.inString(line.oldLine + i));
            }
            for (std::size_t i = 0; i < line.newCount; ++i)
            {
                after.push_back(now.line(line.newLine + i));
                inString = inString || (i > 0 && now.inString(line.newLine + i));
            }
            git::LinesWordChanges words = git::wordChanges(before, after);
            bool any = inString;   // a line end is text there
            for (const std::vector<Parts>* lines : { &words.before, &words.after })
            {
                for (const Parts& parts : *lines)
                {
                    any = any || !parts.empty();
                }
            }
            said = any ? "" : "line breaks only";
            return words;
        }

        std::string indentChange(const std::wstring& before, const std::wstring& after)
        {
            const std::wstring was = before.substr(0, git::indentOf(before));
            const std::wstring is = after.substr(0, git::indentOf(after));
            const auto only = [](const std::wstring& indent, wchar_t c) { return indent.find_first_not_of(c) == std::wstring::npos; };
            const bool tabs = only(was, L'\t') && only(is, L'\t');
            if (!tabs && (!only(was, L' ') || !only(is, L' ')))
            {
                return only(is, L' ') ? "tabs to spaces" : only(is, L'\t') ? "spaces to tabs" : "indent changed";
            }
            const std::size_t by = was.size() > is.size() ? was.size() - is.size() : is.size() - was.size();
            return (was.size() > is.size() ? "indent -" : "indent +") + std::to_string(by) + (!tabs ? "" : by == 1 ? " tab" : " tabs");
        }
    }

    bool DiffText::indentMattersIn(const std::string& path)
    {
        const std::string name = newui::toLowerCase(path.substr(path.find_last_of("\\/") + 1));
        for (const char* ending : { ".py", ".pyw", ".pyi", ".yml", ".yaml", ".mk", ".fs", ".nim", ".sass", ".pug" })
        {
            const std::string end = ending;
            if (name.size() >= end.size() && name.compare(name.size() - end.size(), end.size(), end) == 0)
            {
                return true;
            }
        }
        return name == "makefile" || name == "gnumakefile";
    }

    DiffTexts DiffTexts::of(const std::wstring& before, const std::wstring& after, const DiffText::Syntax& syntax, std::size_t context)
    {
        using claudepanel::TextDiff;
        using RowKind = DiffText::RowKind;
        constexpr std::size_t kNoChange = DiffText::kNoChange;
        DiffTexts texts;
        DiffText& diff = texts.unified;
        const git::Alignment alignment = git::align(before, after);
        diff.changes = alignment.changes;
        if (diff.changes.empty())
        {
            return texts;
        }
        texts.before.changes = diff.changes;
        texts.after.changes = diff.changes;
        Side old(TextDiff::splitLines(before), syntax.language);
        Side now(TextDiff::splitLines(after), syntax.language);
        const std::vector<Declaration> declarations = declarationsIn(after, syntax.language);
        const std::vector<git::AlignedLine>& lines = alignment.lines;

        // The change each line is in, and the lines to show.
        std::vector<std::size_t> changeOf(lines.size(), kNoChange);
        std::vector<bool> shown(lines.size(), false);
        for (std::size_t at = 0, change = 0; at < lines.size(); ++at)
        {
            const auto past = [&](const git::LineChange& one) {
                return lines[at].oldLine >= one.oldFirst + one.oldCount && lines[at].newLine >= one.newFirst + one.newCount;
            };
            while (change < diff.changes.size() && past(diff.changes[change]))
            {
                ++change;
            }
            if (change < diff.changes.size() && lines[at].oldLine >= diff.changes[change].oldFirst && lines[at].newLine >= diff.changes[change].newFirst)
            {
                changeOf[at] = change;
                for (std::size_t near = at > context ? at - context : 0; near <= at + context && near < lines.size(); ++near)
                {
                    shown[near] = true;
                }
            }
        }

        const auto addTo = [&](DiffText& to, RowKind kind, const git::AlignedLine& line, std::size_t change, bool isOld) {
            Side& side = isOld ? old : now;
            const std::size_t at = isOld ? line.oldLine : line.newLine;
            const std::size_t offset = to.text.size();
            const bool inOld = kind != RowKind::Added && (isOld || &to == &diff);
            const bool inNew = kind != RowKind::Removed && !isOld;
            to.rows.push_back({ kind, offset, line.newLine + 1, change, inOld ? line.oldLine + 1 : 0, inNew ? line.newLine + 1 : 0 });
            to.text += side.line(at) + L"\n";
            side.color(at, offset, to.colored);
            return to.rows.size() - 1;
        };
        const auto add = [&](RowKind kind, const git::AlignedLine& line, std::size_t change) {
            return addTo(diff, kind, line, change, kind == RowKind::Removed);
        };
        const auto fill = [](DiffText& to, const git::AlignedLine& line, std::size_t change) {
            to.rows.push_back({ RowKind::Filler, to.text.size(), line.newLine + 1, change });
            to.text += L"\n";
        };
        // What the first of the lines from `first` on that is in something is in.
        const auto addHeading = [&](std::size_t first) {
            const std::size_t line = lines[first].newLine;
            const Declaration* in = nullptr;
            for (std::size_t at = first; at < lines.size() && shown[at] && in == nullptr; ++at)
            {
                in = changeOf[at] != kNoChange ? declarationAt(declarations, lines[at].newLine) : nullptr;
            }
            const std::wstring number = L"line " + std::to_wstring(line + 1);
            // Side by side it starts on the left, with the line at the far right.
            for (DiffText* to : { &texts.unified, &texts.before, &texts.after })
            {
                const std::size_t row = to->rows.size();
                const std::size_t offset = to->text.size();
                to->rows.push_back({ RowKind::Heading, offset, line + 1, changeOf[first] });
                if (to != &texts.after)
                {
                    to->text += in != nullptr ? newui::utf8ToWide(in->kind) + L"  " + in->name : number;
                }
                to->text += L"\n";
                if (in != nullptr && to != &texts.before)
                {
                    to->badges.push_back({ row, newui::wideToUtf8(number) });
                }
                if (in == nullptr || to == &texts.after)
                {
                    continue;
                }
                newui::text::TextDecoration kind;
                kind.start = offset;
                kind.length = in->kind.size();
                kind.kind = newui::text::TextDecorationKind::Background;
                to->words.push_back(kind);
            }
        };
        const auto mark = [](DiffText& to, std::size_t row, const std::vector<std::pair<std::size_t, std::size_t>>& parts) {
            for (const auto& [at, length] : parts)
            {
                newui::text::TextDecoration word;
                word.start = to.rows[row].offset + at;
                word.length = length;
                word.kind = newui::text::TextDecorationKind::Background;
                to.words.push_back(word);
            }
        };

        // Removed lines go above the added ones they are next to: these wait.
        struct Waiting
        {
            git::AlignedLine line;
            std::size_t change = kNoChange;
            std::vector<std::pair<std::size_t, std::size_t>> words;
            std::string badge;
        };
        std::vector<Waiting> waiting;
        std::vector<Parts> moreOld;   // the words of the lines after the first of several that belong together, the last first
        std::vector<Parts> moreNew;
        const auto flush = [&]() {
            for (const Waiting& one : waiting)
            {
                const std::size_t row = add(RowKind::Added, one.line, one.change);
                mark(diff, row, one.words);
                if (!one.badge.empty())
                {
                    diff.badges.push_back({ row, one.badge });
                }
            }
            waiting.clear();
        };
        // The run of re-indented lines that is open; blank ones neither end it nor say how much.
        std::size_t runRow = 0;
        std::size_t runBeside = 0;   // in texts.after
        std::size_t runLines = 0;
        std::string runChange;
        const auto endRun = [&]() {
            if (runLines > 0)
            {
                const std::string said = (runChange.empty() ? "blank" : runChange) + (runLines > 1 ? " \xC2\xB7 " + std::to_string(runLines) + " lines" : "");
                diff.badges.push_back({ runRow, said });
                texts.after.badges.push_back({ runBeside, said });
            }
            runLines = 0;
            runChange.clear();
        };
        for (std::size_t at = 0; at < lines.size(); ++at)
        {
            if (!shown[at])
            {
                flush();
                endRun();
                continue;
            }
            if (at == 0 || !shown[at - 1])
            {
                std::size_t first = at;
                while (changeOf[first] == kNoChange)
                {
                    ++first;
                }
                addHeading(first);
            }
            const git::AlignedLine& line = lines[at];
            Kind kind = line.kind;
            if (kind == Kind::Reindented && (syntax.indentMatters || old.inString(line.oldLine) || now.inString(line.newLine)))
            {
                kind = Kind::Modified;
            }
            const bool blank = kind == Kind::Same && now.blank(line.newLine);
            if (kind != Kind::Reindented && !blank)
            {
                endRun();
            }
            switch (kind)
            {
                case Kind::Same:
                    flush();
                    add(RowKind::Same, line, changeOf[at]);
                    addTo(texts.before, RowKind::Same, line, changeOf[at], true);
                    addTo(texts.after, RowKind::Same, line, changeOf[at], false);
                    break;
                case Kind::Reindented:
                {
                    flush();
                    const std::size_t row = add(RowKind::Reindented, line, changeOf[at]);
                    addTo(texts.before, RowKind::Reindented, line, changeOf[at], true);
                    const std::size_t beside = addTo(texts.after, RowKind::Reindented, line, changeOf[at], false);
                    const std::string change = now.blank(line.newLine) ? std::string() : indentChange(old.line(line.oldLine), now.line(line.newLine));
                    if (!change.empty() && !runChange.empty() && change != runChange)
                    {
                        endRun();
                    }
                    if (runLines == 0)
                    {
                        runRow = row;
                        runBeside = beside;
                    }
                    ++runLines;
                    runChange = runChange.empty() ? change : runChange;
                    break;
                }
                case Kind::Modified:
                {
                    git::LinesWordChanges words;
                    std::string said;
                    if (line.oldCount + line.newCount > 2)
                    {
                        words = joinedWords(old, now, line, said);
                    }
                    else
                    {
                        const std::wstring& a = old.line(line.oldLine);
                        const std::wstring& b = now.line(line.newLine);
                        const bool comparable = a.size() <= DiffText::kLongestWords && b.size() <= DiffText::kLongestWords;
                        const git::WordChanges one = comparable ? git::wordChanges(a, b, line.kind == Kind::Reindented) : git::WordChanges();
                        words = { { one.before }, { one.after } };
                    }
                    mark(diff, add(RowKind::Removed, line, changeOf[at]), words.before.front());
                    mark(texts.before, addTo(texts.before, RowKind::Removed, line, changeOf[at], true), words.before.front());
                    const std::size_t beside = addTo(texts.after, RowKind::Added, line, changeOf[at], false);
                    mark(texts.after, beside, words.after.front());
                    if (!said.empty())
                    {
                        texts.after.badges.push_back({ beside, said });
                    }
                    waiting.push_back({ line, changeOf[at], words.after.front(), said });
                    // The others of several lines are next.
                    moreOld.assign(words.before.rbegin(), words.before.rend() - 1);
                    moreNew.assign(words.after.rbegin(), words.after.rend() - 1);
                    break;
                }
                case Kind::Removed:
                {
                    const Parts words = takeLast(moreOld);
                    mark(diff, add(RowKind::Removed, line, changeOf[at]), words);
                    mark(texts.before, addTo(texts.before, RowKind::Removed, line, changeOf[at], true), words);
                    fill(texts.after, line, changeOf[at]);
                    break;
                }
                case Kind::Added:
                {
                    const Parts words = takeLast(moreNew);
                    waiting.push_back({ line, changeOf[at], words, {} });
                    fill(texts.before, line, changeOf[at]);
                    mark(texts.after, addTo(texts.after, RowKind::Added, line, changeOf[at], false), words);
                    break;
                }
            }
        }
        flush();
        endRun();
        for (DiffText* one : { &texts.unified, &texts.before, &texts.after })
        {
            std::sort(one->badges.begin(), one->badges.end(), [](const DiffText::Badge& a, const DiffText::Badge& b) { return a.row < b.row; });
            one->color();
        }
        return texts;
    }

    void DiffText::color()
    {
        const newui::Color added = UIColorManager::colorFor(twoSides ? UIColorRole::MergeTheirsBackground : UIColorRole::DiffAddedBackground);
        const newui::Color removed = UIColorManager::colorFor(twoSides ? UIColorRole::MergeMineBackground : UIColorRole::DiffRemovedBackground);
        const newui::Color heading = UIColorManager::colorFor(UIColorRole::TitleBackground);
        const newui::Color reindented = UIColorManager::colorFor(UIColorRole::DiffReindentedBackground);
        const newui::Color hatch = UIColorManager::colorFor(UIColorRole::DiffFillerHatch);
        tints.clear();
        std::size_t badge = 0;
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
            const Row& row = rows[i];
            if (row.kind == RowKind::Same)
            {
                continue;
            }
            newui::text::LineAnnotation tint;
            tint.offset = row.offset;
            if (row.kind == RowKind::Filler)
            {
                tint.hatch = hatch;
                tints.push_back(tint);
                continue;
            }
            tint.lineBackground = row.kind == RowKind::Heading ? heading : row.kind == RowKind::Added ? added : row.kind == RowKind::Removed ? removed : reindented;
            if (badge < badges.size() && badges[badge].row == i)
            {
                tint.text = badges[badge++].text;
                tint.color = UIColorManager::colorFor(row.kind == RowKind::Reindented ? UIColorRole::DiffReindentedText : UIColorRole::MutedText);
                tint.badge = tint.lineBackground;
            }
            tints.push_back(tint);
        }
        const UIColorRole addedWord = twoSides ? UIColorRole::MergeTheirsWordBackground : UIColorRole::DiffAddedWordBackground;
        const UIColorRole removedWord = twoSides ? UIColorRole::MergeMineWordBackground : UIColorRole::DiffRemovedWordBackground;
        for (newui::text::TextDecoration& word : words)
        {
            const RowKind kind = rows[rowAt(word.start)].kind;
            word.color = kind == RowKind::Heading ? reindented
                                                  : UIColorManager::colorFor(kind == RowKind::Added ? addedWord : removedWord);
        }
    }

    std::size_t DiffText::endOf(std::size_t row) const
    {
        return (row + 1 < rows.size() ? rows[row + 1].offset : text.size()) - 1;
    }

    std::wstring DiffText::codeIn(std::size_t start, std::size_t length) const
    {
        std::wstring out;
        const std::size_t end = start + length;
        for (std::size_t row = rows.empty() ? 0 : rowAt(start); row < rows.size() && rows[row].offset < end; ++row)
        {
            const std::size_t from = rows[row].offset > start ? rows[row].offset : start;
            const std::size_t to = endOf(row) + 1 < end ? endOf(row) + 1 : end;
            if (rows[row].kind != RowKind::Heading && rows[row].kind != RowKind::Filler)
            {
                out += text.substr(from, to - from);
            }
        }
        return out;
    }

    std::size_t DiffText::rowAt(std::size_t offset) const
    {
        std::size_t low = 0;
        std::size_t high = rows.size();
        while (high - low > 1)
        {
            const std::size_t middle = low + (high - low) / 2;
            (rows[middle].offset <= offset ? low : high) = middle;
        }
        return low;
    }

    std::size_t DiffText::changeAt(std::size_t offset) const
    {
        return changeFrom(rows.empty() ? 0 : rowAt(offset));
    }

    std::size_t DiffText::changeFrom(std::size_t row) const
    {
        for (; row < rows.size(); ++row)
        {
            if (rows[row].change != kNoChange)
            {
                return rows[row].change;
            }
        }
        return changes.empty() ? kNoChange : changes.size() - 1;
    }

    std::size_t DiffText::rowOf(std::size_t change) const
    {
        for (std::size_t i = 0; i < rows.size(); ++i)
        {
            if (rows[i].change == change && rows[i].kind != RowKind::Heading)
            {
                return i;
            }
        }
        return 0;
    }
}
