#include "DocumentTabs.h"
#include "ExplorerModel.h"
#include "HiddenBuffer.h"
#include "TextEncoding.h"
#include "ThemeEvents.h"

#include <newui/layout.h>
#include <newui/rootview.h>

#include <newui/runloop.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>

#include <algorithm>
#include <cwchar>
#include <filesystem>

namespace CodeToolsVsix
{
    // A tab's page: an empty SubView whose only job is to keep its editor's child window exactly on
    // the page's rectangle (in the RootView's client coordinates) - shown while the page is the
    // selected one, hidden otherwise. A page can be moved without being resized (a Splitter divider
    // dragged), which no setBounds() would report, so it re-checks when painted too.
    class EditorPage : public newui::TabPage
    {
    public:
        void attach(NativeEditor* editor)
        {
            editor_ = editor;
            window_ = editor != nullptr ? editor->windowHandle() : nullptr;
            shown_ = false;
            if (window_ != nullptr) {
                ::ShowWindow(window_, SW_HIDE);   // a new child window starts at the origin, visible
            }
            syncWindow();
        }

        void setBounds(const newui::Rect& bounds) override
        {
            newui::TabPage::setBounds(bounds);
            syncWindow();
        }

        void setVisible(bool visible) override
        {
            newui::TabPage::setVisible(visible);
            syncWindow();
        }

        void paint(BLContext& ctx) override
        {
            newui::TabPage::paint(ctx);
            syncWindow();
        }

        void syncWindow()
        {
            if (window_ == nullptr) {
                return;
            }
            newui::RootView* root = rootView();
            const newui::Size size = bounds().size();
            if (root == nullptr || !isVisible() || size.width <= 0.0f || size.height <= 0.0f) {
                if (shown_) {
                    ::ShowWindow(window_, SW_HIDE);
                    shown_ = false;
                }
                return;
            }

            const newui::Point origin = root->accumulatedOffset(this);
            const newui::Rect target(origin, size);
            if (!shown_) {
                shown_ = true;
                ::ShowWindow(window_, SW_SHOWNOACTIVATE);
            }
            if (target == last_) {
                return;
            }
            last_ = target;
            editor_->setWindowBounds(target);
        }

    private:
        NativeEditor* editor_ = nullptr;
        HWND window_ = nullptr;
        bool shown_ = false;
        newui::Rect last_;
    };

    namespace
    {
        bool separator(wchar_t c) { return c == L'/' || c == L'\\'; }

        // A '.' segment or a doubled separator: only then is lexically_normal needed.
        bool needsNormalizing(const std::wstring& path)
        {
            for (std::size_t i = 1; i < path.size(); ++i) {
                if (separator(path[i - 1]) && (path[i] == L'.' || separator(path[i])) && i > 1) {
                    return true;
                }
            }
            return false;
        }

        // Called per hidden buffer per lookup (hundreds each recheck): compares in place, normalizing only when needed.
        bool samePath(const std::wstring& a, const std::wstring& b)
        {
            if (a.size() == b.size()) {
                bool same = true;
                for (std::size_t i = 0; i < a.size() && same; ++i) {
                    same = (separator(a[i]) && separator(b[i])) || ::towlower(a[i]) == ::towlower(b[i]);
                }
                if (same) {
                    return true;
                }
            }
            if (!needsNormalizing(a) && !needsNormalizing(b)) {
                return false;
            }
            const std::wstring left = std::filesystem::path(a).lexically_normal().wstring();
            const std::wstring right = std::filesystem::path(b).lexically_normal().wstring();
            return ::_wcsicmp(left.c_str(), right.c_str()) == 0;
        }
    }

