#include "CppEditor.h"

#include <functional>
#include <algorithm>
#include <filesystem>
#include "CppDiagnostics.h"
#include "CppHighlight.h"

#include <lex/bob_language.h>
#include <lex/python_language.h>
#include <lex/cmake_language.h>
#include <lex/cpp_language.h>
#include "TextEncoding.h"
#include "Logging.h"

#include "EditorNotice.h"

#include <cpptools/compileflags.h>
#include <cpptools/parser.h>
#include <cpptools/projectindex.h>
#include "WorkspaceInfo.h"
#include <cpptools/symbol.h>
#include <cpptools/log.h>

#include <newui/fontmanager.h>
#include <newui/keyboard_constants.h>
#include <newui/uiinputmanager.h>
#include <newui/layout.h>
#include <newui/menus.h>
#include <newui/mouse_constants.h>
#include <newui/runloop.h>
#include <newui/rootview.h>
#include <newui/texthistory.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>

#include <cmath>
#include <cwctype>
#include <vector>

namespace CodeToolsVsix
{
    namespace
    {
        // filePath is never assumed to be null-terminated (see NativeEditor.h) - reads
        // exactly filePathLength wchar_t characters and builds an internally-owned, properly
        // null-terminated std::wstring from them, so every downstream Win32 call (CreateFileW,
        // etc.) gets a safe buffer regardless of what the caller actually passed.
        std::wstring copyPath(const wchar_t* filePath, std::size_t filePathLength)
        {
            if (!filePath || filePathLength == 0)
            {
                return std::wstring();
            }

            return std::wstring(filePath, filePathLength);
        }

        bool readFileUtf8(const std::wstring& path, std::string& outUtf8)
        {
            HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                return false;
            }

            LARGE_INTEGER size{};
            if (!GetFileSizeEx(file, &size) || size.QuadPart < 0)
            {
                CloseHandle(file);
                return false;
            }

            outUtf8.assign(static_cast<std::size_t>(size.QuadPart), '\0');

            bool ok = true;
            if (!outUtf8.empty())
            {
                DWORD bytesRead = 0;
                ok = ReadFile(file, outUtf8.data(), static_cast<DWORD>(outUtf8.size()), &bytesRead, nullptr) != FALSE
                     && bytesRead == outUtf8.size();
            }

            CloseHandle(file);
            return ok;
        }

        bool writeFileUtf8(const std::wstring& path, const std::string& utf8)
        {
            HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                       CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
            {
                return false;
            }

            bool ok = true;
            if (!utf8.empty())
            {
                DWORD bytesWritten = 0;
                ok = WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &bytesWritten, nullptr) != FALSE
                     && bytesWritten == utf8.size();
            }

