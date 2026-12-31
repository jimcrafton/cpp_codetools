#include "TerminalView.h"

#include "TerminalFindBar.h"
#include "TerminalKeys.h"

#include <EditorAppearance.h>
#include <Settings.h>

#include <newui/clipboardmgr.h>
#include <newui/controls.h>
#include <newui/frame.h>
#include <newui/menus.h>
#include <newui/mouse_constants.h>
#include <newui/rootview.h>
#include <newui/uicolormanager.h>
#include <newui/uiinputmanager.h>
#include <newui/utils.h>

#include <cmath>
#include <filesystem>

namespace codetools
{
    namespace
    {
        constexpr int kCtrlC = 3;
        constexpr int kCtrlF = 6;
        constexpr int kCtrlV = 22;
        constexpr int kEscape = 27;
        constexpr double kPixelsPerPoint = 96.0 / 72.0;

        std::uint32_t themeColor(newui::UIColorRole role)
        {
            return newui::UIColorManager::colorFor(role).toBLRgba32().value & 0xFFFFFF;
        }
    }

    TerminalView::TerminalView()
    {
        setName("terminalView");
        setVisible(true);
        setAcceptsFocus(true);
        setWantsTabKey(true);
        setCursor(newui::Cursor(newui::CursorKind::IBeam));
        model_ = createOwned<TerminalModel>();
        scrollBar_ = new newui::ScrollBar();
        scrollBar_->setName("terminalScrollBar");
        scrollBar_->setVisible(true);
        scrollBar_->useFluentStyle(true);
        addChild(scrollBar_);
        findBar_ = new TerminalFindBar();
        addChild(findBar_);
        connect(findBar_->onQueryChanged, [this](TerminalFindBar&) {
            search(true);
            return newui::SyncReturn::Handled;
        });
        connect(findBar_->onStep, [this](TerminalFindBar&, bool up) {
            stepFind(up);
            return newui::SyncReturn::Handled;
        });
        connect(findBar_->onCloseWanted, [this](TerminalFindBar&) {
            closeFind();
            takeFocus();
            return newui::SyncReturn::Handled;
        });
        readFont();

        connect(model_->onChanged, [this](newui::Model&) {
            endHover();
            if (findBar_->isVisible() && !searchPosted_)
            {
                searchPosted_ = true;
                newui::RunLoop::current().postDelayed(this, kFindAgain, [this]() {
                    searchPosted_ = false;
                    search(false);
                    return true;   // once
                });
            }
            updateScrollBar();
            repaint();
            return newui::SyncReturn::Handled;
        });
        connect(model_->onStarted, [this](TerminalModel&) {
            stopDragging();
            selection_.clear();
            follows_ = true;
            return newui::SyncReturn::Handled;
        });
        connect(scrollBar_->onValueChanged, [this](newui::ScrollBar& bar) {
            if (!settingScrollBar_)
            {
                scrollTo(static_cast<std::size_t>(std::lround(bar.value())));
            }
            return newui::SyncReturn::Handled;
        });
        connect(newui::UIInputManager::instance().keyClaimed,
                [this](newui::UIInputManager&, const newui::View* target, std::uint32_t keyMask, std::uint32_t key, bool& claimed) {
            if (!claimsKey(target, keyMask, key))
            {
                return newui::SyncReturn::Ignored;
            }
            claimed = true;
            return newui::SyncReturn::Handled;
        });
        // Several appearance keys change at once when the Options dialog applies: read once, after them.
        connect(CodeToolsVsix::Settings::instance().onChanged, [this](CodeToolsVsix::Settings&, std::string key) {
            if (key.rfind(CodeToolsVsix::EditorAppearance::kKeyPrefix, 0) == 0 && !fontPosted_)
            {
                fontPosted_ = true;
                newui::RunLoop::current().post(this, [this]() {
                    fontPosted_ = false;
                    readFont();
                    fit();
                    repaint();
                });
            }
            return newui::SyncReturn::Ignored;
        });
        onKeyDown.add(this, &TerminalView::handleKeyDown);
        onKeyPress.add(this, &TerminalView::handleKeyPress);
        onMouseDown.add(this, &TerminalView::handleMouseDown);
        onMouseMove.add(this, &TerminalView::handleMouseMove);
        onMouseUp.add(this, &TerminalView::handleMouseUp);
        onMouseDblClick.add(this, &TerminalView::handleDoubleClick);
        onMouseLeft.add([this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            endHover();
            return newui::SyncReturn::Ignored;
        });
        onMouseWheel.add(this, &TerminalView::handleWheel);
        onSizeChanged.add(this, &TerminalView::handleSizeChanged);
        onGotFocus.add([this](newui::View&) {
            focusChanged(true);
            return newui::SyncReturn::Handled;
        });
        onLostFocus.add([this](newui::View&) {
            focusChanged(false);
            return newui::SyncReturn::Handled;
        });
    }