    DocumentTabs::DocumentTabs(EditorFactory factory)
        : factory_(std::move(factory))
    {
        setVisible(true);

        auto layout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
        layout->setSpacing(0.0f);
        layout->setPadding(0.0f);
        setLayout(std::move(layout));

        tabControl_ = new newui::TabControl();
        tabControl_->setName("documentTabStrip");   // the DocumentTabs itself may be "documentTabs"
        tabControl_->useFluentStyle(true);
        tabControl_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        tabControl_->onTabChanged.add(this, &DocumentTabs::handleTabChanged);
        addChild(tabControl_);
        connect(ThemeEvents::instance().onChanged, [this](ThemeEvents&) {
            refreshIcons();   // the light and dark ones are different files
            return newui::SyncReturn::Ignored;
        });
    }

    DocumentTabs::~DocumentTabs()
    {
        closeAll();
    }

    std::string DocumentTabs::titleFor(const std::wstring& path, bool dirty)
    {
        return titleFor(path, dirty, DiskState::InSync);
    }

    std::string DocumentTabs::titleFor(const std::wstring& path, bool dirty, DiskState state)
    {
        std::string title = wideToUtf8(std::filesystem::path(path).filename().wstring());
        if (title.empty()) {
            title = wideToUtf8(path);
        }
        if (dirty) title += " *";
        if (state == DiskState::Changed) title += " (changed on disk)";
        if (state == DiskState::Deleted) title += " (deleted)";
        return title;
    }

    DocumentTabs::DiskStamp DocumentTabs::stampOf(const std::wstring& path)
    {
        DiskStamp stamp;
        std::error_code ec;
        const std::filesystem::path file(path);
        if (!std::filesystem::is_regular_file(file, ec)) return stamp;
        stamp.size = std::filesystem::file_size(file, ec);
        stamp.time = static_cast<std::int64_t>(std::filesystem::last_write_time(file, ec).time_since_epoch().count());
        stamp.exists = !ec;
        return stamp;
    }

    DocumentTabs::DiskState DocumentTabs::diskStateAt(std::size_t index) const
    {
        return index < tabs_.size() ? tabs_[index].state : DiskState::InSync;
    }

    void DocumentTabs::watchTab(Tab& tab)
    {
        if (watcher_ == nullptr) {
            newui::RunLoop& loop = newui::RunLoop::current();
            if (!loop) return;   // no loop pumping (a test): nothing to deliver to
            watcher_ = std::make_unique<newui::FileWatcher>(loop);
            watcher_->onChanged.add(this, &DocumentTabs::handleDiskChanges);
        }
        newui::FileWatcher::Options options;
        options.debounce = std::chrono::milliseconds(150);
        tab.watchId = watcher_->watchFile(newui::wideToUtf8(tab.path), options);
    }

    void DocumentTabs::unwatchTab(Tab& tab)
    {
        if (watcher_ != nullptr && tab.watchId != newui::FileWatcher::kInvalidWatch) watcher_->unwatch(tab.watchId);
        tab.watchId = newui::FileWatcher::kInvalidWatch;
    }

    newui::SyncReturn DocumentTabs::handleDiskChanges(newui::FileWatcher&, const newui::FileWatcher::Changes& changes)
    {
        applyDiskChanges(changes);
        return newui::SyncReturn::Handled;
    }

    void DocumentTabs::applyDiskChanges(const newui::FileWatcher::Changes& changes)
    {
        if (applyingDiskChanges_) return;
        applyingDiskChanges_ = true;
        for (const newui::FileWatcher::Change& change : changes) {
            const std::wstring path = newui::utf8ToWide(change.path);
            for (Tab& tab : tabs_) {
                if (samePath(tab.path, path)) {
                    reactToDiskChange(tab);
                    break;
                }
            }
            for (Tab& tab : hidden_) {
                if (samePath(tab.path, path)) {
                    reactToDiskChange(tab);
                    break;
                }
            }
        }
        applyingDiskChanges_ = false;
        refreshTitles();
    }

