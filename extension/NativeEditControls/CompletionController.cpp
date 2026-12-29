#include "CompletionController.h"

#include "HighlightController.h"
#include "PaintUtils.h"

#include <newui/controls.h>
#include <newui/font.h>
#include <newui/items.h>
#include <newui/popupframe.h>
#include <newui/rootview.h>
#include <newui/texthistory.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <functional>
#include <map>

namespace CodeToolsVsix
{
    CompletionList::CompletionList()
    {
        setName("completionList");
        setVisible(true);
        onMouseDown.add(this, &CompletionList::handleMouseDown);
        onMouseWheel.add(this, &CompletionList::handleMouseWheel);
    }

    void CompletionList::setRows(std::vector<CompletionItem> rows, std::size_t selected)
    {
        rows_ = std::move(rows);
        selected_ = selected < rows_.size() ? selected : 0;
        first_ = 0;
        scrollToSelection();
        style().markDirty();
    }

    void CompletionList::moveSelection(long delta)
    {
        if (rows_.empty()) {
            return;
        }
        const long last = static_cast<long>(rows_.size()) - 1;
        long next = static_cast<long>(selected_) + delta;
        if (next < 0) {
            next = 0;
        }
        if (next > last) {
            next = last;
        }
        selected_ = static_cast<std::size_t>(next);
        scrollToSelection();
        style().markDirty();
    }

    void CompletionList::scrollToSelection()
    {
        if (selected_ < first_) {
            first_ = selected_;
        }
        else if (selected_ >= first_ + kVisibleRows) {
            first_ = selected_ + 1 - kVisibleRows;
        }
    }

    float CompletionList::rowHeight() const
    {
        return kRowHeight.toPixelsY(displayMetrics());
    }

    float CompletionList::preferredWidth() const
    {
        const newui::DisplayMetrics metrics = displayMetrics();
        newui::Font font = newui::FontManager::getSystemFont(newui::SystemUIFont::Message);
        BLFont* blFont = font.blFont();
        double widest = 0.0;
        if (blFont != nullptr && blFont->is_valid()) {
            for (const CompletionItem& row : rows_) {
                double width = measureTextWidth(*blFont, row.name);
                if (!row.detail.empty()) {
                    width += kGap.toPixelsX(metrics) + measureTextWidth(*blFont, row.detail);
                }
                if (width > widest) {
                    widest = width;
                }
            }
        }
        const float chrome = kInset.toPixelsX(metrics) * 3.0f + kIconSize.toPixelsX(metrics) + 2.0f;
        float width = static_cast<float>(widest) + chrome;
        const float least = kMinWidth.toPixelsX(metrics);
        const float most = kMaxWidth.toPixelsX(metrics);
        if (width < least) {
            width = least;
        }
        if (width > most) {
            width = most;
        }
        return width;
    }

    std::string CompletionList::iconFor(const std::string& kind)
    {
        const char* name = nullptr;
        if (kind == "method" || kind == "message" || kind == "constructor") {
            name = kind == "constructor" ? "symbols/ctor" : "symbols/method";
        }
        else if (kind == "function") {
            name = "symbols/function";
        }
        else if (kind == "field") {
            name = "symbols/field";
        }
        else if (kind == "variable" || kind == "local" || kind == "parameter" || kind == "self" || kind == "super") {
            name = "symbols/variable";
        }
        else if (kind == "class" || kind == "protocol") {
            name = "symbols/class";
        }
        else if (kind == "record" || kind == "struct") {
            name = "symbols/struct";
        }
        else if (kind == "enum" || kind == "member") {
            name = "symbols/enum";
        }
        else if (kind == "namespace" || kind == "module") {
            name = "symbols/namespace";
        }
        else if (kind == "type") {
            name = "symbols/typedef";
        }
        else if (kind == "macro") {
            name = "symbols/macro";
        }
        if (name == nullptr) {
            return std::string();
        }
        return std::string("Images/icons/cpp-symbol-icons-32/") + (newui::UIColorManager::isDarkMode() ? "dark/" : "light/") + name + ".svg";
    }

