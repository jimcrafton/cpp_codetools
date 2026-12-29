#include "DiffText.h"

#include <claudepanel/text_diff.h>

#include <newui/uicolormanager.h>

namespace codetools
{
    using newui::UIColorManager;
    using newui::UIColorRole;

    DiffText DiffText::of(const std::wstring& before, const std::wstring& after, std::size_t context)
    {
        using claudepanel::TextDiff;
        DiffText diff;
        diff.changes = git::changesOf(before, after);
        if (diff.changes.empty())
        {
            return diff;
        }
        const std::vector<std::wstring> old = TextDiff::splitLines(before);
        const std::vector<std::wstring> now = TextDiff::splitLines(after);
        const auto add = [&diff](RowKind kind, const std::wstring& line, std::size_t newLine, std::size_t change) {
            diff.rows.push_back({ kind, diff.text.size(), newLine, change });
            diff.text += (kind == RowKind::Heading ? L"" : kind == RowKind::Added ? L"+ " : kind == RowKind::Removed ? L"- " : L"  ") + line + L"\n";
        };
        std::size_t shown = 0;   // new lines before this one are out already
        for (std::size_t i = 0; i < diff.changes.size(); ++i)
        {
            const git::LineChange& change = diff.changes[i];
            std::size_t from = change.newFirst > context ? change.newFirst - context : 0;
            if (from > shown || i == 0)
            {
                add(RowKind::Heading, L"@@ line " + std::to_wstring(change.newFirst + 1), change.newFirst + 1, i);
            }
            from = from > shown ? from : shown;
            for (std::size_t line = from; line < change.newFirst; ++line)
            {
                add(RowKind::Same, now[line], line + 1, kNoChange);
            }
            const std::size_t removedRow = diff.rows.size();
            for (std::size_t line = 0; line < change.oldCount; ++line)
            {
                add(RowKind::Removed, old[change.oldFirst + line], change.newFirst + 1, i);
            }
            const std::size_t addedRow = diff.rows.size();
            for (std::size_t line = 0; line < change.newCount; ++line)
            {
                add(RowKind::Added, now[change.newFirst + line], change.newFirst + line + 1, i);
            }
            for (std::size_t line = 0; line < change.oldCount && line < change.newCount; ++line)
            {
                const std::wstring& a = old[change.oldFirst + line];
                const std::wstring& b = now[change.newFirst + line];
                if (a.size() > kLongestWords || b.size() > kLongestWords)
                {
                    continue;
                }
                const git::WordChanges words = git::wordChanges(a, b);
                const auto mark = [&diff](std::size_t row, const std::vector<std::pair<std::size_t, std::size_t>>& parts) {
                    for (const auto& [at, length] : parts)
                    {
                        newui::text::TextDecoration word;
                        word.start = diff.rows[row].offset + kPrefix + at;
                        word.length = length;
                        word.kind = newui::text::TextDecorationKind::Background;
                        diff.words.push_back(word);
                    }
                };
                mark(removedRow + line, words.before);
                mark(addedRow + line, words.after);
            }
            shown = change.newFirst + change.newCount;
            const std::size_t next = i + 1 < diff.changes.size() ? diff.changes[i + 1].newFirst : now.size();
            const std::size_t to = shown + context < next ? shown + context : next;
            for (; shown < to; ++shown)
            {
                add(RowKind::Same, now[shown], shown + 1, kNoChange);
            }
        }
        diff.color();
        return diff;
    }

    void DiffText::color()
    {
        static constexpr float kWordStrength = 0.30f;   // of the text's color over the line's
        const newui::Color added = UIColorManager::colorFor(UIColorRole::DiffAddedBackground);
        const newui::Color removed = UIColorManager::colorFor(UIColorRole::DiffRemovedBackground);
        const newui::Color ink = UIColorManager::colorFor(UIColorRole::ControlText);
        const auto stronger = [&ink](const newui::Color& color) {
            const BLRgba32 a = color.toBLRgba32();
            const BLRgba32 b = ink.toBLRgba32();
            const auto mix = [](std::uint32_t x, std::uint32_t y) {
                return static_cast<std::uint32_t>(static_cast<float>(x) * (1.0f - kWordStrength) + static_cast<float>(y) * kWordStrength);
            };
            return newui::Color(BLRgba32(mix(a.r(), b.r()), mix(a.g(), b.g()), mix(a.b(), b.b())));
        };
        tints.clear();
        for (const Row& row : rows)
        {
            if (row.kind == RowKind::Added || row.kind == RowKind::Removed)
            {
                newui::text::LineAnnotation tint;
                tint.offset = row.offset;
                tint.lineBackground = row.kind == RowKind::Added ? added : removed;
                tints.push_back(tint);
            }
        }
        for (newui::text::TextDecoration& word : words)
        {
            word.color = stronger(rows[rowAt(word.start)].kind == RowKind::Added ? added : removed);
        }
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
        for (std::size_t row = rows.empty() ? 0 : rowAt(offset); row < rows.size(); ++row)
        {
            if (rows[row].change != kNoChange)
            {
                return rows[row].change;
            }
        }
        return changes.empty() ? kNoChange : changes.size() - 1;
    }

    std::size_t DiffText::offsetOf(std::size_t change) const
    {
        for (const Row& row : rows)
        {
            if (row.change == change && row.kind != RowKind::Heading)
            {
                return row.offset;
            }
        }
        return 0;
    }
}