    void TerminalView::beforeDestruction()
    {
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        newui::SubView::beforeDestruction();
    }

    void TerminalView::repaint()
    {
        newui::RootView* root = rootView();
        if (root != nullptr && isVisible())   // a tab behind another changes nothing on the screen
        {
            root->markDirty();
        }
    }

    // The editors' font (Options > Fonts and Colors, All languages).
    void TerminalView::readFont()
    {
        using Appearance = CodeToolsVsix::EditorAppearance;
        const Appearance::Font font = Appearance::fromSettings(CodeToolsVsix::Settings::instance()).resolveFont(Appearance::kAll);
        const double points = font.size > 0.0 ? font.size : Appearance::kBuiltInFontSize;
        painter_.setFont(font.family, static_cast<float>(points * kPixelsPerPoint));
    }

    void TerminalView::setNotice(const std::string& notice)
    {
        notice_ = notice;
        repaint();
    }

    // ---- size ----

    std::optional<TerminalSize> TerminalView::fittingSize() const
    {
        const newui::Size size = bounds().size();
        const float width = size.width - kScrollBarWidth - 2.0f * kPadding;
        const float height = size.height - 2.0f * kPadding;
        const newui::Size& cell = painter_.cell();
        if (width < 2.0f * cell.width || height < cell.height)
        {
            return std::nullopt;
        }
        return TerminalSize{static_cast<std::size_t>(width / cell.width), static_cast<std::size_t>(height / cell.height)};
    }

    void TerminalView::fit()
    {
        if (const std::optional<TerminalSize> size = fittingSize())
        {
            const TerminalSize now = model_->grid().size();
            if (size->columns != now.columns || size->rows != now.rows)
            {
                stopDragging();
                selection_.clear();   // its lines are wrapped anew
            }
            model_->resize(*size);
        }
    }

    newui::SyncReturn TerminalView::handleSizeChanged(newui::View&, const newui::Size& size)
    {
        scrollBar_->setBounds(newui::Rect(size.width - kScrollBarWidth, 0.0f, kScrollBarWidth, size.height));
        const float left = size.width - kScrollBarWidth - TerminalFindBar::kWidth - kPadding;
        findBar_->setBounds(newui::Rect(left > 0.0f ? left : 0.0f, 0.0f, TerminalFindBar::kWidth, TerminalFindBar::kHeight));
        if (!model_->running())
        {
            fit();
            return newui::SyncReturn::Ignored;
        }
        newui::RunLoop& loop = newui::RunLoop::current();
        loop.cancelDelayed(resizeTimer_);
        resizeTimer_ = loop.postDelayed(this, kResizeDelay, [this]() {
            resizeTimer_ = newui::RunLoop::kInvalidTimerHandle;
            fit();
            return true;   // once
        });
        return newui::SyncReturn::Ignored;
    }

    // ---- scrolling ----

    std::size_t TerminalView::firstLine() const
    {
        const TerminalGrid& grid = model_->grid();
        const std::size_t last = grid.scrollbackLines();
        if (follows_)
        {
            return last;
        }
        const std::size_t line = top_ > grid.droppedLines() ? top_ - grid.droppedLines() : 0;
        return line < last ? line : last;
    }