    void CompletionList::paint(BLContext& ctx)
    {
        const newui::Size size = bounds().size();
        if (size.width <= 0.0f || size.height <= 0.0f) {
            return;
        }
        const newui::DisplayMetrics metrics = displayMetrics();
        const float height = rowHeight();
        const float inset = kInset.toPixelsX(metrics);
        const float iconSize = kIconSize.toPixelsX(metrics);
        const float gap = kGap.toPixelsX(metrics);

        ctx.set_fill_style(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground).toBLRgba32());
        ctx.fill_rect(BLRect(0.0, 0.0, size.width, size.height));

        newui::Font font = newui::FontManager::getSystemFont(newui::SystemUIFont::Message);
        BLFont* blFont = font.blFont();
        for (std::size_t i = first_; i < rows_.size() && i < first_ + kVisibleRows; ++i) {
            const CompletionItem& row = rows_[i];
            const float top = static_cast<float>(i - first_) * height + 1.0f;
            const bool selected = i == selected_;
            if (selected) {
                ctx.set_fill_style(newui::UIColorManager::colorFor(newui::UIColorRole::HighlightBackground).toBLRgba32());
                ctx.fill_rect(BLRect(1.0, top, size.width - 2.0, height));
            }
            const newui::Color text = newui::UIColorManager::colorFor(selected ? newui::UIColorRole::HighlightText : newui::UIColorRole::ControlText);
            const newui::Color dim = selected ? text : newui::UIColorManager::colorFor(newui::UIColorRole::MutedText);
            float x = inset;
            const std::string icon = iconFor(row.kind);
            if (!icon.empty()) {
                newui::Item::paintItemIcon(ctx, x, top + height * 0.5f, icon, iconSize, 0.0f);
            }
            x += iconSize + inset;
            const double nameWidth = blFont != nullptr && blFont->is_valid() ? measureTextWidth(*blFont, row.name) : 0.0;
            const float right = size.width - inset;
            paintText(ctx, newui::Rect(x, top, right - x, height), row.name, text);
            const float detailLeft = x + static_cast<float>(nameWidth) + gap;
            if (!row.detail.empty() && detailLeft < right) {
                paintText(ctx, newui::Rect(detailLeft, top, right - detailLeft, height), row.detail, dim);
            }
        }