    void DocumentTabs::editorSaved(NativeEditor* editor)
    {
        for (Tab& tab : tabs_) {
            if (tab.editor.get() != editor) continue;
            const std::wstring current = editor->currentPath();
            if (!current.empty()) tab.path = current;   // a Save As: this is the file just written
            tab.stamp = stampOf(tab.path);
            tab.state = DiskState::InSync;
        }
        for (Tab& tab : hidden_) {
            if (tab.editor.get() == editor) {
                tab.stamp = stampOf(tab.path);
                tab.state = DiskState::InSync;
            }
        }
        refreshTitles();
    }

    void DocumentTabs::reactToDiskChange(Tab& tab)
    {
        const DiskStamp now = stampOf(tab.path);
        if (now == tab.stamp) return;   // the editor's own save, or already dealt with
        if (!now.exists) {
            tab.stamp = now;
            tab.state = DiskState::Deleted;   // the text stays; saving writes it out again
            return;
        }
        if (tab.page == nullptr) {
            // A hidden buffer: whoever made it says (it holds an edit nobody has looked at).
            bool reload = false;
            onHiddenChangedOnDisk.syncCallFirst(*this, tab.path, reload);
            if (!reload) {
                tab.stamp = now;
                tab.state = DiskState::Changed;
                return;
            }
        } else if (tab.editor->isDirty()) {
            const bool reload = changedOnDiskHandler_ && changedOnDiskHandler_(tab.path);
            if (!reload) {
                tab.stamp = now;
                tab.state = DiskState::Changed;
                return;
            }
        }
        const bool loaded = tab.editor->load(tab.path.c_str(), tab.path.size());
        tab.stamp = now;
        tab.state = loaded ? DiskState::InSync : DiskState::Changed;
    }

    NativeEditor* DocumentTabs::open(const std::wstring& path, DocumentType type)
    {
        return openTab(path, type, true);
    }

    NativeEditor* DocumentTabs::openInBackground(const std::wstring& path, DocumentType type)
    {
        return openTab(path, type, false);
    }