            CloseHandle(file);
            return ok;
        }

        const wchar_t* commandName(EditorCommand command)
        {
            switch (command)
            {
            case EditorCommand::Undo: return L"Undo";
            case EditorCommand::Redo: return L"Redo";
            case EditorCommand::Cut: return L"Cut";
            case EditorCommand::Copy: return L"Copy";
            case EditorCommand::Paste: return L"Paste";
            case EditorCommand::Find: return L"Find";
            case EditorCommand::Replace: return L"Replace";
            case EditorCommand::GotoLine: return L"GotoLine";
            case EditorCommand::HighlightLines: return L"HighlightLines";
            case EditorCommand::HighlightSpan: return L"HighlightSpan";
            case EditorCommand::SetGutterMarks: return L"SetGutterMarks";
            default: return L"Unknown";
            }
        }

        // Every place in text a rename of the symbol at offset (a UTF-16 index, like every offset in
        // this DLL's own text APIs) would touch: reparses document with text's current content right
        // now (a rename is a deliberate, occasional click, not typed on every keystroke like the
        // squiggle overlay is) and asks cpptools for the declaration plus every reference to it that
        // is itself in this file, then maps those UTF-8 byte ranges back to UTF-16 ones.
        std::vector<RenameRange> renameOccurrencesAt(const std::wstring& text, std::size_t offset,
            const std::shared_ptr<CppDocument>& document)
        {
            std::vector<RenameRange> result;
            try
            {
                const std::string utf8 = wideToUtf8(text);
                const std::size_t byteOffset = utf8LengthOf(text, offset);
                const cpptools::CompileFlags flags = document->flags();
                document->session().update(document->path(), utf8, flags.args);
                const std::vector<cpptools::Occurrence> occurrences = document->session().findOccurrences(byteOffset);
                if (occurrences.empty())
                {
                    return result;
                }

                std::vector<std::size_t> byteOffsets;
                byteOffsets.reserve(occurrences.size() * 2);
                for (const cpptools::Occurrence& occurrence : occurrences)
                {
                    byteOffsets.push_back(occurrence.offset);
                    byteOffsets.push_back(occurrence.offset + occurrence.length);
                }
                const std::vector<std::size_t> wideOffsets = utf16OffsetsOf(text, byteOffsets);
                result.reserve(occurrences.size());
                for (std::size_t i = 0; i < occurrences.size(); ++i)
                {
                    const std::size_t start = wideOffsets[2 * i];
                    const std::size_t end = wideOffsets[2 * i + 1];
                    if (end > start)
                    {
                        result.push_back(RenameRange{ start, end - start });
                    }
                }
            }
            catch (...)
            {
                // A failed reparse: nothing to rename this time.
            }
            return result;
        }

        // Every other real reference to the symbol at offset (a UTF-16 index), semantic via
        // cpptools::Session::findOccurrences - only real references, never a lookalike-named
        // symbol. Deliberately does NOT reparse (unlike renameOccurrencesAt above): it reads the
        // session's current translation unit, kept fresh by the diagnostics overlay pass, so a
        // highlight can briefly lag a very recent edit. Runs on a worker per caret move (see
        // HighlightController::requestOccurrenceRanges). Empty when offset isn't on a renamable
        // symbol, or nothing has been parsed yet.
        std::vector<newui::text::TextStyleRange> symbolOccurrencesAt(const std::wstring& text, std::size_t offset,
            const std::shared_ptr<CppDocument>& document)
        {
            std::vector<newui::text::TextStyleRange> result;
            try
            {
                const std::vector<cpptools::Occurrence> occurrences =
                    document->session().findOccurrences(utf8LengthOf(text, offset));
                if (occurrences.empty())
                {
                    return result;
                }

                std::vector<std::size_t> byteOffsets;
                byteOffsets.reserve(occurrences.size() * 2);
                for (const cpptools::Occurrence& occurrence : occurrences)
                {
                    byteOffsets.push_back(occurrence.offset);
                    byteOffsets.push_back(occurrence.offset + occurrence.length);
                }
                const std::vector<std::size_t> wideOffsets = utf16OffsetsOf(text, byteOffsets);
                result.reserve(occurrences.size());
                for (std::size_t i = 0; i < occurrences.size(); ++i)
                {
                    const std::size_t start = wideOffsets[2 * i];
                    const std::size_t end = wideOffsets[2 * i + 1];
                    if (end > start)
                    {
                        result.push_back({ start, end - start, kOccurrenceStyleName });
                    }
                }
            }
            catch (...)
            {
                // Nothing to highlight this time.
            }
            return result;
        }

        // Registers this DLL's log() as cpptools's log sink (see cpptools/log.h) - once, on first
        // use. A C++11 function-local static's initialization is itself thread-safe/exactly-once,
        // so no separate guard/mutex is needed.
        void registerCppToolsLogSink()
        {
            static bool registered = []() {
                cpptools::setLogSink([](cpptools::Severity severity, const std::string& message) {
                    CodeToolsVsix::log(severity, message);
                });
                return true;
            }();
            (void)registered;
        }

    }

    namespace {
        // Takes the problems out of a layer's ranges; whether there were any.
        bool dropProblems(std::vector<newui::text::TextStyleRange>& ranges)
        {
            const std::size_t before = ranges.size();
            ranges.erase(std::remove_if(ranges.begin(), ranges.end(), [](const newui::text::TextStyleRange& range) {
                return range.style == kProblemStyleName || range.style == kWarningStyleName || range.style == kQuietProblemStyleName ||
                       range.style == kQuietWarningStyleName;
            }), ranges.end());
            return ranges.size() != before;
        }
    }

    CppEditor::CppEditor(newui::RootView* rootView, newui::SubView* contentHost)
    {
        rootViewOwned_ = true;

        if (!setupUI(rootView, contentHost))
        {
            return;
        }

        setRootView(std::unique_ptr<newui::RootView>(rootView));
    }

    CppEditor::CppEditor(HWND hwndParent, int x, int y, int width, int height)
    {
        logToDebugOut(L"CppEditorControl");

        auto root = std::make_unique<newui::RootView>(
            hwndParent, NativeEditManager::moduleHandle(),
            newui::Rect(static_cast<float>(x), static_cast<float>(y), static_cast<float>(width), static_cast<float>(height)),
            "cppEditorRoot");


        if ( !setupUI(root.get()) )
        {
            return ;
        }

        setRootView(std::move(root));

        

        logToDebugOut(L"CppEditorControl completed");
    }

    bool CppEditor::setupUI(newui::RootView* root, newui::SubView* contentHost)
    {
        // So cpptools log messages (parse errors, ...) reach this DLL's log() from the first parse on.
        registerCppToolsLogSink();

        root->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::WindowBackground));

        // contentHost: nullptr (the default - every pre-existing caller) means root itself gets
        // both the layout and the two TextControls below, unchanged from before this parameter
        // existed. A caller that already built other chrome directly onto root (e.g.
        // testharness's own directory tree pane, added as a sibling of contentHost under root's
        // own top-level layout) passes that pane instead, so this editor's own layout/content
        // only ever touches its own subtree, never displacing that other chrome.
        newui::View* host = contentHost != nullptr ? static_cast<newui::View*>(contentHost) : static_cast<newui::View*>(root);
        host_ = host;

        auto rootLayout = std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical);
        rootLayout->setSpacing(0.0f);
        rootLayout->setPadding(0.0f);
        host->setLayout(std::move(rootLayout));

        // A bob file's breadcrumb, above the text (hidden for other files; see breadcrumb()).
        auto* breadcrumb = new newui::Label();
        breadcrumb->setName("cppEditorBreadcrumb");
        breadcrumb->setVisible(false);
        breadcrumb->setDesiredSize(newui::Size(0.0f, kBreadcrumbHeight));
        breadcrumb->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(0.0f));
        breadcrumb->setTextAlignment(newui::TextAlignment::Left);
        breadcrumb->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::TitleBackground));
        breadcrumb->setTextColor(newui::UIColorManager::colorFor(newui::UIColorRole::ControlText).toBLRgba32());
        host->addChild(breadcrumb);
        breadcrumb_ = breadcrumb;
        breadcrumbConnection_ = breadcrumb->onMouseUp.add(this, &CppEditor::handleBreadcrumbClicked);

        notice_ = new EditorNotice();
        host->addChild(notice_);
        noticeConnection_ = notice_->onAction.add([this](EditorNotice&) {
            if (!languageNotice_.empty()) {
                onNoticeAction.syncCall(*this);
            } else {
                // Not inside the button's own event: the notice goes.
                newui::RunLoop::current().post(this, [this]() { analyzeAnyway(); });
            }
            return newui::SyncReturn::Handled;
        });

        // The source is hosted by a ScrollView, which scrolls it (a TextControl has no scrollbar of its own).
        auto* scrollView = new newui::ScrollView();
        scrollView->setName("cppEditorScroll");
        scrollView->vBar()->useFluentStyle(true);
        scrollView->hBar()->useFluentStyle(true);
        scrollView->setVisible(true);
        scrollView->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(3.0f));
        host->addChild(scrollView);

        // A TextFoldingControl: line numbers, folding, colors. Its model remembers edits for undo -
        // installed before anything subscribes to the model.
        auto* textControl = new newui::TextFoldingControl();
        textControl->setName("cppEditorText");
        textControl->setVisible(true);
        textControl->setModel(new newui::text::HistoryTextModel());
        textControl->setHighlightsCurrentLine(true);
        textControl->setWordWrap(Settings::instance().getBool(Settings::kWordWrap));   // off: one row per line, scrolling sideways
        scrollView->addChild(textControl);

        // The status row: before the progress bar and the Find overlays, which must stay the last
        // children (see TheOverlaysAreLayoutIgnoredChildrenPaintedOnTopOfThePanes).
        status_ = std::make_unique<EditorStatusBar>(*host, *textControl);
        if (!this->rootViewOwned_) {
            if (!root->initialize())
            {
                // Leave the base's RootView/textControl_ null - windowHandle()
                // reports failure the same way StandInEditControl::Create() used to (a null HWND),
                // and load/save/execCommand all already guard on textControl_ being null before
                // touching it.
                logToDebugOut(L"!root->initialize()");
                return false;
            }
        }
        

        textControl->model().onChanged.add([this](newui::Model&) {
            ++editVersion_;
            // Before the highlighter hears of the change. Only ever less: undoing past the limit doesn't flip it back.
            if (const Analysis allowed = analysisFor(textControl_ != nullptr ? textControl_->model().length() : 0); allowed > analysis_) {
                setAnalysis(allowed);
            }
            hideHover();   // what it said may no longer hold
            clearLink();
            markDirty();
            scheduleCompletionRefresh();
            userTyped();
            return newui::SyncReturn::Handled;
            });
        textControl->model().onHistoryChanged.add([this](auto&&...) {
            historyChanged();
            return newui::SyncReturn::Ignored;
        });
        textControl->controller().onEditStateChanged.add([this](newui::TextController&) {
            caretMoved();
            return newui::SyncReturn::Ignored;
        });

        
        scrollView_ = scrollView;
        textControl_ = textControl;
        // First, so an open list takes Enter, Tab and the arrows before the editor's own typing keys.
        completion_ = textControl->createOwned<CompletionController>(*textControl);
        problemTooltip_ = textControl->createOwned<HoverTooltip>();
        mouseMoveConnection_ = textControl->onMouseMove.add(this, &CppEditor::handleMouseMove);
        typingKeyConnection_ = textControl->onKeyDownFirst.add(this, &CppEditor::handleTypingKey);
        charTypedConnection_ = textControl->onCharTyped.add(this, &CppEditor::handleCharTyped);
        mouseLeftConnection_ = textControl->onMouseLeft.add(this, &CppEditor::handleMouseLeft);
        mouseDownConnection_ = textControl->onMouseDown.add(this, &CppEditor::handleMouseDown);
        mouseUpConnection_ = textControl->onMouseUp.add(this, &CppEditor::handleMouseUp);
        keyUpConnection_ = textControl->onKeyUp.add(this, &CppEditor::handleKeyUp);
        scrolledConnection_ = textControl->onScrollOffsetChanged.add(this, &CppEditor::handleScrolled);
        textControl->foldingController()->onMarginClicked.add([this](newui::TextFoldingController&, std::size_t line) {
            if (fixMarkShown(line))
            {
                onFixMarkClicked(*this, line);
                return newui::SyncReturn::Handled;
            }
            if (marginClicked_)
            {
                marginClicked_(line + 1);
            }
            return newui::SyncReturn::Handled;
        });

        // A thin, indeterminate progress bar across the very top of the editor - see its own
        // member comment (CppEditor.h). layoutIgnored, and added BEFORE Find/Replace's own
        // overlays below so those stay the last children (painted on top) if they and this ever
        // did coincide - see TheOverlaysAreLayoutIgnoredChildrenPaintedOnTopOfThePanes, which
        // asserts findBar/goToBar/minimap are exactly the last three children.
        auto* loadingProgress = new newui::Progress();
        loadingProgress->setName("cppEditorLoadingProgress");
        loadingProgress->setVisible(false);
        loadingProgress->setLayoutIgnored(true);
        host->addChild(loadingProgress);
        loadingProgress_ = loadingProgress;

        // Colors and folds follow the text, off the UI thread; a slower pass parses it with libclang
        // for syntax-error squiggles.
        highlight_ = std::make_unique<HighlightController>(*textControl, cppLexer());
        document_ = std::make_shared<CppDocument>();
        applyFileKind(FileKind::Cpp);
        highlight_->setProblemFilter([this](std::size_t layer, std::vector<newui::text::TextStyleRange>& ranges) {
            if (problemsHidden_ && dropProblems(ranges)) {
                holdProblems(layer, ranges);
                return true;
            }
            return holdProblems(layer, ranges);
        });
        highlight_->setOnOverlayApplied([this](HighlightOverlay& overlay) {
            if (auto* analysis = std::any_cast<CppAnalysis>(&overlay.extra); analysis != nullptr) {
                if (find_ != nullptr) {
                    find_->setFunctionRanges(analysis->functions);
                }
                cppProblems_ = problemsHidden_ ? std::vector<CppProblem>() : std::move(analysis->problems);
                onCppProblems(*this);
            }
            stopLoadingAnimation();
            if (status_ != nullptr) {
                status_->refresh();   // the squiggles - and so the problems - may have changed
            }
            publishUnsavedText();
        });
        highlight_->setOnApplied([this](HighlightResult&) {
            refreshOutline();
            if (fileKind_ == FileKind::Bob) {
                publishUnsavedText();   // no libclang pass follows for bob
            }
            if (status_ != nullptr) {
                status_->refresh();   // the colors pass republishes the overlay's squiggles, moved along
            }
        });
        applySettings();
        settingsConnection_ = Settings::instance().onChanged.add(this, &CppEditor::handleSettingChanged);
        themeConnection_ = ThemeEvents::instance().onChanged.add(this, &CppEditor::handleThemeChanged);

        // Find / Replace / Go to line: overlays added to the same host as the two panes.
        find_ = std::make_unique<FindReplaceController>(*host, *textControl, highlight_.get());
        find_->setRenameProvider([this, document = document_](const std::wstring& text, std::size_t offset) {
            return analyzes() ? renameOccurrencesAt(text, offset, document) : std::vector<RenameRange>();
        });
        find_->setRenameChecker([document = document_](const std::wstring& text, std::size_t offset, const std::wstring& newName) {
            return document->session().renameConflict(wideToUtf8(text.substr(0, offset)).size(), wideToUtf8(newName));
        });
        find_->setLocalSymbolTest([document = document_](const std::wstring& text, std::size_t offset) {
            return document->session().isLocalAt(wideToUtf8(text.substr(0, offset)).size());
        });
        keyConnection_ = root->onKeyDown.add(this, &CppEditor::handleKeyDown);

        // The status row's arrows move the caret the way Go to line does; its problem ticks go on the
        // minimap.
        status_->setGoTo([this](std::size_t line, std::size_t column) {
            if (find_ != nullptr) {
                find_->goToLine(std::to_wstring(line) + L":" + std::to_wstring(column));
            }
        });
        status_->setMarksSink([this](std::vector<MinimapStrip::Mark> marks) {
            problemTicks_ = std::move(marks);
            showTicks();
        });
        status_->refresh();

        // Highlights every other real reference to whatever symbol the caret is on (semantic, via
        // libclang - not just same-spelled text) - see symbolOccurrencesAt()'s own comment above.
        caretConnection_ = textControl->caret().onPositionChanged.add(this, &CppEditor::handleCaretMoved);

        return true;
    }

    newui::SyncReturn CppEditor::handleThemeChanged(ThemeEvents&)
    {
        if (newui::RootView* root = getRootView()) {
            root->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::WindowBackground));
        }
        if (status_ != nullptr) status_->applyTheme();
        if (breadcrumb_ != nullptr) {
            breadcrumb_->style().setBackgroundColor(newui::UIColorManager::colorFor(newui::UIColorRole::TitleBackground));
            breadcrumb_->setTextColor(newui::UIColorManager::colorFor(newui::UIColorRole::ControlText).toBLRgba32());
        }
        if (find_ != nullptr) find_->applyTheme();
        applyAppearance();   // restyles the highlight too
        if (host_ != nullptr) host_->redraw();
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn CppEditor::handleSettingChanged(Settings&, std::string key)
    {
        if (key.rfind(EditorAppearance::kKeyPrefix, 0) == 0 && !appearancePending_) {
            appearancePending_ = true;
            newui::RunLoop::current().post(this, [this]() { applyAppearance(); });
        }
        if (key.rfind("CodeTools.editor.", 0) == 0) {
            applySettings();
        }
        if (key == Settings::kSemanticHighlighting.key && highlight_ != nullptr) {
            highlight_->clearMeanings();
        }
        if ((key == Settings::kInactiveNotes.key || key == Settings::kSemanticHighlighting.key) && highlight_ != nullptr) {
            highlight_->rerunOverlay();
        }
        return newui::SyncReturn::Ignored;
    }

    CppEditor::FileKind CppEditor::fileKindFor(const std::wstring& path)
    {
        const std::size_t slash = path.find_last_of(L"\\/");
        std::wstring name = path.substr(slash == std::wstring::npos ? 0 : slash + 1);
        for (wchar_t& c : name) {
            if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        }
        auto endsWith = [&name](const std::wstring& suffix) {
            return name.size() >= suffix.size() && name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0;
        };
        if (name == L"cmakelists.txt" || endsWith(L".cmake")) {
            return FileKind::CMake;
        }
        if (endsWith(L".bob") || endsWith(L".bobi")) {
            return FileKind::Bob;
        }
        if (endsWith(L".py") || endsWith(L".pyw")) {
            return FileKind::Python;
        }
        for (const wchar_t* ext : { L".c", L".cc", L".cpp", L".cxx", L".c++", L".h", L".hh", L".hpp", L".hxx", L".h++",
                                    L".inl", L".ipp", L".tpp", L".ixx", L".cppm" }) {
            if (endsWith(ext)) {
                return FileKind::Cpp;
            }
        }
        return FileKind::Plain;
    }

    std::wstring CppEditor::lineCommentFor(FileKind kind)
    {
        switch (kind) {
            case FileKind::Cpp: return L"//";
            case FileKind::CMake:
            case FileKind::Bob:
            case FileKind::Python: return L"#";
            case FileKind::Plain: break;
        }
        return std::wstring();
    }

    void CppEditor::applyFileKind(FileKind kind)
    {
        fileKind_ = kind;
        const bool outlined = kind == FileKind::Bob && analysis_ != Analysis::None;
        if (breadcrumb_ != nullptr && breadcrumb_->isVisible() != outlined) {
            breadcrumb_->setVisible(outlined);
            if (host_ != nullptr) {
                host_->updateLayout();
            }
        }
        if (!outlined) {
            outline_.clear();
        }
        if (find_ != nullptr) {
            find_->setFunctionRanges({});   // the next C++ parse brings this file's own
        }
        if (highlight_ == nullptr) {
            return;
        }
        switch (kind) {
            case FileKind::Cpp:
                highlight_->setLexer(cppLexer());
                highlight_->clearMeanings();
                highlight_->setStagedOverlayAnalyzer([document = document_](const std::wstring& text, const OverlayAsk& ask) {
                    return analyzeCppDiagnostics(text, document, {}, ask);
                });
                break;
            case FileKind::CMake:
                highlight_->setLexer(cmakeLexer());
                highlight_->clearOverlayAnalyzer();
                break;
            case FileKind::Bob:
                highlight_->setLexer(bobLexer());
                highlight_->clearOverlayAnalyzer();
                break;
            case FileKind::Python:
                highlight_->setLexer(pythonLexer());
                highlight_->clearOverlayAnalyzer();
                break;
            case FileKind::Plain:
                highlight_->setAnalyzer(&analyzePlainText);
                highlight_->clearOverlayAnalyzer();
                break;
        }
        if (analysis_ != Analysis::Full) {
            highlight_->clearOverlayAnalyzer();
        }
        if (!cppProblems_.empty()) {
            cppProblems_.clear();   // another file's, or no longer looked for
            onCppProblems(*this);
        }
        if (analysis_ == Analysis::None) {
            highlight_->clearAnalyzer();
        }
        applyAppearance();
    }

    CppEditor::Analysis CppEditor::analysisFor(std::size_t length) const
    {
        const auto over = [length](const Settings::Def& limit) {
            const int megabytes = Settings::instance().getInt(limit, 0, Settings::kMaxLargeFileMb);
            return megabytes != 0 && length > static_cast<std::size_t>(megabytes) * kMegabyte;
        };
        if (analyzeAnyway_) {
            return Analysis::Full;
        }
        return over(Settings::kLargeFileColorsMb) ? Analysis::None : over(Settings::kLargeFileAnalysisMb) ? Analysis::ColorsOnly : Analysis::Full;
    }

    void CppEditor::setAnalysis(Analysis analysis)
    {
        if (analysis == analysis_) {
            return;
        }
        analysis_ = analysis;
        applyFileKind(fileKind_);
        if (!analyzes()) {
            CompletionUnits::instance().drop(document_.get());
            stopLoadingAnimation();
            if (highlight_ != nullptr) {
                highlight_->setOccurrenceRanges({});
            }
            publishUnsavedText();   // takes back what was
        } else if (fileKind_ == FileKind::Cpp) {
            startLoadingAnimation();
        }
        if (highlight_ != nullptr) {
            highlight_->rerun();
        }
        if (status_ != nullptr) {
            status_->refresh();
        }
        refreshNotice();
    }

    void CppEditor::analyzeAnyway()
    {
        analyzeAnyway_ = true;
        setAnalysis(Analysis::Full);
    }

    void CppEditor::analyzeAgain()
    {
        if (highlight_ != nullptr) {
            highlight_->rerunOverlay();
        }
    }

    std::string CppEditor::largeFileMessage() const
    {
        const bool analyzed = fileKind_ == FileKind::Cpp || fileKind_ == FileKind::Bob;   // by more than a lexer
        std::string off;
        if (analysis_ == Analysis::None && fileKind_ != FileKind::Plain) {
            off = fileKind_ == FileKind::Python ? "colors" : "colors, folding";
        }
        if (analysis_ != Analysis::Full && analyzed) {
            off += (off.empty() ? "" : ", ") + std::string("errors, completion and Go to Definition");
        }
        return off.empty() ? off : "Large file. Turned off to keep the editor fast: " + off + ".";
    }

    void CppEditor::setNotice(const std::string& message, const std::string& action)
    {
        languageNotice_ = message;
        languageNoticeAction_ = action;
        refreshNotice();
    }

    void CppEditor::addBar(newui::SubView* bar)
    {
        if (host_ == nullptr || scrollView_ == nullptr) {
            throw std::runtime_error("CppEditor::addBar: the editor has no views");
        }
        host_->addChild(bar);
        const auto& children = host_->childViews();
        host_->reorderChild(bar, static_cast<std::size_t>(std::find(children.begin(), children.end(), scrollView_) - children.begin()));
    }

    void CppEditor::setHostMarks(std::vector<newui::text::TextStyleRange> ranges, std::vector<MinimapStrip::Mark> ticks)
    {
        if (textControl_ == nullptr) {
            return;
        }
        if (!ranges.empty() || HighlightController::kHostLayer < textControl_->styleLayerCount()) {
            textControl_->setStyleLayer(HighlightController::kHostLayer, std::move(ranges));
        }
        hostTicks_ = std::move(ticks);
        showTicks();
    }

    void CppEditor::setHeatTicks(std::vector<MinimapStrip::Mark> ticks)
    {
        heatTicks_ = std::move(ticks);
        showTicks();
    }

    void CppEditor::showTicks()
    {
        if (find_ == nullptr) {
            return;
        }
        std::vector<MinimapStrip::Mark> all = heatTicks_;
        all.insert(all.end(), hostTicks_.begin(), hostTicks_.end());
        all.insert(all.end(), problemTicks_.begin(), problemTicks_.end());
        find_->setProblemMarks(std::move(all));
    }

    void CppEditor::setProblemsHidden(bool hidden)
    {
        if (hidden == problemsHidden_ || textControl_ == nullptr) {
            return;
        }
        problemsHidden_ = hidden;
        if (!hidden) {
            if (highlight_ != nullptr) {
                highlight_->rerun();
            }
            return;
        }
        heldProblems_.clear();
        for (const std::size_t layer : { HighlightController::kLexerLayer, HighlightController::kOverlayLayer }) {
            if (layer < textControl_->styleLayerCount()) {
                std::vector<newui::text::TextStyleRange> ranges = textControl_->styleLayer(layer);
                if (dropProblems(ranges)) {
                    textControl_->setStyleLayer(layer, std::move(ranges));
                }
            }
        }
        if (!cppProblems_.empty()) {
            cppProblems_.clear();
            onCppProblems(*this);
        }
        if (status_ != nullptr) {
            status_->refresh();
        }
    }

    void CppEditor::refreshNotice()
    {
        if (notice_ == nullptr) {
            return;
        }
        const std::string large = largeFileMessage();
        if (!languageNotice_.empty()) {
            notice_->show(languageNotice_, languageNoticeAction_);
        } else if (!large.empty()) {
            notice_->show(large, "Turn on");
        } else {
            notice_->hide();
        }
    }

    const char* CppEditor::appearanceLanguage(FileKind kind)
    {
        switch (kind) {
            case FileKind::Cpp:
                return "cpp";
            case FileKind::CMake:
                return "cmake";
            case FileKind::Bob:
                return "bob";
            case FileKind::Python:
                return EditorAppearance::kAll;   // no entry of its own in Fonts and Colors yet
            default:
                return "text";
        }
    }

    void CppEditor::applyAppearance()
    {
        appearancePending_ = false;
        if (textControl_ == nullptr) {
            return;
        }
        const std::string language = appearanceLanguage(fileKind_);
        applyEditorLook(*textControl_, EditorAppearance::fromSettings(Settings::instance()).resolved(language, newui::UIColorManager::isDarkMode()));
        if (highlight_ != nullptr) {
            highlight_->setLanguage(language);
            highlight_->refreshTheme();
        }
    }

    void CppEditor::applySettings()
    {
        const Settings& settings = Settings::instance();
        if (textControl_ != nullptr) {
            textControl_->setWordWrap(settings.getBool(Settings::kWordWrap));
            setAnalysis(analysisFor(textControl_->model().length()));
        }
        if (highlight_ != nullptr) {
            highlight_->setFadeInactive(settings.getBool(Settings::kFadeInactive));
            highlight_->setFadeStrength(settings.getInt(Settings::kFadeStrength, 0, 100));
            highlight_->setDelay(std::chrono::milliseconds(settings.getInt(Settings::kHighlightDelayMs, 0, 5000)));
            highlight_->setOverlayDelay(std::chrono::milliseconds(settings.getInt(Settings::kDiagnosticsDelayMs, 0, 10000)));
        }
    }

    void CppEditor::startLoadingAnimation()
    {
        if (loadingProgress_ == nullptr || host_ == nullptr)
        {
            return;
        }
        stopLoadingAnimation();   // in case a previous load() is still animating

        loadingProgress_->setBounds(newui::Rect(0.0f, 0.0f, host_->bounds().size().width, 4.0f));
        loadingProgress_->setValue(0.0f);
        loadingProgress_->setVisible(true);
        loadingProgressPhase_ = 0.0f;

        newui::RunLoop& loop = newui::RunLoop::current();
        if (!loop)
        {
            return;   // a test/no-message-pump environment: stays at 0, no animation to drive it
        }
        loadingProgress_->style().markDirty();
        loadingProgressTimer_ = loop.postDelayed(std::chrono::milliseconds(30), [this]() {
            // There's no real percent-complete to report - an opaque libclang parse gives no
            // progress callback - so this sweeps back and forth (0 -> 1 -> 0 -> ...) instead of a
            // one-way fill, the same "at least show it's working" indeterminate convention a
            // marquee progress bar uses elsewhere. A sine wave rather than a linear bounce so it
            // eases at each end instead of sharply reversing direction.
            loadingProgressPhase_ += 0.04f;
            const float value = 0.5f + 0.5f * std::sin(loadingProgressPhase_);
            loadingProgress_->setValue(value);
            return false;   // keep going until stopLoadingAnimation() cancels this
        });
    }

    void CppEditor::stopLoadingAnimation()
    {
        if (loadingProgressTimer_ != newui::RunLoop::kInvalidTimerHandle)
        {
            newui::RunLoop& loop = newui::RunLoop::current();
            if (loop)
            {
                loop.cancelDelayed(loadingProgressTimer_);
            }
            loadingProgressTimer_ = newui::RunLoop::kInvalidTimerHandle;
        }
        if (loadingProgress_ != nullptr)
        {
            loadingProgress_->setVisible(false);
        }
    }

    CppEditor::~CppEditor()
    {
        Settings::instance().onChanged.remove(settingsConnection_);
        ThemeEvents::instance().onChanged.remove(themeConnection_);
        CompletionUnits::instance().drop(document_.get());   // no answer comes to this editor after it
        if (!registeredPath_.empty())
        {
            WorkspaceInfo::instance().setUnsavedText(cpptools::ProjectIndex::normalizePath(registeredPath_.generic_u8string()), nullptr);
            documentEditService().unregisterEditor(registeredPath_, this);
        }
        // The root can outlive this editor (a host that gives it its own window): stop listening.
        if (getRootView() != nullptr)
        {
            getRootView()->onKeyDown.remove(keyConnection_);
        }
        newui::RunLoop& postLoop = newui::RunLoop::current();
        if (postLoop)
        {
            postLoop.cancelPosts(this);   // a breadcrumb menu or jump not run yet
        }
        if (breadcrumb_ != nullptr)
        {
            breadcrumb_->onMouseUp.remove(breadcrumbConnection_);
        }
        if (notice_ != nullptr)
        {
            notice_->onAction.remove(noticeConnection_);
        }
        if (textControl_ != nullptr)
        {
            problemTooltip_->hide();   // the text control may stay
            textControl_->onKeyDownFirst.remove(typingKeyConnection_);
            textControl_->onCharTyped.remove(charTypedConnection_);
            textControl_->caret().onPositionChanged.remove(caretConnection_);
            textControl_->onMouseMove.remove(mouseMoveConnection_);
            textControl_->onMouseLeft.remove(mouseLeftConnection_);
            textControl_->onMouseDown.remove(mouseDownConnection_);
            textControl_->onMouseUp.remove(mouseUpConnection_);
            textControl_->onKeyUp.remove(keyUpConnection_);
            textControl_->onScrollOffsetChanged.remove(scrolledConnection_);
        }
        if (loadingProgressTimer_ != newui::RunLoop::kInvalidTimerHandle)
        {
            newui::RunLoop& loop = newui::RunLoop::current();
            if (loop)
            {
                loop.cancelDelayed(loadingProgressTimer_);
            }
        }
    }

    newui::SyncReturn CppEditor::handleCaretMoved(newui::text::Caret& /*sender*/)
    {
        if (status_ != nullptr)
        {
            status_->caretMoved();
        }
        refreshBreadcrumb();
        if (highlight_ == nullptr || textControl_ == nullptr || document_ == nullptr || !analyzes())
        {
            return newui::SyncReturn::Ignored;
        }

        // A double-click word-select (TextController::selectWordAt(), controls.cpp) leaves the
        // caret one past the selected word's own last character - outside the identifier's own
        // spelling range, which findOccurrences() requires the offset be inside. Resolve at the
        // selection's own start instead whenever one exists, so a double-clicked symbol still
        // highlights its other references (an ordinary, non-word selection's start is still a
        // reasonable point to ask about, so this isn't double-click-specific).
        const std::vector<newui::text::TextRange>& ranges = textControl_->selection().ranges();
        std::size_t offset;
        if (!ranges.empty())
        {
            offset = ranges.front().start();
        }
        else
        {
            const newui::text::TextPosition position = textControl_->caret().position();
            if (!position.isValid())
            {
                highlight_->setOccurrenceRanges({});
                return newui::SyncReturn::Ignored;
            }
            offset = position.offset();
        }
        highlight_->requestOccurrenceRanges([offset, document = document_](const std::wstring& text) {
            return symbolOccurrencesAt(text, offset, document);
        });
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn CppEditor::handleTypingKey(newui::TextControl& /*sender*/, std::uint32_t keyMask, std::uint32_t key)
    {
        hideHover();
        if (key == newui::vkCtrl)
        {
            const newui::RootView* root = textControl_ != nullptr ? textControl_->rootView() : nullptr;
            if (root != nullptr && root->hoveredSubView() == textControl_ && pointerIsOver())
            {
                followLink(textControl_->screenToLocal(newui::UIInputManager::instance().pointerScreenPosition()));
            }
            return newui::SyncReturn::Ignored;
        }
        clearLink();
        if (fileKind_ == FileKind::Plain || textControl_ == nullptr || textControl_->controller().hasExtraCursors()) {
            return newui::SyncReturn::Ignored;
        }
        const std::uint32_t modifiers = keyMask & (newui::kmShift | newui::kmCtrl | newui::kmAlt);
        const newui::text::TextCursor cursor = textControl_->controller().cursors().front();
        if (key == newui::vkForwardSlash && modifiers == newui::kmCtrl) {
            applyTyping(toggleLineComment(newui::toWideString(textControl_->model().text()), cursor.start(), cursor.end(), lineCommentFor(fileKind_)));
            return newui::SyncReturn::Handled;
        }
        if (key == newui::vkReturn && modifiers == 0) {
            applyTyping(newlineWithIndent(textControl_->model().snapshot(), cursor.start(), cursor.end()));
            return newui::SyncReturn::Handled;
        }
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn CppEditor::handleCharTyped(newui::TextControl& /*sender*/, char16_t ch)
    {
        if (ch != u'}' || fileKind_ == FileKind::Plain || textControl_ == nullptr || textControl_->controller().hasExtraCursors()) {
            return newui::SyncReturn::Ignored;
        }
        const std::size_t caret = textControl_->controller().cursors().front().caret;
        if (caret > 0 && onlyIndentBefore(textControl_->model().snapshot(), caret - 1)) {   // (matching its { reads the whole text)
            const lex::Language* language = fileKind_ == FileKind::Cpp ? &lex::cppLanguage()
                                          : fileKind_ == FileKind::CMake ? &lex::cmakeLanguage()
                                          : fileKind_ == FileKind::Python ? &lex::pythonLanguage() : &lex::bobLanguage();
            applyTyping(outdentClosingBrace(newui::toWideString(textControl_->model().text()), caret - 1, language));
        }
        return newui::SyncReturn::Ignored;
    }

    void CppEditor::applyTyping(const TypingEdit& edit)
    {
        if (!edit.changes || textControl_ == nullptr) {
            return;
        }
        newui::text::TextModel& model = textControl_->model();
        const std::size_t before = model.length();
        model.breakCoalescing();
        model.beginGroup();
        model.replace(newui::text::TextRange(edit.start, edit.length), newui::fromWide(edit.replacement));
        model.endGroup();
        model.breakCoalescing();
        if (model.length() + edit.length != before + edit.replacement.size()) {
            return;   // refused (read-only)
        }
        textControl_->controller().setCursors({ newui::text::TextCursor{ edit.anchor, edit.caret } });
    }

    void CppEditor::refreshOutline()
    {
        if (fileKind_ != FileKind::Bob || textControl_ == nullptr || analysis_ == Analysis::None) {
            return;
        }
        outlineFromServer_ = serverOutlineVersion_ == editVersion_;
        outline_ = outlineFromServer_ ? serverOutline_ : lex::bob::outline(newui::toWideString(textControl_->model().text()));
        refreshBreadcrumb();
    }

    void CppEditor::setServerOutline(std::uint64_t version, std::vector<lex::bob::OutlineItem> items)
    {
        if (version != editVersion_) {
            return;   // for text that has changed since
        }
        serverOutline_ = std::move(items);
        serverOutlineVersion_ = version;
        refreshOutline();
    }

    void CppEditor::setServerMeanings(std::uint64_t version, const std::vector<cpptools::SemanticToken>& tokens)
    {
        if (version != editVersion_ || highlight_ == nullptr || !Settings::instance().getBool(Settings::kSemanticHighlighting)) {
            return;
        }
        const std::wstring text = newui::toWideString(textControl_->model().text());
        highlight_->setMeanings(semanticColors(text, tokens, 0, text.size()));
    }

    void CppEditor::clearServerMeanings()
    {
        if (highlight_ != nullptr) {
            highlight_->clearMeanings();
        }
    }

    void CppEditor::refreshBreadcrumb()
    {
        if (breadcrumb_ == nullptr || fileKind_ != FileKind::Bob || textControl_ == nullptr) {
            return;
        }
        const std::size_t caret = textControl_->controller().cursors().front().caret;
        const std::size_t line = textControl_->model().storage().lineOfOffset(caret);
        std::wstring path;
        const std::vector<lex::bob::OutlineItem>* level = &outline_;
        while (level != nullptr) {
            const lex::bob::OutlineItem* hit = nullptr;
            for (const lex::bob::OutlineItem& item : *level) {
                if (item.line <= line && line <= item.endLine) {
                    hit = &item;
                }
            }
            if (hit == nullptr) {
                break;
            }
            path += (path.empty() ? L"" : L" > ") + hit->name;
            level = &hit->children;
        }
        if (path.empty() && !outline_.empty()) {
            path = outline_.front().name;
        }
        breadcrumb_->setText(wideToUtf8(L"  " + path));
    }

    newui::SyncReturn CppEditor::handleBreadcrumbClicked(newui::View& /*sender*/, const newui::Point& /*point*/, std::uint32_t /*buttons*/, std::uint32_t /*keys*/)
    {
        newui::RunLoop::current().post(this, [this]() { showOutlineMenu(); });   // after the click
        return newui::SyncReturn::Handled;
    }

    void CppEditor::showOutlineMenu()
    {
        const newui::RootView* root = getRootView();
        if (root == nullptr || breadcrumb_ == nullptr || outline_.empty()) {
            return;
        }
        auto* menu = breadcrumb_->createOwned<newui::MenuItem>();
        std::vector<std::pair<const lex::bob::OutlineItem*, std::size_t>> work;
        for (auto it = outline_.rbegin(); it != outline_.rend(); ++it) {
            work.push_back({ &*it, 0 });
        }
        while (!work.empty()) {
            const auto [item, depth] = work.back();
            work.pop_back();
            std::string label(depth * 4, ' ');
            label += std::string(lex::bob::outlineKindName(item->kind)) + " ";
            for (const char c : wideToUtf8(item->name)) {
                label += c == '&' ? std::string("&&") : std::string(1, c);
            }
            const std::uint32_t line = item->line;
            newui::MenuItem* entry = menu->addChild(new newui::MenuItem(label));
            entry->onClick.add([this, line](newui::MenuItem&) {
                newui::RunLoop::current().post(this, [this, line]() {
                    if (find_ != nullptr) {
                        find_->goToLine(std::to_wstring(line + 1));
                    }
                });   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
            for (auto child = item->children.rbegin(); child != item->children.rend(); ++child) {
                work.push_back({ &*child, depth + 1 });
            }
        }
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.show(root->windowHandle(), *menu, at.x, at.y);
        menu->free();
    }

    newui::SyncReturn CppEditor::handleKeyDown(newui::View& /*sender*/, std::uint32_t keyMask,
        int /*keyCharVal*/, int /*repeatCount*/, std::uint32_t VKeyCode)
    {
        // Ctrl alone (Ctrl+Shift+letter and Ctrl+Alt+letter belong to someone else).
        if ((keyMask & (newui::kmShift | newui::kmCtrl | newui::kmAlt)) != newui::kmCtrl)
        {
            return newui::SyncReturn::Ignored;
        }
        switch (VKeyCode)
        {
        case newui::vkLetterF: execCommand(EditorCommand::Find, 0, nullptr); return newui::SyncReturn::Handled;
        case newui::vkLetterH: execCommand(EditorCommand::Replace, 0, nullptr); return newui::SyncReturn::Handled;
        case newui::vkLetterG: execCommand(EditorCommand::GotoLine, 0, nullptr); return newui::SyncReturn::Handled;
        default: return newui::SyncReturn::Ignored;
        }
    }

    bool CppEditor::load(const wchar_t* filePath, std::size_t filePathLength)
    {
        if (!textControl_)
        {
            CodeToolsVsix::log(cpptools::Severity::Error, "CppEditorControl::load: textControl_ is null (construction must have failed)");
            return false;
        }

        std::wstring path = copyPath(filePath, filePathLength);
        if (path.empty())
        {
            CodeToolsVsix::log(cpptools::Severity::Error, "CppEditorControl::load: empty path");
            return false;
        }

        std::string contentUtf8;
        if (!readFileUtf8(path, contentUtf8))
        {
            CodeToolsVsix::log(cpptools::Severity::Error, "CppEditorControl::load: readFileUtf8 failed for " + wideToUtf8(path.c_str(), path.size()));
            return false;
        }
        newDocument_ = false;
        return loadContent(path, contentUtf8);
    }

    bool CppEditor::loadNew(const std::wstring& path, const std::wstring& text)
    {
        if (!textControl_ || path.empty())
        {
            return false;
        }
        newDocument_ = true;
        if (!loadContent(path, std::string()))
        {
            return false;
        }
        // Typed in, as it were: dirty, and its unsaved text published so the index reads it.
        return text.empty() || replaceDocumentText(0, 0, text);
    }

    bool CppEditor::loadContent(const std::wstring& path, const std::string& contentUtf8)
    {
        // What kind of file this is decides what analyzes it: libclang must not parse a CMakeLists.txt.
        const FileKind kind = fileKindFor(path);
        const std::u16string content = newui::fromWide(utf8ToWide(contentUtf8));
        analyzeAnyway_ = analyzeAnyway_ && std::filesystem::path(path) == registeredPath_;   // a reload keeps it
        analysis_ = analysisFor(content.size());
        applyFileKind(kind);
        refreshNotice();

        // The parse pretends the text is this file (so its own directory is searched for includes).
        CompletionUnits::instance().drop(document_.get());   // it was another file's
        document_->setPath(wideToUtf8(path.c_str(), path.size()));
        registerForEdits(path);

        // The first parse runs on the overlay pass (can take over a second); the bar says "working" until it lands.
        if (kind == FileKind::Cpp && analyzes()) {
            startLoadingAnimation();
        } else {
            stopLoadingAnimation();
        }

        settingText_ = true;
        textControl_->setText(content);
        settingText_ = false;
        typingEnded();
        clearDirty();
        historyChanged();
        if ((kind != FileKind::Cpp || !analyzes()) && status_ != nullptr) {
            status_->refresh();   // no problems to show: the previous file's are gone
        }

        return true;
    }

    void CppEditor::showBuildProblems(const std::string& source, std::uint64_t run, const std::vector<BuildProblem>& problems)
    {
        if (textControl_ == nullptr)
        {
            return;
        }
        auto marks = std::find_if(buildMarks_.begin(), buildMarks_.end(), [&source](const BuildMarks& m) { return m.source == source; });
        if (marks == buildMarks_.end())
        {
            if (problems.empty())
            {
                return;
            }
            buildMarks_.push_back({source, run, 0});
            marks = buildMarks_.end() - 1;
        }
        else if (marks->run == run && marks->shown >= problems.size())
        {
            return;
        }
        const std::size_t layer = HighlightController::kBuildLayer + std::size_t(marks - buildMarks_.begin());
        std::vector<newui::text::TextStyleRange> ranges;
        if (marks->run == run && layer < textControl_->styleLayerCount())
        {
            ranges = textControl_->styleLayer(layer);   // where the edits since have moved them
        }
        else
        {
            marks->shown = 0;
        }
        const std::vector<BuildProblem> added(problems.begin() + std::ptrdiff_t(marks->shown), problems.end());
        for (newui::text::TextStyleRange& range : buildProblemRanges(added, textControl_->model().snapshot()))
        {
            ranges.push_back(std::move(range));
        }
        marks->run = run;
        marks->shown = problems.size();
        heldProblems_.erase(layer);
        textControl_->setStyleLayer(layer, std::move(ranges));
        if (status_ != nullptr)
        {
            status_->refresh();
        }
    }

    void CppEditor::showLiveProblems(const std::string& source, const std::vector<BuildProblem>& problems)
    {
        if (textControl_ == nullptr)
        {
            return;
        }
        auto marks = std::find_if(buildMarks_.begin(), buildMarks_.end(), [&source](const BuildMarks& m) { return m.source == source; });
        if (marks == buildMarks_.end())
        {
            if (problems.empty())
            {
                return;
            }
            buildMarks_.push_back({source, 0, 0});
            marks = buildMarks_.end() - 1;
        }
        const std::size_t layer = HighlightController::kBuildLayer + std::size_t(marks - buildMarks_.begin());
        std::vector<newui::text::TextStyleRange> ranges = buildProblemRanges(problemsHidden_ ? std::vector<BuildProblem>() : problems, textControl_->model().snapshot());
        holdProblems(layer, ranges);
        textControl_->setStyleLayer(layer, std::move(ranges));
        if (status_ != nullptr)
        {
            status_->refresh();
        }
    }

    void CppEditor::userTyped()
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        if (!loop || textControl_ == nullptr || !textControl_->isFocused())
        {
            return;   // an edit from elsewhere (a rename, a diagram): its problems show as they come
        }
        if (typingTimer_ != newui::RunLoop::kInvalidTimerHandle)
        {
            loop.cancelDelayed(typingTimer_);
        }
        typing_ = TypingPhase::Typing;
        const std::chrono::milliseconds settle(Settings::instance().getInt(Settings::kDiagnosticsDelayMs, 0, 10000));
        typingTimer_ = loop.postDelayed(this, settle, [this, settle]() {
            typing_ = TypingPhase::Settled;
            const std::chrono::milliseconds rest = settle < kTypingPause ? kTypingPause - settle : std::chrono::milliseconds(0);
            typingTimer_ = newui::RunLoop::current().postDelayed(this, rest, [this]() {
                typingPaused();
                return true;   // once
            });
            showHeldProblems();
            return true;
        });
    }

    void CppEditor::typingPaused()
    {
        typingTimer_ = newui::RunLoop::kInvalidTimerHandle;
        typing_ = TypingPhase::Paused;
        showHeldProblems();
    }

    void CppEditor::caretMoved()
    {
        if (typing_ == TypingPhase::Idle || textControl_ == nullptr)
        {
            return;
        }
        const std::size_t line = textControl_->model().snapshot().lineOfOffset(textControl_->controller().cursors().front().caret);
        if (caretVersion_ != editVersion_)
        {
            caretVersion_ = editVersion_;   // moved by the edit
            typedLine_ = line;
        }
        else if (line != typedLine_)
        {
            newui::RunLoop::current().post(this, [this]() { typingEnded(); });   // not inside the control's event
        }
    }

    void CppEditor::typingEnded()
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        if (loop && typingTimer_ != newui::RunLoop::kInvalidTimerHandle)
        {
            loop.cancelDelayed(typingTimer_);
        }
        typingTimer_ = newui::RunLoop::kInvalidTimerHandle;
        typing_ = TypingPhase::Idle;
        showHeldProblems();
    }

    bool CppEditor::holdProblems(std::size_t layer, std::vector<newui::text::TextStyleRange>& ranges)
    {
        heldProblems_.erase(layer);
        if (typing_ == TypingPhase::Idle || textControl_ == nullptr || ranges.empty())
        {
            return false;
        }
        static const std::vector<newui::text::TextStyleRange> none;
        std::vector<newui::text::TextStyleRange> show = problemsWhileTyping(ranges,
            layer < textControl_->styleLayerCount() ? textControl_->styleLayer(layer) : none, textControl_->model().snapshot(),
            textControl_->controller().cursors().front().caret, typing_);
        const bool same = show.size() == ranges.size() &&
            std::equal(show.begin(), show.end(), ranges.begin(), [](const auto& a, const auto& b) { return a.style == b.style; });
        if (same)
        {
            return false;
        }
        heldProblems_[layer] = FoundProblems{ std::move(ranges), textControl_->model().snapshot() };
        ranges = std::move(show);
        return true;
    }

    void CppEditor::showHeldProblems()
    {
        if (heldProblems_.empty() || textControl_ == nullptr)
        {
            return;
        }
        const newui::text::PieceTree text = textControl_->model().snapshot();
        std::map<std::size_t, FoundProblems> held;
        held.swap(heldProblems_);
        for (auto& [layer, found] : held)
        {
            if (!found.text.equals(text))
            {
                continue;   // edited since: what is found in the new text follows
            }
            holdProblems(layer, found.ranges);
            textControl_->setStyleLayer(layer, std::move(found.ranges));
        }
        if (status_ != nullptr)
        {
            status_->refresh();
        }
    }

    std::string CppEditor::problemsAt(std::size_t offset) const
    {
        // Asked on every mouse move, also the one Windows sends after a key: only the ranges there, not whole layers.
        std::vector<newui::text::TextStyleRange> there;
        for (std::size_t layer = 0; textControl_ != nullptr && layer < textControl_->styleLayerCount(); ++layer)
        {
            for (newui::text::TextStyleRange& range : textControl_->styleRangesAt(layer, offset))
            {
                there.push_back(std::move(range));
            }
        }
        return problemMessagesAt({ &there }, offset);
    }

    newui::SyncReturn CppEditor::handleMouseMove(newui::View& /*sender*/, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys)
    {
        const std::uint32_t modifiers = keys & (newui::kmShift | newui::kmCtrl | newui::kmAlt);
        if (modifiers == newui::kmCtrl && (buttons & newui::mbmLeftButton) == 0)
        {
            followLink(point);
        }
        else if (modifiers != newui::kmCtrl)
        {
            clearLink();
        }
        const newui::TextController& controller = textControl_->controller();
        std::string message;
        if (const std::size_t annotation = controller.annotationAt(point); annotation < controller.lineAnnotations().size())
        {
            message = controller.lineAnnotations()[annotation].text;   // the text after the line is cut at the window's edge
        }
        std::size_t offset = newui::TextController::npos;
        if (message.empty())
        {
            offset = controller.characterAt(point);
            if (offset != newui::TextController::npos)
            {
                message = problemsAt(offset);
            }
        }
        const newui::Point screen = textControl_->localToScreen(newui::Point(point.x, point.y + kTooltipOffset));
        if (!message.empty())
        {
            stopHoverTimer();
            showTooltip(screen, message);
            return newui::SyncReturn::Ignored;
        }
        if (offset != hoverOffset_)
        {
            problemTooltip_->hide();
            restartHoverTimer(offset, screen);
        }
        return newui::SyncReturn::Ignored;
    }

    void CppEditor::restartHoverTimer(std::size_t offset, const newui::Point& screen)
    {
        stopHoverTimer();
        hoverOffset_ = offset;
        hoverScreen_ = screen;
        newui::RunLoop& loop = newui::RunLoop::current();
        if (offset == newui::TextController::npos || !loop)
        {
            return;
        }
        hoverTimer_ = loop.postDelayed(this, kHoverDelay, [this, offset]() {
            hoverTimer_ = newui::RunLoop::kInvalidTimerHandle;
            onPointerRest(*this, offset);
            return true;   // once
        });
    }

    bool CppEditor::describeAt(std::size_t offset)
    {
        if (fileKind_ != FileKind::Cpp || !analyzes() || document_ == nullptr || highlight_ == nullptr)
        {
            return false;
        }
        const std::uint64_t version = editVersion_;
        highlight_->requestLookup([this, document = document_, offset, version](const std::wstring& text) -> std::function<void()> {
            std::string answer;
            cpptools::SymbolAt symbol;
            try
            {
                const std::string utf8 = wideToUtf8(text);
                if (!document->session().holds(utf8))
                {
                    document->session().update(document->path(), utf8, document->flags().args);   // the parse lags an edit
                }
                answer = document->session().describeAt(utf8LengthOf(text, offset));
                document->session().symbolAt(utf8LengthOf(text, offset), symbol);
            }
            catch (...)
            {
                return nullptr;
            }
            if (answer.empty())
            {
                return nullptr;
            }
            return [this, offset, version, answer, usr = symbol.usr]() { onDescribed(*this, Description{ offset, version, answer, usr }); };
        });
        return true;
    }

    void CppEditor::askCompletion(CompletionQuestion question, std::size_t offset, std::function<void(CompletionAnswer)> done)
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        if (loop && CompletionUnits::instance().use(document_, loop).ask(question, textControl_->model().snapshot(), offset, done))
        {
            return;
        }
        highlight_->requestLookup([document = document_, offset, question, done = std::move(done)](const std::wstring& text) -> std::function<void()> {
            try
            {
                auto found = std::make_shared<CompletionAnswer>(completionFromSession(*document, text, offset, question));
                return [done, found]() { done(std::move(*found)); };
            }
            catch (...)
            {
                return nullptr;
            }
        }, true);   // typed on meanwhile: the language decides whether it is still wanted
    }

    void CppEditor::scheduleCompletionRefresh()
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        if (!loop || CompletionUnits::instance().find(document_.get()) == nullptr)
        {
            return;
        }
        if (completionRefresh_ != newui::RunLoop::kInvalidTimerHandle)
        {
            loop.cancelDelayed(completionRefresh_);
        }
        completionRefresh_ = loop.postDelayed(this, kCompletionRefreshDelay, [this]() {
            completionRefresh_ = newui::RunLoop::kInvalidTimerHandle;
            if (CompletionUnit* unit = CompletionUnits::instance().find(document_.get()))
            {
                unit->refresh(textControl_->model().snapshot());
            }
            return true;   // once
        });
    }

    bool CppEditor::completeAt(std::size_t offset)
    {
        if (fileKind_ != FileKind::Cpp || !analyzes() || document_ == nullptr || highlight_ == nullptr)
        {
            return false;
        }
        askCompletion(CompletionQuestion::Names, offset, [this, offset, version = editVersion_](CompletionAnswer found) {
            Completions answer{ offset, version, {} };
            answer.items.reserve(found.names.size());
            for (cpptools::Completion& item : found.names)
            {
                answer.items.push_back(CompletionItem{ std::move(item.name), std::move(item.kind), std::move(item.detail) });
            }
            onCompleted(*this, answer);
        });
        return true;
    }

    bool CppEditor::signaturesAt(std::size_t offset)
    {
        if (fileKind_ != FileKind::Cpp || !analyzes() || document_ == nullptr || highlight_ == nullptr)
        {
            return false;
        }
        const CallSite call = enclosingCall(textControl_->model().snapshot(), offset);
        if (!call.found)
        {
            return false;
        }
        askCompletion(CompletionQuestion::Signatures, call.argument, [this, call](CompletionAnswer found) {
            Signatures answer{ call, {} };
            answer.items.reserve(found.signatures.size());
            for (cpptools::Signature& item : found.signatures)
            {
                answer.items.push_back(SignatureItem{ std::move(item.text), item.parameterStart, item.parameterLength });
            }
            onSignatures(*this, answer);
        });
        return true;
    }

    bool CppEditor::goToDefinition()
    {
        if (fileKind_ != FileKind::Cpp || !analyzes() || document_ == nullptr || highlight_ == nullptr || textControl_ == nullptr)
        {
            return false;
        }
        const std::size_t caret = textControl_->controller().cursors().front().caret;
        highlight_->requestLookup([this, document = document_, caret](const std::wstring& text) -> std::function<void()> {
            DefinitionTarget target;
            try
            {
                document->session().update(document->path(), wideToUtf8(text), document->flags().args);
                cpptools::SymbolLocation at;
                if (document->session().definitionAt(utf8LengthOf(text, caret), at))
                {
                    target.path = utf8ToWide(at.path);
                    target.line = at.line;
                    target.column = at.column;
                }
            }
            catch (...)
            {
                // a failed parse: nothing found
            }
            return [this, target]() { onDefinitionFound(*this, target); };
        });
        return true;
    }

    void CppEditor::stopHoverTimer()
    {
        if (hoverTimer_ != newui::RunLoop::kInvalidTimerHandle)
        {
            newui::RunLoop& loop = newui::RunLoop::current();
            if (loop)
            {
                loop.cancelDelayed(hoverTimer_);
            }
            hoverTimer_ = newui::RunLoop::kInvalidTimerHandle;
        }
        hoverOffset_ = newui::TextController::npos;
    }

    void CppEditor::showHover(std::size_t offset, std::uint64_t version, const std::string& text)
    {
        if (text.empty() || offset != hoverOffset_ || version != editVersion_ || textControl_ == nullptr || !pointerIsOver())
        {
            return;
        }
        showTooltip(hoverScreen_, text);
    }

    void CppEditor::showTooltip(const newui::Point& screen, const std::string& text)
    {
        problemTooltip_->show(*textControl_, screen, text);
        newui::RunLoop& loop = newui::RunLoop::current();
        if (tooltipWatch_ != newui::RunLoop::kInvalidTimerHandle || !loop)
        {
            return;
        }
        // No mouse-leave comes when the pointer goes to another window (a tab, a dialog): watch for it.
        tooltipWatch_ = loop.postDelayed(this, kTooltipWatch, [this]() {
            const bool shown = problemTooltip_->visible();
            if (shown && pointerIsOver())
            {
                return false;   // again
            }
            tooltipWatch_ = newui::RunLoop::kInvalidTimerHandle;
            if (shown)
            {
                hideHover();   // not when it is hidden already: the pointer may be resting on the next name
            }
            return true;
        });
    }

    bool CppEditor::pointerIsOver() const
    {
        POINT cursor{};
        return ::GetCursorPos(&cursor) && windowHandle() != nullptr && ::WindowFromPoint(cursor) == windowHandle();
    }

    void CppEditor::hideHover()
    {
        stopHoverTimer();
        problemTooltip_->hide();
    }

    newui::SyncReturn CppEditor::handleMouseDown(newui::View& /*sender*/, const newui::Point& point, std::uint32_t buttons, std::uint32_t keys)
    {
        hideHover();
        linkPressed_.reset();
        const std::uint32_t modifiers = keys & (newui::kmShift | newui::kmCtrl | newui::kmAlt);
        const std::size_t offset = textControl_->controller().characterAt(point);
        if (modifiers == newui::kmCtrl && (buttons & newui::mbmLeftButton) != 0 && fileKind_ != FileKind::Plain && offset != newui::TextController::npos)
        {
            const LinkText link = linkTextAt(textControl_->model().snapshot(), offset, fileKind_ == FileKind::Cpp);
            if (link.length > 0)
            {
                linkPressed_ = link;
            }
        }
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn CppEditor::handleMouseUp(newui::View& /*sender*/, const newui::Point& point, std::uint32_t /*buttons*/, std::uint32_t /*keys*/)
    {
        // At the button's release: a drag from there selects, and the text may scroll away under a held button.
        const std::optional<LinkText> pressed = std::exchange(linkPressed_, std::nullopt);
        const std::size_t offset = pressed ? textControl_->controller().characterAt(point) : newui::TextController::npos;
        if (offset == newui::TextController::npos || !(linkTextAt(textControl_->model().snapshot(), offset, fileKind_ == FileKind::Cpp) == *pressed))
        {
            return newui::SyncReturn::Ignored;
        }
        clearLink();
        textControl_->controller().setCursors({ { offset, offset } });   // the press put it beside the letter
        onLinkClicked(*this);
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn CppEditor::handleKeyUp(newui::View& /*sender*/, std::uint32_t /*keyMask*/, int /*character*/, int /*repeats*/, std::uint32_t key)
    {
        if (key == newui::vkCtrl)
        {
            clearLink();
        }
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn CppEditor::handleScrolled(newui::View& /*sender*/, const newui::Point& /*offset*/)
    {
        onScrolled(*this);
        return newui::SyncReturn::Ignored;
    }

    void CppEditor::followLink(const newui::Point& point)
    {
        const std::size_t offset = analyzes() && fileKind_ != FileKind::Plain ? textControl_->controller().characterAt(point) : newui::TextController::npos;
        const LinkText link = offset != newui::TextController::npos
            ? linkTextAt(textControl_->model().snapshot(), offset, fileKind_ == FileKind::Cpp) : LinkText{};
        if (link == link_)
        {
            return;
        }
        clearLink();
        link_ = link;
        if (link.length > 0)
        {
            onLinkAsked(*this, offset);
        }
    }

    void CppEditor::clearLink()
    {
        link_ = LinkText{};
        if (!linkShown_)
        {
            return;
        }
        linkShown_ = false;
        textControl_->setStyleLayer(HighlightController::kLinkLayer, {});
        textControl_->cursor().setCursorKind(cursorBeforeLink_);
        if (textControl_->rootView() != nullptr)
        {
            textControl_->rootView()->refreshCursor();
        }
    }

    void CppEditor::showLink(std::size_t offset, std::uint64_t version)
    {
        if (linkShown_ || version != editVersion_ || offset < link_.start || offset >= link_.start + link_.length)
        {
            return;
        }
        linkShown_ = true;
        textControl_->setStyleLayer(HighlightController::kLinkLayer, { { link_.start, link_.length, kLinkStyleName } });
        cursorBeforeLink_ = textControl_->cursorKind();
        textControl_->cursor().setCursorKind(newui::CursorKind::Hand);
        if (textControl_->rootView() != nullptr)
        {
            textControl_->rootView()->refreshCursor();
        }
    }

    void CppEditor::findLink(std::size_t offset)
    {
        if (fileKind_ != FileKind::Cpp || !analyzes() || document_ == nullptr || highlight_ == nullptr)
        {
            return;
        }
        highlight_->requestLookup([this, document = document_, offset, version = editVersion_](const std::wstring& text) -> std::function<void()> {
            bool found = false;
            try
            {
                const std::string utf8 = wideToUtf8(text);
                if (!document->session().holds(utf8))
                {
                    document->session().update(document->path(), utf8, document->flags().args);
                }
                cpptools::SymbolLocation at;
                found = document->session().definitionAt(utf8LengthOf(text, offset), at);
            }
            catch (...)
            {
                // a failed parse: nothing to go to
            }
            if (!found)
            {
                return nullptr;
            }
            return [this, offset, version]() { showLink(offset, version); };
        });
    }

    newui::SyncReturn CppEditor::handleMouseLeft(newui::View& /*sender*/, const newui::Point& /*point*/, std::uint32_t /*buttons*/, std::uint32_t /*keys*/)
    {
        hideHover();
        clearLink();
        return newui::SyncReturn::Ignored;
    }

    bool CppEditor::documentText(std::wstring& out) const
    {
        if (textControl_ == nullptr)
        {
            return false;
        }
        out = newui::toWideString(textControl_->text());
        return true;
    }

    bool CppEditor::replaceDocumentText(std::size_t offset, std::size_t length, const std::wstring& text)
    {
        if (textControl_ == nullptr || textControl_->inputTraits().isReadOnly())
        {
            return false;
        }
        newui::text::TextModel& model = textControl_->model();
        if (offset > model.length() || length > model.length() - offset)
        {
            return false;
        }
        model.beginGroup();
        model.replace(newui::text::TextRange(offset, length), newui::fromWide(text));
        model.endGroup();
        return true;
    }

    bool CppEditor::replaceDocumentEdits(const std::vector<TextEdit>& edits)
    {
        if (textControl_ == nullptr || textControl_->inputTraits().isReadOnly())
        {
            return false;
        }
        return applyEdits(editVersion_, edits) == EditStatus::Ok;
    }

    bool CppEditor::viewPosition(ViewPosition& out) const
    {
        if (textControl_ == nullptr)
        {
            return false;
        }
        const newui::text::TextPosition caret = textControl_->caret().position();
        const auto& storage = textControl_->model().storage();
        const std::size_t offset = caret.isValid() ? (std::min)(caret.offset(), textControl_->model().length()) : 0;
        const std::size_t line = storage.lineOfOffset(offset);
        out.line = line + 1;
        out.column = offset - storage.lineStart(line) + 1;
        newui::TextController& controller = textControl_->controller();
        controller.ensureLayoutUpToDate();
        const newui::text::TextLayoutEngine& layout = controller.layoutEngine();
        out.firstLine = layout.lineNumber(layout.lineAtY(controller.scrollOffsetY() + kFirstLineSlack)) + 1;
        return true;
    }

    bool CppEditor::restoreViewPosition(const ViewPosition& position)
    {
        if (textControl_ == nullptr)
        {
            return false;
        }
        const auto& storage = textControl_->model().storage();
        const std::size_t length = textControl_->model().length();
        const std::size_t lastLine = storage.lineOfOffset(length);
        const auto startOf = [&](std::size_t line) { return storage.lineStart((std::min)((std::max)(line, std::size_t(1)) - 1, lastLine)); };
        const std::size_t start = startOf(position.line);
        const std::size_t end = position.line > lastLine ? length : storage.lineStart(position.line) - 1;
        textControl_->selection().clear();
        textControl_->caret().setPosition(newui::text::TextPosition((std::min)(start + (std::max)(position.column, std::size_t(1)) - 1, (std::max)(start, end))));
        if (scrollView_ != nullptr)
        {
            newui::TextController& controller = textControl_->controller();
            controller.ensureLayoutUpToDate();
            const newui::text::TextLayoutEngine& layout = controller.layoutEngine();
            scrollView_->vBar()->setValue(layout.lineTop(layout.lineAt(startOf(position.firstLine))));
            textControl_->keepScrollPosition();
        }
        return true;
    }

    float CppEditor::scrollTop() const
    {
        return scrollView_ != nullptr ? scrollView_->vBar()->value() : 0.0f;
    }

    void CppEditor::setScrollTop(float top)
    {
        if (scrollView_ != nullptr && textControl_ != nullptr)
        {
            scrollView_->vBar()->setValue(top > 0.0f ? top : 0.0f);
            textControl_->keepScrollPosition();
        }
    }

    void CppEditor::previewLine(std::size_t line)
    {
        if (textControl_ == nullptr || line == 0)
        {
            return;
        }
        const auto& storage = textControl_->model().storage();
        const std::size_t last = storage.lineOfOffset(textControl_->model().length());
        newui::TextController& controller = textControl_->controller();
        controller.ensureLayoutUpToDate();
        const newui::text::TextLayoutEngine& layout = controller.layoutEngine();
        const float top = layout.lineTop(layout.lineAt(storage.lineStart(line - 1 < last ? line - 1 : last)));
        setScrollTop(top - controller.textArea().height() / 3.0f);
    }

    bool CppEditor::save(const wchar_t* filePath, std::size_t filePathLength)
    {
        if (!textControl_)
        {
            return false;
        }

        std::wstring path = copyPath(filePath, filePathLength);
        if (path.empty())
        {
            return false;
        }

        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);   // a new file's folder
        if (!writeFileUtf8(path, wideToUtf8(newui::toWide(textControl_->text()), textControl_->text().size())))
        {
            return false;
        }

        newDocument_ = false;
        clearDirty();
        registerForEdits(path);
        typingEnded();
        publishUnsavedText();   // saved: the disk has it now
        return true;
    }

    void CppEditor::publishUnsavedText()
    {
        if (registeredPath_.empty() || textControl_ == nullptr || (fileKind_ != FileKind::Cpp && fileKind_ != FileKind::Bob)) {
            return;
        }
        const std::string path = cpptools::ProjectIndex::normalizePath(registeredPath_.generic_u8string());
        std::shared_ptr<const std::string> text;
        if (isDirty() && analyzes()) {
            const std::u16string& now = textControl_->text();
            text = std::make_shared<const std::string>(wideToUtf8(newui::toWide(now), now.size()));
        }
        WorkspaceInfo::instance().setUnsavedText(path, std::move(text));
    }

    void CppEditor::registerForEdits(const std::wstring& path)
    {
        const std::filesystem::path newPath(path);
        if (newPath == registeredPath_)
        {
            return;
        }
        if (!registeredPath_.empty())
        {
            documentEditService().unregisterEditor(registeredPath_, this);
        }
        registeredPath_ = newPath;
        documentEditService().registerEditor(registeredPath_, this);
    }

    DocumentSnapshot CppEditor::snapshot() const
    {
        DocumentSnapshot result;
        if (textControl_ != nullptr)
        {
            result.text = newui::toWideString(textControl_->text());
        }
        result.version = editVersion_;
        return result;
    }

    EditStatus CppEditor::applyEdits(std::uint64_t expectedVersion, const std::vector<TextEdit>& edits)
    {
        if (textControl_ == nullptr)
        {
            return EditStatus::Rejected;
        }
        if (expectedVersion != editVersion_)
        {
            return EditStatus::VersionMismatch;
        }
        if (edits.empty())
        {
            return EditStatus::Ok;
        }

        // Validate the whole plan (range, overlap, surrogate pairs) on a copy first, so nothing
        // changes on failure.
        std::wstring dryRun = newui::toWideString(textControl_->text());
        if (!applyTextEdits(dryRun, edits))
        {
            return EditStatus::InvalidEdit;
        }

        std::vector<const TextEdit*> ordered;
        ordered.reserve(edits.size());
        for (const TextEdit& edit : edits)
        {
            ordered.push_back(&edit);
        }
        std::stable_sort(ordered.begin(), ordered.end(),
            [](const TextEdit* a, const TextEdit* b) { return a->offset < b->offset; });

        auto* history = dynamic_cast<newui::text::HistoryTextModel*>(&textControl_->model());
        if (history != nullptr)
        {
            history->beginGroup();
        }
        // Last to first, so the offsets of the ones still to do stay valid.
        for (std::size_t i = ordered.size(); i-- > 0;)
        {
            textControl_->model().replace(newui::text::TextRange(ordered[i]->offset, ordered[i]->length), newui::fromWide(ordered[i]->text));
        }
        if (history != nullptr)
        {
            history->endGroup();
        }
        return EditStatus::Ok;
    }

    bool CppEditor::highlightSpan(const EditorCommandArgs* args)
    {
        if (highlight_ == nullptr || textControl_ == nullptr || args == nullptr || args->text1 == nullptr)
        {
            return false;
        }
        // "line:column:endLine:endColumn", 1-based, the end just past the last character.
        const std::wstring spec(args->text1, args->text1Length);
        long part[4] = {};
        const wchar_t* at = spec.c_str();
        for (long& value : part)
        {
            wchar_t* next = nullptr;
            value = std::wcstol(at, &next, 10);
            if (next == at)
            {
                return false;
            }
            at = *next == L':' ? next + 1 : next;
        }
        if (part[0] < 1 || part[1] < 1 || part[2] < part[0] || part[3] < 1)
        {
            return false;
        }

        const std::wstring text = newui::toWideString(textControl_->text());
        auto offsetOf = [&](long line, long column, std::size_t& offset) {
            std::size_t lineStart = 0;
            for (long n = 1; n < line; ++n)
            {
                const std::size_t next = text.find(L'\n', lineStart);
                if (next == std::wstring::npos)
                {
                    return false;
                }
                lineStart = next + 1;
            }
            offset = (std::min)(lineStart + static_cast<std::size_t>(column - 1), text.size());
            return true;
        };
        std::size_t begin = 0;
        std::size_t end = 0;
        if (!offsetOf(part[0], part[1], begin) || !offsetOf(part[2], part[3], end) || end <= begin)
        {
            return false;
        }
        highlight_->setTargetRanges({ { begin, end - begin, kTargetSpanStyleName } });
        return true;
    }

    bool CppEditor::setGutterMarks(const EditorCommandArgs* args)
    {
        if (textControl_ == nullptr)
        {
            return false;
        }
        std::vector<newui::GutterMark> marks;
        const std::wstring spec = args != nullptr && args->text1 != nullptr ? std::wstring(args->text1, args->text1Length) : std::wstring();
        // "b:12,20;d:5;c:30" - groups split on ';', a kind letter, then comma-separated 1-based lines.
        std::size_t pos = 0;
        while (pos < spec.size())
        {
            std::size_t end = spec.find(L';', pos);
            if (end == std::wstring::npos)
            {
                end = spec.size();
            }
            if (end > pos + 1 && spec[pos + 1] == L':')
            {
                newui::GutterMarkKind kind = newui::GutterMarkKind::Breakpoint;
                bool known = true;
                switch (spec[pos])
                {
                case L'b': kind = newui::GutterMarkKind::Breakpoint; break;
                case L'd': kind = newui::GutterMarkKind::BreakpointDisabled; break;
                case L'c': kind = newui::GutterMarkKind::CurrentLine; break;
                default: known = false; break;
                }
                for (std::size_t i = pos + 2; known && i < end;)
                {
                    wchar_t* next = nullptr;
                    const long line = std::wcstol(spec.c_str() + i, &next, 10);
                    const std::size_t consumed = static_cast<std::size_t>(next - spec.c_str());
                    if (consumed <= i)
                    {
                        break;
                    }
                    if (line >= 1)
                    {
                        marks.push_back({ static_cast<std::size_t>(line - 1), kind });
                    }
                    i = consumed < end && spec[consumed] == L',' ? consumed + 1 : end;
                }
            }
            pos = end + 1;
        }
        textControl_->setMarkColumnVisible(true);
        hostMarks_ = std::move(marks);
        showGutterMarks();
        return true;
    }

    bool CppEditor::fixMarkShown(std::size_t line) const
    {
        return std::binary_search(fixLines_.begin(), fixLines_.end(), line) &&
               std::none_of(hostMarks_.begin(), hostMarks_.end(), [line](const newui::GutterMark& mark) { return mark.line == line; });
    }

    std::pair<std::size_t, std::size_t> CppEditor::linesOnScreen() const
    {
        if (textControl_ == nullptr)
        {
            return { 0, 0 };
        }
        const newui::text::TextRange visible = textControl_->controller().visibleText(textControl_->controller().textArea().height());
        const newui::text::TextStorage& text = textControl_->model().storage();
        return { text.lineOfOffset(visible.start()), text.lineOfOffset(visible.end()) };
    }

    void CppEditor::showGutterMarks()
    {
        std::vector<newui::GutterMark> marks = hostMarks_;
        for (const std::size_t line : fixLines_)
        {
            if (fixMarkShown(line))
            {
                marks.push_back({ line, newui::GutterMarkKind::Suggestion });
            }
        }
        textControl_->setGutterMarks(std::move(marks));
    }

    void CppEditor::setFixLines(std::vector<std::size_t> lines)
    {
        std::sort(lines.begin(), lines.end());
        if (textControl_ == nullptr || lines == fixLines_)
        {
            return;
        }
        fixLines_ = std::move(lines);
        showGutterMarks();
    }

    std::vector<std::pair<std::size_t, std::size_t>> CppEditor::selectedLines() const
    {
        std::vector<std::pair<std::size_t, std::size_t>> lines;
        if (textControl_ == nullptr)
        {
            return lines;
        }
        const newui::text::PieceTree text = textControl_->model().snapshot();
        for (const newui::text::TextCursor& cursor : textControl_->controller().cursors())
        {
            const std::size_t first = text.lineOfOffset(cursor.start());
            std::size_t last = text.lineOfOffset(cursor.end());
            if (last > first && text.lineStart(last) == cursor.end())
            {
                --last;   // the selection ends before that line
            }
            lines.push_back({ first, last });
        }
        return lines;
    }

    CppEditor::FormatReport CppEditor::formatNow(const FormatAsk& ask)
    {
        if (textControl_ == nullptr)
        {
            return { false, false, 0, "there is no text" };
        }
        const std::wstring text = newui::toWideString(textControl_->text());
        return applyFormat(text, planFormat(text, ask));
    }

    void CppEditor::formatLater(const FormatAsk& ask)
    {
        if (highlight_ == nullptr)
        {
            onFormatted(*this, formatNow(ask));
            return;
        }
        highlight_->requestLookup([this, ask, version = editVersion_](const std::wstring& text) -> std::function<void()> {
            return [this, version, text, plan = planFormat(text, ask)]() {
                onFormatted(*this, version == editVersion_ ? applyFormat(text, plan)
                                                           : FormatReport{ false, false, 0, "Not formatted: the text changed meanwhile" });
            };
        }, true);
    }

    CppEditor::FormatReport CppEditor::applyFormat(const std::wstring& text, const FormatPlan& plan)
    {
        FormatReport report{ plan.ok, plan.noStyle, plan.edits.size(), plan.message };
        if (!plan.ok || plan.edits.empty())
        {
            return report;
        }
        newui::TextController& controller = textControl_->controller();
        std::vector<newui::text::TextCursor> cursors = controller.cursors();
        // What stays where it is on the screen: the caret's line, or the first one shown when the caret isn't.
        controller.ensureLayoutUpToDate();
        const float top = scrollTop();
        std::size_t anchor = cursors.empty() ? 0 : cursors.front().caret;
        float anchorTop = controller.layoutEngine().lineTop(controller.layoutEngine().lineAt(anchor));
        if (anchorTop < top || anchorTop >= top + controller.textArea().height())
        {
            const std::size_t first = controller.layoutEngine().lineAtY(top + kFirstLineSlack);
            anchor = controller.layoutEngine().lineStart(first);
            anchorTop = controller.layoutEngine().lineTop(first);
        }
        if (!replaceDocumentEdits(joinEdits(text, plan.edits, kFormatEdits)))
        {
            return { false, false, 0, "the editor refused the change (read-only?)" };
        }
        for (newui::text::TextCursor& cursor : cursors)
        {
            cursor.anchor = mapThroughEdits(text, plan.edits, cursor.anchor);
            cursor.caret = mapThroughEdits(text, plan.edits, cursor.caret);
        }
        controller.setCursors(cursors);
        controller.ensureLayoutUpToDate();
        const newui::text::TextLayoutEngine& layout = controller.layoutEngine();
        setScrollTop(layout.lineTop(layout.lineAt(mapThroughEdits(text, plan.edits, anchor))) - (anchorTop - top));
        return report;
    }

    bool CppEditor::highlightLines(const EditorCommandArgs* args)
    {
        if (highlight_ == nullptr || textControl_ == nullptr || args == nullptr || args->text1 == nullptr)
        {
            return false;
        }
        const std::wstring spec(args->text1, args->text1Length);
        const std::size_t colon = spec.find(L':');
        if (colon == std::wstring::npos)
        {
            return false;
        }
        const long first = std::wcstol(spec.c_str(), nullptr, 10);
        const long last = std::wcstol(spec.c_str() + colon + 1, nullptr, 10);
        if (first < 1 || last < first)
        {
            return false;
        }

        // [start of line `first`, end of line `last` without its break)
        const std::wstring text = newui::toWideString(textControl_->text());
        std::size_t line = 1;
        std::size_t start = 0;
        while (line < static_cast<std::size_t>(first))
        {
            const std::size_t next = text.find(L'\n', start);
            if (next == std::wstring::npos)
            {
                return false;   // past the end
            }
            start = next + 1;
            ++line;
        }
        std::size_t end = start;
        for (; line <= static_cast<std::size_t>(last); ++line)
        {
            const std::size_t next = text.find(L'\n', end);
            if (next == std::wstring::npos)
            {
                end = text.size();
                break;
            }
            end = line == static_cast<std::size_t>(last) ? next : next + 1;
        }
        while (end > start && (text[end - 1] == L'\n' || text[end - 1] == L'\r'))
        {
            --end;
        }
        highlight_->setTargetRanges({ { start, end > start ? end - start : 1, kTargetStyleName } });
        return true;
    }

    bool CppEditor::canUndo() const
    {
        return textControl_ != nullptr && textControl_->canUndo();
    }

    bool CppEditor::canRedo() const
    {
        return textControl_ != nullptr && textControl_->canRedo();
    }

    void CppEditor::historyChanged()
    {
        if (settingText_ || (canUndo() == couldUndo_ && canRedo() == couldRedo_))
        {
            return;
        }
        couldUndo_ = canUndo();
        couldRedo_ = canRedo();
        notifyStateChanged();
    }

    bool CppEditor::execCommand(EditorCommand command, std::uint32_t flags, const EditorCommandArgs* args)
    {
        // The editing commands act on the source pane (what "handled" means to the caller: false
        // when there's nothing to undo / redo / copy / paste).
        if (textControl_ != nullptr)
        {
            switch (command)
            {
            case EditorCommand::Undo: return textControl_->undo();
            case EditorCommand::Redo: return textControl_->redo();
            case EditorCommand::Cut: return textControl_->cut();
            case EditorCommand::Copy: return textControl_->copy();
            case EditorCommand::Paste: return textControl_->paste();
            case EditorCommand::HighlightLines: return highlightLines(args);
            case EditorCommand::HighlightSpan: return highlightSpan(args);
            case EditorCommand::SetGutterMarks: return setGutterMarks(args);
            default: break;
            }
        }

        // Find / Replace / Go to line open the overlays (VS routes Ctrl+F / Ctrl+H / Ctrl+G here). Any
        // text the command carries seeds the search; a GotoLine that names a line goes straight there.
        if (find_ != nullptr && find_->loaded())
        {
            const bool hasText1 = args != nullptr && args->text1 != nullptr && args->text1Length > 0;
            const bool hasText2 = args != nullptr && args->text2 != nullptr && args->text2Length > 0;
            switch (command)
            {
            case EditorCommand::Find:
                find_->showFind();
                if (hasText1)
                {
                    find_->setQuery(std::wstring(args->text1, args->text1Length));
                }
                return true;
            case EditorCommand::Replace:
                find_->showReplace();
                if (hasText1)
                {
                    find_->setQuery(std::wstring(args->text1, args->text1Length));
                }
                if (hasText2)
                {
                    find_->setReplacement(std::wstring(args->text2, args->text2Length));
                }
                return true;
            case EditorCommand::GotoLine:
                // text1 "line:column" (the problems popup's jump), else number (the line alone).
                if (hasText1)
                {
                    return find_->goToLine(std::wstring(args->text1, args->text1Length));
                }
                if (args != nullptr && args->number > 0)
                {
                    return find_->goToLine(std::to_wstring(args->number));
                }
                find_->showGoToLine();
                return true;
            default:
                break;
            }
        }

        // Anything else (or the overlays failed to load): logged, not handled.
        wchar_t buffer[256];
        if (args)
        {
            swprintf_s(buffer,
                       L"CppEditorControl::execCommand: %s stub (flags=%u, text1Length=%zu, text2Length=%zu, number=%lld)\n",
                       commandName(command), flags, args->text1Length, args->text2Length, args->number);
        }
        else
        {
            swprintf_s(buffer, L"CppEditorControl::execCommand: %s stub (flags=%u, no args)\n", commandName(command), flags);
        }

        OutputDebugStringW(buffer);
        return true;
    }
}