    void TerminalView::scrollTo(std::size_t line)
    {
        const TerminalGrid& grid = model_->grid();
        follows_ = line >= grid.scrollbackLines();
        followsAfterDrag_ = false;
        top_ = grid.droppedLines() + line;
        endHover();
        updateScrollBar();
        repaint();
    }

    void TerminalView::scrollBy(bool down, std::size_t lines)
    {
        const std::size_t first = firstLine();
        scrollTo(down ? first + lines : first > lines ? first - lines : 0);
    }

    void TerminalView::updateScrollBar()
    {
        const TerminalGrid& grid = model_->grid();
        settingScrollBar_ = true;
        scrollBar_->setRange(0.0f, static_cast<float>(grid.lineCount()));
        scrollBar_->setPageSize(static_cast<float>(grid.size().rows));
        scrollBar_->setValue(static_cast<float>(firstLine()));
        settingScrollBar_ = false;
    }

    newui::SyncReturn TerminalView::handleWheel(newui::View&, const newui::Point&, float delta)
    {
        wheel_ += delta / kWheelNotch * static_cast<float>(kWheelLines);
        const float whole = std::trunc(wheel_);
        wheel_ -= whole;
        if (whole != 0.0f)
        {
            scrollBy(whole < 0.0f, static_cast<std::size_t>(std::fabs(whole)));
        }
        return newui::SyncReturn::Handled;
    }

    // ---- selecting ----

    void TerminalView::clearSelection()
    {
        if (selection_.started())
        {
            selection_.clear();
            repaint();
        }
    }

    bool TerminalView::copy()
    {
        const std::string text = selection_.text(model_->grid());
        if (text.empty())
        {
            return false;
        }
        std::wstring lines;
        for (const wchar_t c : newui::utf8ToWide(text))
        {
            if (c == L'\n')
            {
                lines += L'\r';
            }
            lines += c;
        }
        const std::u16string copied = newui::fromWide(lines);
        for (std::size_t attempt = 0; attempt < kCopyAttempts; ++attempt)
        {
            if (newui::ClipboardManager::setText(copied, this))
            {
                clearSelection();
                return true;
            }
        }
        onCopyFailed(*this);
        return true;   // still not the program's Ctrl+C
    }

    // Output that comes while the button is down must not move the lines under the pointer.
    void TerminalView::startDragging()
    {
        top_ = model_->grid().droppedLines() + firstLine();
        followsAfterDrag_ = follows_;
        follows_ = false;
        dragging_ = true;
    }

    void TerminalView::press(const newui::Point& at, TerminalSelection::Unit unit)
    {
        startDragging();
        dragAt_ = at;
        const float row = (at.y - kPadding) / painter_.cell().height;
        const std::size_t line = firstLine() + static_cast<std::size_t>(row > 0.0f ? row : 0.0f);
        selection_.begin(model_->grid(), line, (at.x - kPadding) / painter_.cell().width, unit);
        repaint();
    }

    void TerminalView::dragTo(const newui::Point& at)
    {
        dragAt_ = at;
        const std::size_t rows = model_->grid().size().rows;
        const float row = std::floor((at.y - kPadding) / painter_.cell().height);
        const bool above = at.y < 0.0f;
        const bool below = at.y >= bounds().size().height;
        const std::size_t shown = row <= 0.0f ? 0 : static_cast<std::size_t>(row);
        selection_.extend(model_->grid(), firstLine() + (shown < rows ? shown : rows - 1), (at.x - kPadding) / painter_.cell().width);
        repaint();
        if ((above || below) && dragTimer_ == newui::RunLoop::kInvalidTimerHandle)
        {
            dragTimer_ = newui::RunLoop::current().postDelayed(this, kDragScroll, [this]() {
                const bool up = dragAt_.y < 0.0f;
                if (!dragging_ || (!up && dragAt_.y < bounds().size().height))
                {
                    dragTimer_ = newui::RunLoop::kInvalidTimerHandle;
                    return true;   // done
                }
                scrollBy(!up, 1);
                follows_ = false;
                dragTo(dragAt_);
                return false;
            });
        }
    }