        ctx.set_stroke_style(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBorder).toBLRgba32());
        ctx.set_stroke_width(1.0);
        ctx.stroke_rect(BLRect(0.5, 0.5, size.width - 1.0, size.height - 1.0));
    }

    void CompletionList::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        const float height = rowHeight();
        for (std::size_t i = first_; i < rows_.size() && i < first_ + kVisibleRows; ++i) {
            newui::AutomationItem item;
            item.kind = rows_[i].kind;
            item.text = rows_[i].name;
            item.detail = rows_[i].detail;
            item.selected = i == selected_;
            item.bounds = newui::Rect(0.0f, static_cast<float>(i - first_) * height + 1.0f, bounds().size().width, height);
            out.push_back(item);
        }
    }

    newui::SyncReturn CompletionList::handleMouseDown(newui::View&, const newui::Point& pt, std::uint32_t, std::uint32_t)
    {
        const float height = rowHeight();
        if (height <= 0.0f || pt.y < 1.0f) {
            return newui::SyncReturn::Handled;
        }
        const std::size_t row = first_ + static_cast<std::size_t>((pt.y - 1.0f) / height);
        if (row < rows_.size()) {
            selected_ = row;
            style().markDirty();
            onChosen(*this, row);
        }
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn CompletionList::handleMouseWheel(newui::View&, const newui::Point&, float delta)
    {
        if (rows_.size() <= kVisibleRows) {
            return newui::SyncReturn::Handled;
        }
        const std::size_t most = rows_.size() - kVisibleRows;
        if (delta > 0.0f) {
            first_ = first_ >= 3 ? first_ - 3 : 0;
        }
        else {
            first_ = first_ + 3 < most ? first_ + 3 : most;
        }
        style().markDirty();
        return newui::SyncReturn::Handled;
    }

    SignatureTip::SignatureTip()
    {
        setName("signatureTip");
        setVisible(true);
    }

    void SignatureTip::setItems(std::vector<SignatureItem> items, std::size_t selected)
    {
        items_ = std::move(items);
        selected_ = selected < items_.size() ? selected : 0;
        style().markDirty();
    }

    void SignatureTip::cycle(long delta)
    {
        if (items_.empty()) {
            return;
        }
        const long count = static_cast<long>(items_.size());
        selected_ = static_cast<std::size_t>(((static_cast<long>(selected_) + delta) % count + count) % count);
        style().markDirty();
    }

    std::vector<SignatureTip::Piece> SignatureTip::pieces(const SignatureItem& item)
    {
        const std::size_t size = item.text.size();
        const std::size_t currentStart = item.parameterStart < size ? item.parameterStart : size;
        const std::size_t currentEnd = item.parameterLength < size - currentStart ? currentStart + item.parameterLength : size;
        std::vector<Piece> out;
        const auto plain = [&](std::size_t from, std::size_t to) {
            while (from < to) {
                const std::size_t comma = item.text.find(", ", from);
                const std::size_t end = comma == std::string::npos || comma + 2 > to ? to : comma + 2;
                out.push_back(Piece{ item.text.substr(from, end - from), false });
                from = end;
            }
        };
        if (currentEnd == currentStart) {
            plain(0, size);
            return out;
        }
        plain(0, currentStart);
        out.push_back(Piece{ item.text.substr(currentStart, currentEnd - currentStart), true });
        plain(currentEnd, size);
        return out;
    }

    std::vector<SignatureTip::Placed> SignatureTip::placed(newui::Size& size) const
    {
        std::vector<Placed> out;
        const newui::DisplayMetrics metrics = displayMetrics();
        const float inset = kInset.toPixelsX(metrics);
        const float right = kMaxWidth.toPixelsX(metrics) - inset;
        newui::Font font = newui::FontManager::getSystemFont(newui::SystemUIFont::Message);
        newui::Font bold = font;
        bold.setBold(true);
        BLFont* plainFont = font.blFont();
        BLFont* boldFont = bold.blFont();
        size = newui::Size(inset * 2.0f, kLineHeight.toPixelsY(metrics) + inset);
        if (selected_ >= items_.size() || plainFont == nullptr || !plainFont->is_valid() || boldFont == nullptr || !boldFont->is_valid()) {
            return out;
        }
        float x = inset;
        float widest = 0.0f;
        std::size_t line = 0;
        const auto add = [&](Piece piece, bool dim) {
            const float width = static_cast<float>(measureTextWidth(piece.current ? *boldFont : *plainFont, piece.text));
            if (x + width > right && x > inset) {
                ++line;
                x = inset * 3.0f;   // the lines after the first, indented
            }
            out.push_back(Placed{ std::move(piece), dim, x, line });
            x += width;
            widest = x > widest ? x : widest;
        };
        if (items_.size() > 1) {
            add(Piece{ std::to_string(selected_ + 1) + " of " + std::to_string(items_.size()) + "   ", false }, true);
        }
        for (Piece& piece : pieces(items_[selected_])) {
            add(std::move(piece), false);
        }
        const float width = widest + inset;
        const float most = kMaxWidth.toPixelsX(metrics);
        size = newui::Size(width < most ? width : most, static_cast<float>(line + 1) * kLineHeight.toPixelsY(metrics) + inset);
        return out;
    }

    newui::Size SignatureTip::preferredSize() const
    {
        newui::Size size;
        placed(size);
        return newui::Size(std::ceil(size.width), std::ceil(size.height));
    }

    void SignatureTip::paint(BLContext& ctx)
    {
        const newui::Size size = bounds().size();
        if (size.width <= 0.0f || size.height <= 0.0f) {
            return;
        }
        ctx.set_fill_style(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBackground).toBLRgba32());
        ctx.fill_rect(BLRect(0.0, 0.0, size.width, size.height));

        const newui::DisplayMetrics metrics = displayMetrics();
        const double lineHeight = kLineHeight.toPixelsY(metrics);
        const double top = kInset.toPixelsY(metrics) * 0.5;
        newui::Font font = newui::FontManager::getSystemFont(newui::SystemUIFont::Message);
        newui::Font bold = font;
        bold.setBold(true);
        newui::Size wanted;
        for (const Placed& at : placed(wanted)) {   // nothing without its fonts
            BLFont& face = at.piece.current ? *bold.blFont() : *font.blFont();
            const BLFontMetrics& faceMetrics = face.metrics();
            const double textHeight = faceMetrics.ascent + faceMetrics.descent;
            const double y = top + static_cast<double>(at.line) * lineHeight + (lineHeight - textHeight) * 0.5 + faceMetrics.ascent;
            ctx.set_fill_style(newui::UIColorManager::colorFor(at.dim ? newui::UIColorRole::MutedText : newui::UIColorRole::ControlText).toBLRgba32());
            ctx.fill_utf8_text(BLPoint(at.x, y), face, at.piece.text.c_str(), at.piece.text.size());
        }

        ctx.set_stroke_style(newui::UIColorManager::colorFor(newui::UIColorRole::ControlBorder).toBLRgba32());
        ctx.set_stroke_width(1.0);
        ctx.stroke_rect(BLRect(0.5, 0.5, size.width - 1.0, size.height - 1.0));
    }

    void SignatureTip::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        if (selected_ >= items_.size()) {
            return;
        }
        const SignatureItem& shown = items_[selected_];
        newui::AutomationItem item;
        item.kind = "signature";
        item.text = shown.text;
        for (const Piece& piece : pieces(shown)) {
            if (piece.current) {
                item.detail = piece.text;
            }
        }
        item.selected = true;
        item.bounds = newui::Rect(0.0f, 0.0f, bounds().size().width, bounds().size().height);
        out.push_back(item);
    }

    CompletionController::CompletionController(newui::TextControl& text)
        : text_(text)
    {
        connect(text_.onKeyDownFirst, [this](auto&&... a) { return handleKey(std::forward<decltype(a)>(a)...); });
        connect(text_.onCharTyped, [this](auto&&... a) { return handleChar(std::forward<decltype(a)>(a)...); });
        connect(text_.onMouseDown, [this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            close();   // the caret is going somewhere else
            return newui::SyncReturn::Ignored;
        });
        connect(text_.onLostFocus, [this](newui::View&) {
            close();
            closeSignatures();
            return newui::SyncReturn::Ignored;
        });
        connect(text_.caret().onPositionChanged, [this](newui::text::Caret&) {
            newui::RunLoop& loop = newui::RunLoop::current();
            if (tipOpen_ && !caretPosted_ && loop) {
                caretPosted_ = true;
                loop.post(this, [this]() {   // once the edit has settled
                    caretPosted_ = false;
                    if (signaturesOpen()) {
                        onSignatureCaretMoved(*this);
                    }
                });
            }
            return newui::SyncReturn::Ignored;
        });
    }

    void CompletionController::beforeDestruction()
    {
        newui::RunLoop::current().cancelPosts(this);
        newui::Controller::beforeDestruction();
    }

    bool CompletionController::isWordChar(wchar_t c)
    {
        return c == L'_' || c == L':' || std::iswalnum(c) != 0;
    }

    std::size_t CompletionController::wordStart(const std::wstring& text, std::size_t caret)
    {
        std::size_t at = caret <= text.size() ? caret : text.size();
        while (at > 0 && isWordChar(text[at - 1]) && text[at - 1] != L':') {
            --at;
        }
        return at;
    }

    std::size_t CompletionController::wordStart(const newui::text::PieceTree& text, std::size_t caret)
    {
        std::size_t at = caret <= text.length() ? caret : text.length();
        for (; at > 0; --at) {
            const wchar_t before = static_cast<wchar_t>(text.at(at - 1));
            if (!isWordChar(before) || before == L':') {
                break;
            }
        }
        return at;
    }

    bool CompletionController::inCommentOrString(const newui::TextControl& text, std::size_t offset)
    {
        const newui::text::PieceTree all = text.model().snapshot();
        const char16_t before = offset > 0 ? all.at(offset - 1) : u'\n';
        const bool lineStart = offset > all.length() || before == u'\n' || before == u'\r';
        // Asked on every letter typed, so only for the ranges here: a big file has over a million.
        const auto covered = [&text](std::size_t at) {
            const std::string token = text.tokenStyleAt(at);
            if (token == "comment" || token == "string") {
                return true;
            }
            const std::vector<newui::text::TextStyleRange> ranges = text.styleRangesAt(HighlightController::kColorsLayer, at);
            return std::any_of(ranges.begin(), ranges.end(), [](const newui::text::TextStyleRange& range) {
                return range.style == "comment" || range.style == "string";
            });
        };
        return covered(offset) || (!lineStart && covered(offset - 1));
    }

    std::vector<CompletionItem> CompletionController::mergedByName(std::vector<CompletionItem> items)
    {
        std::vector<CompletionItem> out;
        std::vector<std::size_t> more;   // per row of out: how many more had its name
        std::map<std::string, std::size_t> rowOf;
        for (CompletionItem& item : items) {
            const auto found = rowOf.find(item.name);
            if (found != rowOf.end()) {
                ++more[found->second];
                continue;
            }
            rowOf[item.name] = out.size();
            out.push_back(std::move(item));
            more.push_back(0);
        }
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (more[i] > 0) {
                out[i].detail += (out[i].detail.empty() ? "" : "  ") + std::string("(+") + std::to_string(more[i]) +
                                 (more[i] == 1 ? " overload)" : " overloads)");
            }
        }
        return out;
    }

    bool CompletionController::spellsWordStarts(const std::string& name, const std::string& lowerName, const std::string& lowerTyped)
    {
        const auto isUpper = [](char c) { return c >= 'A' && c <= 'Z'; };
        const auto isLower = [](char c) { return c >= 'a' && c <= 'z'; };
        const std::size_t n = name.size();
        const std::size_t m = lowerTyped.size();
        // known[(i * (m + 1) + j) * 2 + follows]: 0 not worked out, 1 fails, 2 matches - for "the typed characters from j
        // on can be found from name position i", `follows` meaning the previous typed one was name[i - 1].
        std::vector<char> known((n + 1) * (m + 1) * 2, 0);
        std::function<bool(std::size_t, std::size_t, bool)> from = [&](std::size_t i, std::size_t j, bool follows) -> bool {
            if (j == m) {
                return true;
            }
            if (i == n) {
                return false;
            }
            char& memo = known[(i * (m + 1) + j) * 2 + (follows ? 1 : 0)];
            if (memo != 0) {
                return memo == 2;
            }
            const bool wordStart = i == 0 || (isUpper(name[i]) && isLower(name[i - 1])) || name[i - 1] == '_' || name[i - 1] == ':';
            bool found = lowerName[i] == lowerTyped[j] && (wordStart || follows) && from(i + 1, j + 1, true);
            if (!found) {
                found = from(i + 1, j, false);
            }
            memo = found ? 2 : 1;
            return found;
        };
        return from(0, 0, false);
    }

    int CompletionController::fit(const std::string& name, const std::string& typed)
    {
        if (typed.empty()) {
            return 1;
        }
        const std::string lowerName = newui::toLowerCase(name);
        const std::string lowerTyped = newui::toLowerCase(typed);
        if (name == typed) {
            return 1;
        }
        if (lowerName == lowerTyped) {
            return 2;
        }
        if (name.compare(0, typed.size(), typed) == 0) {
            return 3;
        }
        if (lowerName.compare(0, lowerTyped.size(), lowerTyped) == 0) {
            return 4;
        }
        // Word starts: the first character, a capital after a small letter, and what follows _ or :. A typed character
        // matches one of those, or the character right after the last one matched.
        if (spellsWordStarts(name, lowerName, lowerTyped)) {
            return 5;
        }
        if (lowerName.find(lowerTyped) != std::string::npos) {
            return 6;
        }
        std::size_t at = 0;
        for (char c : lowerName) {
            if (at < lowerTyped.size() && c == lowerTyped[at]) {
                ++at;
            }
        }
        return at == lowerTyped.size() ? 7 : 0;
    }

    std::vector<std::size_t> CompletionController::matching(const std::vector<CompletionItem>& items, const std::wstring& typed)
    {
        struct Ranked {
            int fit = 0;
            std::size_t length = 0;
            std::size_t index = 0;
        };
        const std::string utf8 = newui::wideToUtf8(typed);
        std::vector<Ranked> ranked;
        for (std::size_t i = 0; i < items.size(); ++i) {
            const int how = fit(items[i].name, utf8);
            if (how != 0) {
                // Length breaks ties only where the rest of the name is what's left to type.
                const bool lengthCounts = how >= 3 && how <= 5;
                ranked.push_back(Ranked{ how, lengthCounts ? items[i].name.size() : 0, i });
            }
        }
        std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) {
            if (a.fit != b.fit) {
                return a.fit < b.fit;
            }
            return a.length < b.length;
        });
        std::vector<std::size_t> out;
        out.reserve(ranked.size());
        for (const Ranked& entry : ranked) {
            out.push_back(entry.index);
        }
        return out;
    }

    newui::PopupFrame* CompletionController::createPopup(newui::SubView* content)
    {
        newui::RootView* root = text_.rootView();
        HWND owner = root != nullptr && root->windowHandle() != nullptr ? ::GetAncestor(newui::win32::toHWND(root->windowHandle()), GA_ROOT) : nullptr;
        auto* popup = createOwned<newui::PopupFrame>();
        popup->setSwallowsOutsideClick(false);   // a click elsewhere closes it and does what it does
        auto layout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
        layout->setSpacing(0.0f);
        layout->setPadding(0.0f);
        popup->rootView().setLayout(std::move(layout));
        content->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        popup->rootView().addChild(content);
        popup->setBounds(newui::Rect(0.0f, 0.0f, 10.0f, 10.0f));
        if (owner == nullptr || !popup->initialize(owner)) {
            popup->free();   // and content
            return nullptr;
        }
        return popup;
    }

    bool CompletionController::ensurePopup()
    {
        if (popup_ != nullptr && list_ != nullptr) {
            return true;
        }
        if (popup_ != nullptr) {
            popup_->free();   // its views went with the window that owned it
            popup_ = nullptr;
        }
        list_ = new CompletionList();
        connect(list_->onFreeing(), [this](newui::Component&) {
            list_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        connect(list_->onChosen, [this](CompletionList&, std::size_t) {
            newui::RunLoop::current().post(this, [this]() { accept(); });   // not inside the popup's own click
            return newui::SyncReturn::Handled;
        });
        popup_ = createPopup(list_);
        if (popup_ == nullptr) {
            return false;
        }
        connect(popup_->onDismissed, [this](newui::PopupFrame&) {
            open_ = false;   // a click outside it
            return newui::SyncReturn::Ignored;
        });
        return true;
    }

    bool CompletionController::ensureTip()
    {
        if (tipPopup_ != nullptr && tip_ != nullptr) {
            return true;
        }
        if (tipPopup_ != nullptr) {
            tipPopup_->free();
            tipPopup_ = nullptr;
        }
        tip_ = new SignatureTip();
        connect(tip_->onFreeing(), [this](newui::Component&) {
            tip_ = nullptr;
            return newui::SyncReturn::Ignored;
        });
        tipPopup_ = createPopup(tip_);
        if (tipPopup_ == nullptr) {
            return false;
        }
        connect(tipPopup_->onDismissed, [this](newui::PopupFrame&) {
            tipOpen_ = false;
            return newui::SyncReturn::Ignored;
        });
        return true;
    }

    void CompletionController::showSignatures(std::size_t open, std::size_t argument, std::vector<SignatureItem> items)
    {
        const bool sameCall = signaturesOpen() && signatureOpen_ == open;
        if (items.empty() || !ensureTip()) {
            if (!sameCall) {
                closeSignatures();
            }
            signatureArgument_ = sameCall ? argument : signatureArgument_;   // not asked about again
            return;
        }
        std::size_t selected = 0;
        if (sameCall && tip_->selected() < tip_->items().size()) {
            const std::string& shown = tip_->items()[tip_->selected()].text;
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (items[i].text == shown) {
                    selected = i;
                }
            }
        }
        signatureOpen_ = open;
        signatureArgument_ = argument;
        tip_->setItems(std::move(items), selected);
        tipOpen_ = true;
        placeTip();
    }

    void CompletionController::placeTip()
    {
        const newui::Rect caret = text_.controller().caretDocumentRect();
        const newui::Rect area = text_.controller().textArea();
        const float lineHeight = caret.size().height > 0.0f ? caret.size().height : 16.0f;
        const newui::Point local(area.left() + caret.left() - text_.controller().scrollOffsetX(),
                                 area.top() + caret.top() - text_.controller().scrollOffsetY());
        const newui::Point above = text_.localToScreen(local);
        const newui::Point below = text_.localToScreen(newui::Point(local.x, local.y + lineHeight));
        const newui::Size size = tip_->preferredSize();
        float left = above.x;
        float top = above.y - size.height - 2.0f;
        HMONITOR monitor = ::MonitorFromPoint(POINT{ static_cast<LONG>(above.x), static_cast<LONG>(above.y) }, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info = {};
        info.cbSize = sizeof(info);
        if (monitor != nullptr && ::GetMonitorInfo(monitor, &info)) {
            if (top < static_cast<float>(info.rcWork.top)) {
                top = below.y + 2.0f;
            }
            if (left + size.width > static_cast<float>(info.rcWork.right)) {
                left = static_cast<float>(info.rcWork.right) - size.width;
            }
        }
        tipPopup_->moveTo(newui::Rect(left, top, size.width, size.height));
        if (!tipPopup_->isVisible()) {
            tipPopup_->show();
        }
        tip_->style().markDirty();
    }

    void CompletionController::closeSignatures()
    {
        tipOpen_ = false;
        if (tipPopup_ != nullptr && tipPopup_->isVisible()) {
            tipPopup_->hide();
        }
    }

    bool CompletionController::signaturesOpen() const
    {
        return tipOpen_ && tip_ != nullptr && tipPopup_ != nullptr && tipPopup_->isVisible();
    }

    void CompletionController::show(std::size_t start, std::vector<CompletionItem> items)
    {
        const bool ready = !items.empty() && ensurePopup();   // first: building the popup may move the focus about
        items_ = mergedByName(std::move(items));
        start_ = start;
        anchorX_ = text_.controller().caretDocumentRect().left();
        open_ = ready;
        refresh();
    }

    void CompletionController::refresh()
    {
        if (!open_ || list_ == nullptr || text_.controller().cursors().size() != 1) {
            close();
            return;
        }
        const newui::text::PieceTree text = text_.model().snapshot();
        const std::size_t caret = text_.controller().cursors().front().caret;
        if (caret < start_ || caret > text.length()) {
            close();
            return;
        }
        const std::wstring typed = newui::toWideString(text.substring(start_, caret - start_));
        for (wchar_t c : typed) {
            if (!isWordChar(c)) {
                close();
                return;
            }
        }
        shown_ = matching(items_, typed);
        if (shown_.empty()) {
            close();
            return;
        }
        const std::size_t selected = 0;   // the best fit
        std::vector<CompletionItem> rows;
        rows.reserve(shown_.size());
        for (std::size_t index : shown_) {
            rows.push_back(items_[index]);
        }
        list_->setRows(std::move(rows), selected);
        place();
    }

    void CompletionController::place()
    {
        const newui::Rect caret = text_.controller().caretDocumentRect();
        const newui::Rect area = text_.controller().textArea();
        const float lineHeight = caret.size().height > 0.0f ? caret.size().height : 16.0f;
        // Where the caret was when the list opened: it stays put while the word is typed.
        const newui::Point local(area.left() + anchorX_ - text_.controller().scrollOffsetX(),
                                 area.top() + caret.top() - text_.controller().scrollOffsetY());
        const newui::Point below = text_.localToScreen(newui::Point(local.x, local.y + lineHeight));
        const newui::Point above = text_.localToScreen(local);
        const std::size_t rows = list_->rows().size() < CompletionList::kVisibleRows ? list_->rows().size() : CompletionList::kVisibleRows;
        const float height = static_cast<float>(rows) * list_->rowHeight() + 2.0f;
        const float width = list_->preferredWidth();
        float top = below.y;
        HMONITOR monitor = ::MonitorFromPoint(POINT{ static_cast<LONG>(below.x), static_cast<LONG>(below.y) }, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info = {};
        info.cbSize = sizeof(info);
        float left = below.x;
        if (monitor != nullptr && ::GetMonitorInfo(monitor, &info)) {
            if (top + height > static_cast<float>(info.rcWork.bottom) && above.y - height >= static_cast<float>(info.rcWork.top)) {
                top = above.y - height;
            }
            if (left + width > static_cast<float>(info.rcWork.right)) {
                left = static_cast<float>(info.rcWork.right) - width;
            }
        }
        popup_->moveTo(newui::Rect(left, top, width, height));
        if (!popup_->isVisible()) {
            popup_->show();
        }
        list_->style().markDirty();
    }

    void CompletionController::close()
    {
        open_ = false;
        items_.clear();
        shown_.clear();
        if (popup_ != nullptr && popup_->isVisible()) {
            popup_->hide();
        }
    }

    bool CompletionController::isOpen() const
    {
        return open_ && popup_ != nullptr && popup_->isVisible();
    }

    bool CompletionController::accept()
    {
        if (!isOpen() || list_ == nullptr || list_->rows().empty()) {
            return false;
        }
        const CompletionItem chosen = list_->rows()[list_->selected()];
        close();
        const std::size_t caret = text_.controller().cursors().front().caret;
        if (caret < start_ || caret > text_.model().length()) {
            return false;
        }
        const std::size_t end = caret;   // what follows the caret stays
        const std::wstring inserted = newui::utf8ToWide(chosen.name);
        auto* history = dynamic_cast<newui::text::HistoryTextModel*>(&text_.model());
        if (history != nullptr) {
            history->beginGroup();
        }
        text_.model().replace(newui::text::TextRange(start_, end - start_), newui::fromWide(inserted));
        if (history != nullptr) {
            history->endGroup();
        }
        const std::size_t after = start_ + inserted.size();
        text_.controller().setCursors({ newui::text::TextCursor{ after, after } });
        onAccepted(*this, chosen);
        return true;
    }

    std::vector<std::string> CompletionController::listedNames() const
    {
        std::vector<std::string> out;
        if (isOpen() && list_ != nullptr) {
            for (const CompletionItem& row : list_->rows()) {
                out.push_back(row.name);
            }
        }
        return out;
    }

    std::size_t CompletionController::selectedIndex() const
    {
        return list_ != nullptr ? list_->selected() : 0;
    }

    newui::SyncReturn CompletionController::handleKey(newui::TextControl&, std::uint32_t keyMask, std::uint32_t key)
    {
        const std::uint32_t modifiers = keyMask & (newui::kmShift | newui::kmCtrl | newui::kmAlt);
        if (!isOpen()) {
            if (modifiers == 0 && signaturesOpen()) {
                if (key == newui::vkEscape) {
                    closeSignatures();
                    return newui::SyncReturn::Handled;
                }
                if ((key == newui::vkUpArrow || key == newui::vkDownArrow) && tip_->items().size() > 1) {
                    tip_->cycle(key == newui::vkUpArrow ? -1 : 1);
                    placeTip();   // another size
                    return newui::SyncReturn::Handled;
                }
            }
            return newui::SyncReturn::Ignored;
        }
        if (modifiers == 0) {
            switch (key) {
            case newui::vkUpArrow:
                list_->moveSelection(-1);
                return newui::SyncReturn::Handled;
            case newui::vkDownArrow:
                list_->moveSelection(1);
                return newui::SyncReturn::Handled;
            case newui::vkPgUp:
                list_->moveSelection(-static_cast<long>(CompletionList::kVisibleRows));
                return newui::SyncReturn::Handled;
            case newui::vkPgDown:
                list_->moveSelection(static_cast<long>(CompletionList::kVisibleRows));
                return newui::SyncReturn::Handled;
            case newui::vkReturn: {
                // A word already typed out in full: Enter is a new line, not a choice.
                const newui::text::PieceTree all = text_.model().snapshot();
                const std::size_t caret = text_.controller().cursors().front().caret;
                const std::wstring typed = caret >= start_ && caret <= all.length()
                    ? newui::toWideString(all.substring(start_, caret - start_)) : std::wstring();
                if (!list_->rows().empty() && newui::utf8ToWide(list_->rows()[list_->selected()].name) == typed) {
                    close();
                    return newui::SyncReturn::Ignored;
                }
                accept();
                return newui::SyncReturn::Handled;
            }
            case newui::vkTab:
                accept();
                return newui::SyncReturn::Handled;
            case newui::vkEscape:
                close();
                return newui::SyncReturn::Handled;
            default:
                break;
            }
        }
        if (key == newui::vkLeftArrow || key == newui::vkRightArrow || key == newui::vkBackSpace || key == newui::vkDelete) {
            newui::RunLoop::current().post(this, [this]() { refresh(); });   // after the control has moved the caret
            return newui::SyncReturn::Ignored;
        }
        if (key == newui::vkHome || key == newui::vkEnd || (modifiers & (newui::kmCtrl | newui::kmAlt)) != 0) {
            close();
        }
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn CompletionController::handleChar(newui::TextControl&, wchar_t)
    {
        if (open_) {
            refresh();
        }
        return newui::SyncReturn::Ignored;
    }
}