    std::optional<std::size_t> DocumentTabs::find(const std::wstring& path) const
    {
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            if (samePath(tabs_[i].path, path)) {
                return i;
            }
        }
        return std::nullopt;
    }

    NativeEditor* DocumentTabs::openTab(const std::wstring& path, DocumentType type, bool select)
    {
        if (path.empty()) {
            return nullptr;
        }
        if (const std::optional<std::size_t> open = find(path)) {
            if (select) {
                tabControl_->selectTab(*open);
            }
            return tabs_[*open].editor.get();
        }
        if (const std::optional<std::size_t> hidden = findHidden(path)) {
            return showHidden(*hidden, select);
        }

        newui::RootView* root = rootView();
        std::unique_ptr<NativeEditor> editor = factory_(type, root != nullptr ? newui::win32::toHWND(root->windowHandle()) : nullptr);
        if (!editor) {
            return nullptr;
        }

        auto* page = new EditorPage();
        page->setTitle(titleFor(path, false));
        page->setIcons(iconsFor(path, type));
        page->attach(editor.get());
        NativeEditor* raw = editor.get();
        raw->setStateChangedHandler([this]() { refreshTitles(); });
        tabs_.push_back(Tab{ path, type, std::move(editor), page });
        tabControl_->addTab(titleFor(path, false), page);
        if (select) {
            tabControl_->selectTab(tabs_.size() - 1);
        }

        // Loaded once the tab is in place and laid out, so an editor that sizes itself from its window
        // sees its real size (a background tab is laid out when it is first shown).
        if (!raw->load(path.c_str(), path.size())) {
            close(*find(path));
            return nullptr;
        }
        Tab& added = tabs_[*find(path)];
        added.stamp = stampOf(path);
        watchTab(added);
        refreshTitles();
        if (select) {
            notifyActiveSource();
        }
        return raw;
    }

    NativeEditor* DocumentTabs::openHidden(const std::wstring& path, DocumentType type, std::uint64_t group, const std::string& label)
    {
        if (path.empty()) {
            return nullptr;
        }
        if (const std::optional<std::size_t> open = find(path)) {
            return tabs_[*open].editor.get();
        }
        if (const std::optional<std::size_t> hidden = findHidden(path)) {
            return hidden_[*hidden].editor.get();
        }
        // Text and its edits only: an editor (a window, highlighting, parsing) is made when the file is opened.
        std::unique_ptr<NativeEditor> editor = std::make_unique<HiddenBuffer>();
        NativeEditor* raw = editor.get();
        if (!raw->load(path.c_str(), path.size())) {
            return nullptr;
        }
        raw->setStateChangedHandler([this]() { refreshTitles(); });
        Tab tab{ path, type, std::move(editor), nullptr };
        tab.group = group;
        tab.label = label;
        tab.stamp = stampOf(path);
        hidden_.push_back(std::move(tab));
        watchTab(hidden_.back());
        onHiddenChanged(*this);
        return raw;
    }

    std::optional<std::size_t> DocumentTabs::findHidden(const std::wstring& path) const
    {
        for (std::size_t i = 0; i < hidden_.size(); ++i) {
            if (samePath(hidden_[i].path, path)) {
                return i;
            }
        }
        return std::nullopt;
    }

    NativeEditor* DocumentTabs::hiddenEditorAt(std::size_t index) const
    {
        return index < hidden_.size() ? hidden_[index].editor.get() : nullptr;
    }

    std::wstring DocumentTabs::hiddenPathAt(std::size_t index) const
    {
        return index < hidden_.size() ? hidden_[index].path : std::wstring();
    }

    std::uint64_t DocumentTabs::hiddenGroupAt(std::size_t index) const
    {
        return index < hidden_.size() ? hidden_[index].group : 0;
    }

    std::string DocumentTabs::hiddenLabelAt(std::size_t index) const
    {
        return index < hidden_.size() ? hidden_[index].label : std::string();
    }

    bool DocumentTabs::settleHidden(const std::function<bool()>& saveAll)
    {
        std::vector<std::string> labels;
        std::size_t count = 0;
        for (const Tab& tab : hidden_) {
            if (!tab.editor->isDirty()) {
                continue;
            }
            ++count;
            if (std::find(labels.begin(), labels.end(), tab.label) == labels.end()) {
                labels.push_back(tab.label);
            }
        }
        if (count == 0) {
            return true;
        }
        std::sort(labels.begin(), labels.end());
        std::string names;
        for (const std::string& label : labels) {
            names += (names.empty() ? "\"" : ", \"") + label + "\"";
        }
        const std::string question = names + " changed " + std::to_string(count) + (count == 1 ? " file" : " files") +
                                     " that aren't open, and they aren't saved.\n\nSave them?";
        SettleAnswer answer = SettleAnswer::Cancel;
        if (!onHiddenSettleAsked.syncCallFirst(*this, question, answer).handled() || answer == SettleAnswer::Cancel) {
            return false;
        }
        if (answer == SettleAnswer::Save && !saveAll()) {
            return false;
        }
        while (!hidden_.empty()) {
            closeHidden(hidden_.size() - 1);
        }
        return true;
    }

    bool DocumentTabs::closeHidden(std::size_t index)
    {
        if (index >= hidden_.size()) {
            return false;
        }
        unwatchTab(hidden_[index]);
        std::unique_ptr<NativeEditor> editor = std::move(hidden_[index].editor);
        hidden_.erase(hidden_.begin() + static_cast<std::ptrdiff_t>(index));
        editor.reset();
        onHiddenChanged(*this);
        return true;
    }

    NativeEditor* DocumentTabs::bufferFor(const std::wstring& path) const
    {
        if (const std::optional<std::size_t> open = find(path)) {
            return tabs_[*open].editor.get();
        }
        if (const std::optional<std::size_t> hidden = findHidden(path)) {
            return hidden_[*hidden].editor.get();
        }
        return nullptr;
    }

    NativeEditor* DocumentTabs::showHidden(std::size_t index, bool select)
    {
        // The real editor, loaded from the file, then given the buffer's edits (its undo steps).
        newui::RootView* root = rootView();
        std::unique_ptr<NativeEditor> editor = factory_(hidden_[index].type, root != nullptr ? newui::win32::toHWND(root->windowHandle()) : nullptr);
        if (!editor) {
            return nullptr;
        }
        Tab tab = std::move(hidden_[index]);
        hidden_.erase(hidden_.begin() + static_cast<std::ptrdiff_t>(index));
        const std::uint64_t group = tab.group;
        const std::string label = tab.label;
        std::unique_ptr<NativeEditor> buffer = std::move(tab.editor);
        auto* page = new EditorPage();
        page->attach(editor.get());
        NativeEditor* raw = editor.get();
        raw->setStateChangedHandler([this]() { refreshTitles(); });
        tab.editor = std::move(editor);
        tab.page = page;
        tab.group = 0;
        tab.label.clear();
        tabs_.push_back(std::move(tab));
        page->setIcons(iconsFor(tabs_.back().path, tabs_.back().type));
        tabControl_->addTab(titleFor(tabs_.back().path, false, tabs_.back().state), page);
        if (select) {
            tabControl_->selectTab(tabs_.size() - 1);
        }
        const std::wstring path = tabs_.back().path;
        auto* hidden = dynamic_cast<HiddenBuffer*>(buffer.get());
        if (!raw->load(path.c_str(), path.size()) || (hidden != nullptr && !hidden->replayInto(*raw))) {
            // The edit stays where it was: a hidden buffer again.
            const DiskStamp stamp = tabs_.back().stamp;
            const DiskState state = tabs_.back().state;
            const DocumentType type = tabs_.back().type;
            close(tabs_.size() - 1);
            Tab back{ path, type, std::move(buffer), nullptr };
            back.group = group;
            back.label = label;
            back.stamp = stamp;
            back.state = state;
            hidden_.push_back(std::move(back));
            watchTab(hidden_.back());
            refreshTitles();
            onHiddenChanged(*this);
            return nullptr;
        }
        if (hidden != nullptr) {
            hidden->handOver();   // its unsaved text is the editor's now
        }
        buffer.reset();
        refreshTitles();
        if (select) {
            notifyActiveSource();
        }
        onHiddenChanged(*this);
        return raw;
    }

    NativeEditor* DocumentTabs::openNew(const std::wstring& path, DocumentType type, const NewDocumentFill& fill, bool select)
    {
        if (path.empty()) {
            return nullptr;
        }
        for (const Tab& tab : tabs_) {
            if (samePath(tab.path, path)) {
                return nullptr;   // the caller picks a name no tab has
            }
        }
        newui::RootView* root = rootView();
        std::unique_ptr<NativeEditor> editor = factory_(type, root != nullptr ? newui::win32::toHWND(root->windowHandle()) : nullptr);
        if (!editor) {
            return nullptr;
        }
        auto* page = new EditorPage();
        page->setTitle(titleFor(path, true));
        page->setIcons(iconsFor(path, type));
        page->attach(editor.get());
        NativeEditor* raw = editor.get();
        raw->setStateChangedHandler([this]() { refreshTitles(); });
        tabs_.push_back(Tab{ path, type, std::move(editor), page });
        tabControl_->addTab(titleFor(path, true), page);
        if (select) {
            tabControl_->selectTab(tabs_.size() - 1);
        }
        if (!fill(*raw)) {
            close(tabs_.size() - 1);
            return nullptr;
        }
        tabs_.back().stamp = stampOf(path);   // nothing there yet: the first save makes it
        watchTab(tabs_.back());
        refreshTitles();
        if (select) {
            notifyActiveSource();
        }
        return raw;
    }

    NativeEditor* DocumentTabs::openAt(const std::wstring& path, DocumentType type, std::size_t line, std::size_t column)
    {
        NativeEditor* editor = open(path, type);
        if (editor == nullptr) {
            return nullptr;
        }
        const std::wstring position = std::to_wstring(line) + L":" + std::to_wstring(column > 0 ? column : 1);
        EditorCommandArgs args{};
        args.text1 = position.c_str();
        args.text1Length = position.size();
        editor->execCommand(EditorCommand::GotoLine, 0, &args);
        return editor;
    }

    NativeEditor* DocumentTabs::activeEditor() const
    {
        return editorAt(tabControl_->selectedIndex());
    }

    NativeEditor* DocumentTabs::editorAt(std::size_t index) const
    {
        return index < tabs_.size() ? tabs_[index].editor.get() : nullptr;
    }

    std::wstring DocumentTabs::pathAt(std::size_t index) const
    {
        return index < tabs_.size() ? tabs_[index].path : std::wstring();
    }

    std::optional<DocumentType> DocumentTabs::activeType() const
    {
        const std::size_t index = tabControl_->selectedIndex();
        if (index >= tabs_.size()) {
            return std::nullopt;
        }
        return tabs_[index].type;
    }

    const std::wstring& DocumentTabs::activePath() const
    {
        static const std::wstring none;
        const std::size_t index = tabControl_->selectedIndex();
        return index < tabs_.size() ? tabs_[index].path : none;
    }

    bool DocumentTabs::close(std::size_t index)
    {
        if (index >= tabs_.size()) {
            return false;
        }
        unwatchTab(tabs_[index]);
        std::unique_ptr<NativeEditor> editor = std::move(tabs_[index].editor);
        tabs_.erase(tabs_.begin() + static_cast<std::ptrdiff_t>(index));
        newui::SubView* page = tabControl_->removeTab(index);

        editor.reset();   // destroys the editor's window first - the page is only a placeholder for it
        if (page != nullptr) {
            page->destroy();
            delete page;
        }
        syncWindows();
        notifyActiveSource();
        onStateChanged(*this);
        return true;
    }

    bool DocumentTabs::closeActive()
    {
        return close(tabControl_->selectedIndex());
    }

    void DocumentTabs::closeAll()
    {
        while (!tabs_.empty()) {
            close(tabs_.size() - 1);
        }
        while (!hidden_.empty()) {
            closeHidden(hidden_.size() - 1);
        }
    }

    void DocumentTabs::automationItems(std::vector<newui::AutomationItem>& out) const
    {
        const std::size_t shown = tabControl_ != nullptr ? tabControl_->selectedIndex() : tabs_.size();
        for (std::size_t i = 0; i < tabs_.size(); ++i) {
            newui::AutomationItem item;
            item.kind = "tab";
            item.text = tabs_[i].page != nullptr ? tabs_[i].page->title() : std::string();
            item.detail = newui::wideToUtf8(tabs_[i].path);
            for (const std::string& icon : tabs_[i].page != nullptr ? tabs_[i].page->icons() : std::vector<std::string>()) {
                item.parent += (item.parent.empty() ? "" : " ") + std::filesystem::u8path(icon).stem().u8string();
            }
            item.selected = i == shown;
            // Where its button is, in this view's coordinates (a driver clicks it).
            if (newui::SubView* button = tabControl_ != nullptr ? tabControl_->tabButton(i) : nullptr) {
                const newui::Point origin = localToScreen(newui::Point(0.0f, 0.0f));
                const newui::Point at = button->localToScreen(newui::Point(0.0f, 0.0f));
                const newui::Rect b = button->getClientBounds();
                item.bounds = newui::Rect(at.x - origin.x, at.y - origin.y, b.width(), b.height());
            }
            out.push_back(std::move(item));
        }
    }

    std::vector<std::string> DocumentTabs::iconsFor(const std::wstring& path, DocumentType type) const
    {
        const bool dark = newui::UIColorManager::isDarkMode();
        std::string file = newui::wideToUtf8(path);
        std::vector<std::string> icons;
        if (type == DocumentType::History) {
            return icons;   // not a file
        }
        if (type == DocumentType::Diff || type == DocumentType::Merge) {
            file = file.substr(0, file.rfind(" ("));   // "a.cpp (staged changes)": the file it is of
        } else if (const std::string state = fileStates_ != nullptr ? fileStates_->iconFor(file, dark) : std::string(); !state.empty()) {
            icons.push_back(state);
        }
        ExplorerNode node;
        node.kind = ExplorerNode::Kind::File;
        node.text = std::filesystem::u8path(file).filename().u8string();
        icons.push_back(explorerIconPath(explorerIconFor(node), dark));
        return icons;
    }

    void DocumentTabs::setTitleNotes(const std::map<std::wstring, std::string>& notes)
    {
        std::map<std::string, std::string> byKey;
        for (const auto& [path, note] : notes) {
            byKey[ExplorerFileStates::keyOf(wideToUtf8(path))] = note;
        }
        if (byKey != titleNotes_) {
            titleNotes_ = std::move(byKey);
            refreshTitles();
        }
    }

    void DocumentTabs::setFileStates(std::shared_ptr<const ExplorerFileStates> states)
    {
        fileStates_ = std::move(states);
        refreshIcons();
    }

    void DocumentTabs::refreshIcons()
    {
        for (Tab& tab : tabs_) {
            tab.page->setIcons(iconsFor(tab.path, tab.type));
        }
    }

    void DocumentTabs::refreshTitles()
    {
        for (Tab& tab : tabs_) {
            // A Save As inside the editor moves the document to a new file; the tab follows it.
            const std::wstring current = tab.editor != nullptr ? tab.editor->currentPath() : std::wstring();
            if (!current.empty() && !samePath(current, tab.path)) {
                unwatchTab(tab);
                tab.path = current;
                tab.stamp = stampOf(tab.path);
                tab.state = DiskState::InSync;
                watchTab(tab);
            }
            const bool dirty = tab.editor != nullptr && tab.editor->isDirty();
            if (tab.wasDirty && !dirty) {   // saved (or reloaded): the file is now what the editor holds
                tab.stamp = stampOf(tab.path);
                tab.state = DiskState::InSync;
            }
            tab.wasDirty = dirty;
            const auto note = titleNotes_.empty() ? titleNotes_.end() : titleNotes_.find(ExplorerFileStates::keyOf(wideToUtf8(tab.path)));
            tab.page->setTitle(titleFor(tab.path, dirty, tab.state) + (note != titleNotes_.end() ? " (" + note->second + ")" : ""));
            tab.page->setIcons(iconsFor(tab.path, tab.type));
        }
        bool hiddenChanged = false;
        for (Tab& tab : hidden_) {
            const bool dirty = tab.editor != nullptr && tab.editor->isDirty();
            if (tab.wasDirty && !dirty) {
                tab.stamp = stampOf(tab.path);
                tab.state = DiskState::InSync;
            }
            hiddenChanged = hiddenChanged || tab.wasDirty != dirty;
            tab.wasDirty = dirty;
        }
        if (hiddenChanged) {
            onHiddenChanged(*this);
        }
        onStateChanged(*this);
    }

    newui::SyncReturn DocumentTabs::handleTabChanged(newui::TabControl&, std::size_t)
    {
        syncWindows();
        notifyActiveSource();
        onStateChanged(*this);
        return newui::SyncReturn::Handled;
    }

    void DocumentTabs::notifyActiveSource()
    {
        if (!activeSourceHandler_ || tabs_.empty()) return;
        const std::optional<DocumentType> type = activeType();
        if (type.has_value() && *type == DocumentType::CppSource) activeSourceHandler_(activePath());
    }

    void DocumentTabs::syncWindows()
    {
        for (Tab& tab : tabs_) {
            tab.page->syncWindow();
        }
    }
}