    void TerminalView::stopDragging()
    {
        if (dragging_)
        {
            dragging_ = false;
            follows_ = followsAfterDrag_ || firstLine() == model_->grid().scrollbackLines();
            updateScrollBar();
            repaint();
        }
    }

    newui::SyncReturn TerminalView::handleMouseDown(newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t keyMask)
    {
        takeFocus();
        if ((buttons & newui::mbmRightButton) != 0)
        {
            newui::RunLoop::current().post(this, [this, at]() { showMenu(at); });   // after the press
            return newui::SyncReturn::Handled;
        }
        if ((buttons & newui::mbmLeftButton) == 0)
        {
            return newui::SyncReturn::Ignored;
        }
        if ((keyMask & newui::kmShift) != 0 && selection_.started())
        {
            startDragging();
            dragTo(at);
            return newui::SyncReturn::Handled;
        }
        if (keyMask == newui::kmCtrl)
        {
            if (const std::optional<TerminalLink> link = linkUnder(at))
            {
                openLater(*link);
                return newui::SyncReturn::Handled;
            }
        }
        const newui::Size& cell = painter_.cell();
        const bool third = std::chrono::steady_clock::now() - doubleClickTime_ < std::chrono::milliseconds(::GetDoubleClickTime()) &&
                           std::fabs(at.x - doubleClickAt_.x) < cell.width && std::fabs(at.y - doubleClickAt_.y) < cell.height;
        press(at, third ? TerminalSelection::Unit::Line : TerminalSelection::Unit::Character);
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn TerminalView::handleDoubleClick(newui::View&, const newui::Point& at, std::uint32_t buttons, std::uint32_t)
    {
        if ((buttons & newui::mbmLeftButton) == 0)
        {
            return newui::SyncReturn::Ignored;
        }
        doubleClickTime_ = std::chrono::steady_clock::now();
        doubleClickAt_ = at;
        press(at, TerminalSelection::Unit::Word);
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn TerminalView::handleMouseMove(newui::View&, const newui::Point& at, std::uint32_t, std::uint32_t keyMask)
    {
        if (!dragging_)
        {
            hoverOver(at, (keyMask & newui::kmCtrl) != 0);
            return newui::SyncReturn::Ignored;
        }
        dragTo(at);
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn TerminalView::handleMouseUp(newui::View&, const newui::Point&, std::uint32_t, std::uint32_t)
    {
        if (!dragging_)
        {
            return newui::SyncReturn::Ignored;
        }
        stopDragging();
        if (!selection_.range(model_->grid()))
        {
            clearSelection();   // a click
        }
        return newui::SyncReturn::Handled;
    }

    // ---- find ----

    void TerminalView::openFind()
    {
        std::wstring seed = newui::utf8ToWide(selection_.text(model_->grid()));
        if (seed.find(L'\n') != std::wstring::npos)
        {
            seed.clear();
        }
        findBar_->setVisible(true);
        search(false);   // for the text that was there
        findBar_->begin(seed);
        repaint();
    }

    void TerminalView::closeFind()
    {
        findBar_->setVisible(false);
        matches_.clear();
        match_.reset();
        repaint();
    }

    std::size_t TerminalView::matchNearView() const
    {
        const std::size_t end = model_->grid().droppedLines() + firstLine() + model_->grid().size().rows;
        for (std::size_t i = 0; i < matches_.size(); ++i)
        {
            if (matches_[i].from.line < end)
            {
                return i;
            }
        }
        return matches_.size() - 1;
    }

    void TerminalView::search(bool typed)
    {
        if (!findBar_->isVisible())
        {
            return;
        }
        const std::optional<TerminalMatch> was = match_ ? std::optional<TerminalMatch>(matches_[*match_]) : std::nullopt;
        matches_ = findInTerminal(model_->grid(), findBar_->query(), findBar_->matchCase(), kMaxMatches);
        match_.reset();
        // The one gone to is still the one while its text is there: also as more of the word is typed.
        for (std::size_t i = 0; was && i < matches_.size() && !match_; ++i)
        {
            if (matches_[i].from.line == was->from.line && matches_[i].from.column == was->from.column)
            {
                match_ = i;
            }
        }
        if (typed && !match_ && !matches_.empty())
        {
            match_ = matchNearView();
        }
        if (typed)
        {
            showMatch();
        }
        updateFindCount();
        repaint();
    }

    void TerminalView::stepFind(bool up)
    {
        search(false);   // output may have come since
        if (matches_.empty())
        {
            return;
        }
        const std::size_t count = matches_.size();
        match_ = !match_ ? matchNearView() : (up ? *match_ + 1 : *match_ + count - 1) % count;
        showMatch();
        updateFindCount();
        repaint();
    }

    void TerminalView::showMatch()
    {
        const TerminalGrid& grid = model_->grid();
        if (!match_ || matches_[*match_].from.line < grid.droppedLines())
        {
            return;
        }
        const std::size_t line = matches_[*match_].from.line - grid.droppedLines();
        const std::size_t rows = grid.size().rows;
        // Not under the bar either, which covers the first rows; the very first lines can't be moved from there.
        const std::size_t covered = static_cast<std::size_t>(TerminalFindBar::kHeight / painter_.cell().height) + 1;
        const std::size_t first = firstLine();
        if (line < first + (covered < rows ? covered : 0) || line >= first + rows)
        {
            scrollTo(line > rows / 2 ? line - rows / 2 : 0);
        }
    }

    void TerminalView::updateFindCount()
    {
        const std::string total = std::to_string(matches_.size()) + (matches_.size() == kMaxMatches ? "+" : "");
        findBar_->setCount(findBar_->query().empty() ? std::string()
                           : matches_.empty()        ? std::string("None")
                           : match_                  ? std::to_string(matches_.size() - *match_) + " of " + total   // counted from the top
                                                     : total);
    }

    // ---- links ----

    std::optional<TerminalPosition> TerminalView::cellUnder(const newui::Point& at) const
    {
        const TerminalSize size = model_->grid().size();
        const float row = (at.y - kPadding) / painter_.cell().height;
        const float column = (at.x - kPadding) / painter_.cell().width;
        if (row < 0.0f || column < 0.0f || row >= static_cast<float>(size.rows) || column >= static_cast<float>(size.columns))
        {
            return std::nullopt;
        }
        return TerminalPosition{firstLine() + static_cast<std::size_t>(row), static_cast<std::size_t>(column)};
    }

    std::optional<TerminalLink> TerminalView::linkUnder(const newui::Point& at)
    {
        const std::optional<TerminalPosition> cell = cellUnder(at);
        if (!cell)
        {
            return std::nullopt;
        }
        return terminalLinkAt(model_->grid(), *cell, [this](const std::string& path, const std::string& directory) {
            std::string file;
            onFindFile.syncCallFirst(*this, path, directory, file);
            return file;
        });
    }

    void TerminalView::hoverOver(const newui::Point& at, bool ctrl)
    {
        const std::optional<TerminalPosition> cell = cellUnder(at);
        const bool same = cell && hoverCell_ && cell->line == hoverCell_->line && cell->column == hoverCell_->column;
        if (!same)
        {
            const bool had = hover_.has_value();
            hoverCell_ = cell;
            hover_ = linkUnder(at);
            if (had || hover_)
            {
                repaint();
            }
        }
        const newui::CursorKind kind = hover_ && ctrl ? newui::CursorKind::Hand : newui::CursorKind::IBeam;
        if (cursor().kind() != kind)
        {
            setCursor(newui::Cursor(kind));
        }
    }

    void TerminalView::endHover()
    {
        hoverCell_.reset();
        if (hover_)
        {
            hover_.reset();
            setCursor(newui::Cursor(newui::CursorKind::IBeam));
            repaint();
        }
    }

    void TerminalView::openLater(const TerminalLink& link)
    {
        newui::RunLoop::current().post(this, [this, link]() { onOpenLink(*this, link); });
    }

    void TerminalView::showMenu(const newui::Point& at)
    {
        newui::Frame* frame = rootView() != nullptr ? rootView()->getFrame() : nullptr;
        if (frame == nullptr)
        {
            return;
        }
        std::vector<newui::PopupMenuEntry> entries;
        if (const std::optional<TerminalLink> link = linkUnder(at))
        {
            const std::string name = std::filesystem::u8path(link->file).filename().u8string();
            entries.push_back({"Open " + name + ", Line " + std::to_string(link->line), false, false, [this, link]() { openLater(*link); },
                               "Ctrl+Click"});
            entries.push_back({"", false, true, {}, ""});
        }
        if (selection_.range(model_->grid()))
        {
            entries.push_back({"Copy", false, false, [this]() { copy(); }, "Ctrl+Shift+C"});
        }
        if (model_->running())
        {
            entries.push_back({"Paste", false, false, [this]() { paste(); }, "Ctrl+V"});
        }
        entries.push_back({"Select All", false, false, [this]() {
            selection_.selectAll(model_->grid());
            repaint();
        }, ""});
        entries.push_back({"Find...", false, false, [this]() { openFind(); }, "Ctrl+Shift+F"});
        newui::popupMenu(*frame, entries, localToScreen(at));
    }

    // ---- the keyboard ----

    void TerminalView::takeFocus()
    {
        if (newui::RootView* root = rootView())
        {
            root->takeKeyboard(this);   // from an editor too, which has a window of its own
        }
    }

    void TerminalView::focusChanged(bool focused)
    {
        focused_ = focused;
        if (model_->grid().modes().focusEvents)
        {
            model_->send(focused ? "\x1b[I" : "\x1b[O");
        }
        repaint();
    }

    // Ctrl with a letter or Space is the shell's while one runs here: Ctrl+W deletes a word and does not close a document.
    // The function keys and what has Shift or Alt too stay the IDE's, but for Ctrl+Shift+F.
    bool TerminalView::claimsKey(const newui::View* target, std::uint32_t keyMask, std::uint32_t key) const
    {
        const newui::RootView* root = rootView();
        if (keyMask == (newui::kmCtrl | newui::kmShift) && key == newui::vkLetterF)
        {
            return root != nullptr && target == root && root->focusedSubView() == this;   // its own Find
        }
        const bool letter = (key >= newui::vkLetterA && key <= newui::vkLetterZ) || key == newui::vkSpaceBar;
        return letter && keyMask == newui::kmCtrl && model_->running() && root != nullptr && target == root &&
               root->focusedSubView() == this;
    }

    void TerminalView::send(const std::string& bytes)
    {
        if (bytes.empty() || !model_->running())
        {
            return;
        }
        clearSelection();
        if (!follows_)
        {
            scrollTo(model_->grid().scrollbackLines());
        }
        model_->send(bytes);
    }

    void TerminalView::paste()
    {
        std::u16string text;
        if (newui::ClipboardManager::getText(text))
        {
            send(terminalPaste(newui::utf16ToUtf8(text), model_->grid().modes()));
        }
    }

    newui::SyncReturn TerminalView::handleKeyDown(newui::View&, std::uint32_t keyMask, int, int, std::uint32_t key)
    {
        if (keyMask == newui::kmShift && (key == newui::vkPgUp || key == newui::vkPgDown))
        {
            const std::size_t rows = model_->grid().size().rows;
            scrollBy(key == newui::vkPgDown, rows > 1 ? rows - 1 : 1);
            return newui::SyncReturn::Handled;
        }
        if (keyMask == (newui::kmCtrl | newui::kmShift) && key == newui::vkLetterF)
        {
            openFind();
            return newui::SyncReturn::Handled;
        }
        if (keyMask == newui::kmCtrl && (key == newui::vkPgUp || key == newui::vkPgDown))
        {
            onSwitchTab(*this, key == newui::vkPgDown);
            return newui::SyncReturn::Handled;
        }
        if (keyMask == newui::kmShift && key == newui::vkInsert)
        {
            paste();
            return newui::SyncReturn::Handled;
        }
        if (keyMask == newui::kmCtrl && key == newui::vkInsert)
        {
            copy();
            return newui::SyncReturn::Handled;
        }
        const std::string bytes = terminalKey(key, keyMask, model_->grid().modes());
        if (bytes.empty())
        {
            return newui::SyncReturn::Ignored;   // its character comes to handleKeyPress
        }
        send(bytes);
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn TerminalView::handleKeyPress(newui::View&, std::uint32_t keyMask, int character, int, std::uint32_t)
    {
        if (character == kCtrlF && (keyMask & newui::kmShift) != 0)
        {
            return newui::SyncReturn::Handled;   // opened find
        }
        // Ctrl+C copies what is selected and is the program's otherwise; Ctrl+Shift+C only ever copies.
        if (character == kCtrlC && (copy() || (keyMask & newui::kmShift) != 0))
        {
            return newui::SyncReturn::Handled;
        }
        if (character == kEscape && selection_.started())
        {
            clearSelection();
            return newui::SyncReturn::Handled;
        }
        if (!model_->running())
        {
            if (character == '\r')
            {
                onStartWanted(*this);
            }
            return newui::SyncReturn::Handled;
        }
        if (character == kCtrlV)
        {
            paste();
            return newui::SyncReturn::Handled;
        }
        char32_t whole = static_cast<char32_t>(character);
        if (character >= 0xD800 && character <= 0xDBFF)
        {
            highSurrogate_ = static_cast<char16_t>(character);
            return newui::SyncReturn::Handled;
        }
        if (character >= 0xDC00 && character <= 0xDFFF && highSurrogate_ != 0)
        {
            whole = 0x10000 + ((static_cast<char32_t>(highSurrogate_) - 0xD800) << 10) + (whole - 0xDC00);
        }
        highSurrogate_ = 0;
        send(terminalCharacter(whole, keyMask));
        return newui::SyncReturn::Handled;
    }

    // ---- drawing ----

    newui::Point TerminalView::cellAt(std::size_t row, std::size_t column) const
    {
        const newui::Size& cell = painter_.cell();
        return newui::Point(kPadding + static_cast<float>(column) * cell.width, kPadding + static_cast<float>(row) * cell.height);
    }

    void TerminalView::paint(BLContext& ctx)
    {
        const newui::Size size = bounds().size();
        const TerminalPalette palette = TerminalPalette::forTheme(newui::UIColorManager::isDarkMode(), themeColor(newui::UIColorRole::ControlText),
                                                                  themeColor(newui::UIColorRole::ControlBackground));
        ctx.set_fill_style(BLRgba32(0xFF000000u | palette.background));
        ctx.fill_rect(BLRect(0.0, 0.0, size.width, size.height));

        const TerminalGrid& grid = model_->grid();
        const std::size_t first = firstLine();
        const std::optional<TerminalSelection::Range> selected = selection_.range(grid);
        std::size_t used = 0;   // rows down to the last one with something on it
        for (std::size_t r = 0; r < grid.size().rows; ++r)
        {
            const TerminalLine& line = grid.line(first + r);
            painter_.paintLine(ctx, grid, line, cellAt(r, 0), palette);
            const std::size_t absolute = grid.droppedLines() + first + r;
            for (std::size_t m = 0; m < matches_.size(); ++m)
            {
                const TerminalMatch& match = matches_[m];
                if (absolute >= match.from.line && absolute <= match.to.line)
                {
                    painter_.paintSelection(ctx, cellAt(r, 0), absolute == match.from.line ? match.from.column : 0,
                                            absolute == match.to.line ? match.to.column : grid.size().columns, palette.colors[3],
                                            match_ == m ? kCurrentMatchAlpha : kMatchAlpha);
                }
            }
            if (selected && first + r >= selected->from.line && first + r <= selected->to.line)
            {
                painter_.paintSelection(ctx, cellAt(r, 0), first + r == selected->from.line ? selected->from.column : 0,
                                        first + r == selected->to.line ? selected->to.column : grid.size().columns,
                                        themeColor(newui::UIColorRole::HighlightBackground));
            }
            if (hover_ && first + r >= hover_->from.line && first + r <= hover_->to.line)
            {
                painter_.paintUnderline(ctx, cellAt(r, 0), first + r == hover_->from.line ? hover_->from.column : 0,
                                        first + r == hover_->to.line ? hover_->to.column : grid.size().columns, palette.foreground);
            }
            if (!grid.lineText(first + r).empty())
            {
                used = r + 1;
            }
        }
        if (!model_->running())
        {
            const std::size_t row = used < grid.size().rows ? used : grid.size().rows - 1;
            if (follows_ && used < grid.size().rows)
            {
                painter_.paintMessage(ctx, notice_.empty() ? "No shell is running. Press Enter to start one." : notice_, cellAt(row, 0), themeColor(newui::UIColorRole::MutedText));
            }
            return;
        }
        const TerminalPosition cursor = grid.cursor();
        const std::size_t row = grid.scrollbackLines() - first + cursor.line;
        if (grid.modes().cursorVisible && row < grid.size().rows)
        {
            painter_.paintCursor(ctx, grid, grid.line(first + row).cells[cursor.column], cellAt(row, cursor.column), palette, focused_);
        }
    }

    void TerminalView::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        const TerminalGrid& grid = model_->grid();
        const newui::Size& cell = painter_.cell();
        const std::size_t first = firstLine();
        for (std::size_t r = 0; r < grid.size().rows; ++r)
        {
            newui::AutomationItem item;
            item.kind = "line";
            item.text = grid.lineText(first + r);
            const newui::Point at = cellAt(r, 0);
            item.bounds = newui::Rect(at.x, at.y, cell.width * static_cast<float>(grid.size().columns), cell.height);
            out.push_back(item);
        }
        newui::AutomationItem cursor;
        cursor.kind = "cursor";
        cursor.detail = std::to_string(grid.cursor().line) + "," + std::to_string(grid.cursor().column) + " size " +
                        std::to_string(grid.size().columns) + "x" + std::to_string(grid.size().rows);
        cursor.selected = focused_;
        cursor.muted = !model_->running();
        cursor.text = model_->running() ? std::string() : notice_;
        const newui::Point at = cellAt(grid.cursor().line, grid.cursor().column);
        cursor.bounds = newui::Rect(at.x, at.y, cell.width, cell.height);
        out.push_back(cursor);
        if (match_ && matches_[*match_].from.line >= grid.droppedLines() + first &&
            matches_[*match_].to.line < grid.droppedLines() + first + grid.size().rows)
        {
            const TerminalMatch& match = matches_[*match_];
            const std::size_t row = match.from.line - grid.droppedLines() - first;
            newui::AutomationItem item;
            item.kind = "match";
            item.text = grid.lineText(first + row);
            item.detail = std::to_string(match.from.column);
            const newui::Point place = cellAt(row, match.from.column);
            item.bounds = newui::Rect(place.x, place.y, cell.width, cell.height);
            out.push_back(item);
        }
        if (hover_)
        {
            newui::AutomationItem link;
            link.kind = "link";
            link.text = grid.text(hover_->from, hover_->to);
            link.detail = hover_->file + "|" + std::to_string(hover_->line) + "," + std::to_string(hover_->column);
            link.bounds = newui::Rect(0.0f, 0.0f, bounds().size().width, bounds().size().height);
            out.push_back(link);
        }
        if (selection_.range(grid))
        {
            newui::AutomationItem selection;
            selection.kind = "selection";
            selection.text = selection_.text(grid);
            selection.bounds = newui::Rect(0.0f, 0.0f, bounds().size().width, bounds().size().height);
            out.push_back(selection);
        }
    }
}
