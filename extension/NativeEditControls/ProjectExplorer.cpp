#include "ProjectExplorer.h"
#include "HeaderFlags.h"

#include <Windows.h>

#include "ExplorerItem.h"
#include "InlineEditField.h"
#include "IncludeGraphPopup.h"
#include "Logging.h"
#include "Settings.h"
#include "TextEncoding.h"
#include "WorkspaceInfo.h"

#include <cmakemodel/fileapi.h>
#include <cmakemodel/model.h>
#include <cmakemodel/objectfiles.h>
#include <cpptools/localfiles.h>
#include <cpptools/quarantine.h>
#include <cpptools/compileflags.h>
#include <cpptools/includeanalysis.h>
#include <cpptools/classprovider.h>
#include <cpptools/projectindex.h>

#include <newui/bundle.h>
#include <newui/fontmanager.h>
#include <newui/viewstyle.h>
#include <newui/layout.h>
#include <newui/menus.h>
#include <newui/mouse_constants.h>
#include <newui/uicolormanager.h>
#include <newui/utils.h>
#include <newui/win32/nativehandles.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <set>
#include <unordered_map>

namespace fs = std::filesystem;

namespace CodeToolsVsix
{
    namespace
    {
        // The UI thread should spend only moments in any one step of the explorer; one that takes long is logged.
        class StallLog
        {
        public:
            explicit StallLog(std::string what) : what_(std::move(what)), start_(std::chrono::steady_clock::now()) {}
            ~StallLog()
            {
                const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_).count();
                if (ms >= kThresholdMs) log(cpptools::Severity::Warning, "ProjectExplorer: " + what_ + " took " + std::to_string(ms) + " ms on the UI thread");
            }

        private:
            static constexpr long long kThresholdMs = 20;
            std::string what_;
            std::chrono::steady_clock::time_point start_;
        };
    }

    struct ProjectExplorer::Alive
    {
        std::atomic<bool> alive{ true };
        std::atomic<bool> cancel{ false };
    };

    // The class model of one folder. Only the Symbols worker touches it, one job at a time (`running`); what it publishes
    // is a copy the UI thread can keep.
    struct ProjectExplorer::ClassWork
    {
        explicit ClassWork(std::shared_ptr<cpptools::ProjectIndex> indexIn)
            : index(std::move(indexIn)), provider(*index)
        {
            provider.setParses(false);   // the explorer's workers parse; the job brings buffers in itself
            model.onChanged.connect([this](const std::vector<std::string>& ids) { changed.insert(ids.begin(), ids.end()); });
        }

        std::mutex running;
        std::shared_ptr<cpptools::ProjectIndex> index;
        cpptools::CppClassProvider provider;
        classmodel::Model model;
        bool built = false;
        std::map<std::string, std::shared_ptr<const classmodel::Type>> published;
        std::set<std::string> changed;   // since the last publish

        // The types another language's tools read (provideTypes): what the model asks for is what was last handed over.
        class ProvidedTypes : public classmodel::Provider
        {
        public:
            explicit ProvidedTypes(std::string language) : language_(std::move(language)) {}
            std::string language() const override { return language_; }
            std::vector<classmodel::Type> types(const std::vector<std::string>& files) override
            {
                std::vector<classmodel::Type> out;
                for (const std::string& file : files) {
                    const auto found = byFile.find(file);
                    if (found != byFile.end()) {
                        out.insert(out.end(), found->second.begin(), found->second.end());
                    }
                }
                return out;
            }
            std::map<std::string, std::vector<classmodel::Type>> byFile;

        private:
            std::string language_;
        };
    };

    // What changed since the last Symbols job.
    struct ProjectExplorer::ClassInput
    {
        bool full = false;
        std::set<std::string> files;
        std::map<std::string, std::shared_ptr<const std::string>> buffers;
        std::map<std::string, std::map<std::string, std::vector<classmodel::Type>>> provided;   // by language, by file
    };

    struct ProjectExplorer::FileProducts
    {
        bool known = false;
        std::map<std::string, std::vector<std::string>> byPath;   // lower-case normalized path -> product names
    };

    // The worst problem of each file with one, and of each folder above such a file (lower-case normalized path).
    struct ProjectExplorer::FileProblems
    {
        std::map<std::string, ExplorerNode::Badge> worst;
    };

    // What the background work hands the UI thread: the CMake model once it is read, then progress, then
    // the final counts.
    struct ProjectExplorer::Found
    {
        std::shared_ptr<cmakemodel::Model> model;
        std::string buildDir;
        std::string replyDir;  // <build>/.cmake/api/v1 of the build tree found, with or without a model
        std::string note;      // why there is no model, when there is none
        std::string status;
        bool final = false;
        // The progress bar: kKeep leaves it, kBusy sweeps (no known end), 0..1 is a fraction.
        std::shared_ptr<ProjectStats> stats;   // a snapshot, when this carries new numbers
        std::shared_ptr<const cmakemodel::CompileSettingsIndex> settings;   // how each file is compiled, once known
        static constexpr float kKeep = -3.0f;
        static constexpr float kBusy = -2.0f;
        float progress = kKeep;
    };

    namespace
    {
        // Runs `cmake -S root -B buildDir` hidden, waiting for it (and abandoning it when cancel is set). It
        // rewrites the File API reply. True if it exited 0.
        bool runCMakeConfigure(const std::string& cmakeExe, const std::string& root, const std::string& buildDir,
                               const std::atomic<bool>& cancel)
        {
            std::wstring command = L"\"" + utf8ToWide(cmakeExe) + L"\" -S \"" + utf8ToWide(root) + L"\" -B \"" + utf8ToWide(buildDir) + L"\"";
            STARTUPINFOW startup{};
            startup.cb = sizeof startup;
            PROCESS_INFORMATION process{};
            if (!::CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
                return false;
            }
            DWORD code = 1;
            while (::WaitForSingleObject(process.hProcess, 200) == WAIT_TIMEOUT) {
                if (cancel.load()) {
                    ::TerminateProcess(process.hProcess, 1);
                    break;
                }
            }
            ::GetExitCodeProcess(process.hProcess, &code);
            ::CloseHandle(process.hThread);
            ::CloseHandle(process.hProcess);
            return code == 0;
        }

        std::string lowered(std::string text)
        {
            std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        }

        bool isCppSourceExtension(const std::string& ext)
        {
            return ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".c";
        }

        bool isIndexedExtension(const std::string& ext)
        {
            return isCppSourceExtension(ext) || ext == ".h" || ext == ".hpp" || ext == ".hxx" || ext == ".inl";
        }

        std::string extensionOf(const std::string& path) { return lowered(fs::path(path).extension().string()); }

        bool isAbsolute(const std::string& path)
        {
            return (path.size() > 1 && path[1] == ':') || (!path.empty() && (path[0] == '/' || path[0] == '\\'));
        }

        // A target that is not the project's own: a fetched dependency, or something a package defined.
        bool isExternalTarget(const cmakemodel::Target& target, const cmakemodel::Model& model)
        {
            if (target.directory.compare(0, 9, "3rdparty/") == 0) return true;
            const std::string& file = target.defined.file;
            return isAbsolute(file) && lowered(file).compare(0, model.sourceDir.size(), lowered(model.sourceDir)) != 0;
        }

        struct BuildTree
        {
            std::string dir;
            bool hasReply = false;

            std::string key() const { return dir + (hasReply ? "|described" : ""); }
        };

        // The folder CMake configured into: one with a File API reply, else one that has been configured
        // (so a query can be left for its next configure). `preferred`, the host's own choice, wins once configured.
        BuildTree findBuildTree(const std::string& root, const std::string& preferred)
        {
            std::error_code preferredEc;
            if (!preferred.empty()) {
                const fs::path folder(preferred);
                if (fs::is_directory(folder / ".cmake" / "api" / "v1" / "reply", preferredEc)) {
                    return { folder.generic_string(), true };
                }
                if (fs::is_regular_file(folder / "CMakeCache.txt", preferredEc)) {
                    return { folder.generic_string(), false };
                }
            }
            std::vector<fs::path> candidates;
            const fs::path base(root);
            candidates.push_back(base / "build-ninja");
            candidates.push_back(base / "build");
            std::error_code ec;
            for (const char* parent : { "out/build", "cmake-build-debug", "cmake-build-release" }) {
                const fs::path folder = base / parent;
                if (!fs::is_directory(folder, ec)) continue;
                if (std::string(parent) == "out/build") {
                    for (const auto& entry : fs::directory_iterator(folder, ec)) {
                        if (entry.is_directory(ec)) candidates.push_back(entry.path());
                    }
                } else {
                    candidates.push_back(folder);
                }
            }
            BuildTree configured;
            for (const fs::path& candidate : candidates) {
                if (fs::is_directory(candidate / ".cmake" / "api" / "v1" / "reply", ec)) {
                    return { candidate.generic_string(), true };
                }
                if (configured.dir.empty() && fs::is_regular_file(candidate / "CMakeCache.txt", ec)) {
                    configured = { candidate.generic_string(), false };
                }
            }
            return configured;
        }

        std::string& cacheFolderOverride()
        {
            static std::string folder;
            return folder;
        }

        std::string cachePathFor(const std::string& root)
        {
            const std::string local = newui::SpecialFolders::localAppData();
            if (cacheFolderOverride().empty() && local.empty()) return std::string();
            const std::size_t hash = std::hash<std::string>()(lowered(root));
            char name[32];
            std::snprintf(name, sizeof name, "%016llx.bin", static_cast<unsigned long long>(hash));
            const fs::path folder = cacheFolderOverride().empty() ? fs::u8path(local) / "codetools++" / "index" : fs::path(cacheFolderOverride());
            std::error_code ec;
            fs::create_directories(folder, ec);
            return ec ? std::string() : (folder / name).string();
        }

        // The index's side of the info view: symbol and problem counts, read from what is indexed now.
        void summarizeIndex(const cpptools::ProjectIndex& index, ProjectStats& stats)
        {
            std::size_t symbols = 0;
            for (const std::string& file : index.files()) symbols += index.symbolsIn(file).size();
            stats.symbols = symbols;
            stats.problemFiles.clear();
            stats.filesWithErrors = stats.filesWithWarnings = stats.filesWithUnresolvedIncludes = stats.unresolvedIncludes = 0;
            for (const std::string& file : index.files()) {
                const cpptools::ProjectIndex::Problems found = index.problemsIn(file);
                if (found.errors > 0 || found.warnings > 0 || found.unresolvedIncludes > 0) {
                    ProblemFile problem{ file, found.errors, found.warnings, found.unresolvedIncludes, {} };
                    for (const cpptools::IndexedDiagnostic& sample : found.samples) {
                        problem.samples.push_back({ sample.file, sample.line, sample.message });
                    }
                    stats.problemFiles.push_back(std::move(problem));
                }
                if (found.unresolvedIncludes > 0) {   // its other errors are most likely knock-on, so they count here
                    ++stats.filesWithUnresolvedIncludes;
                    stats.unresolvedIncludes += found.unresolvedIncludes;
                } else if (found.errors > 0) {
                    ++stats.filesWithErrors;
                } else if (found.warnings > 0) {
                    ++stats.filesWithWarnings;
                }
            }
        }

        // The files worth indexing: what the build compiles, or failing that whatever is under the root.
        std::vector<std::string> filesToIndex(const std::string& root, const cmakemodel::Model* model)
        {
            std::vector<std::string> files;
            std::error_code ec;
            if (model != nullptr) {
                for (const cmakemodel::Target& target : model->targets) {
                    if (target.kind == cmakemodel::ProductKind::Generated || isExternalTarget(target, *model)) continue;
                    for (const cmakemodel::SourceFile& source : model->allSources(target)) {
                        if (!isIndexedExtension(extensionOf(source.path))) continue;
                        const std::string path = isAbsolute(source.path) ? source.path : model->sourceDir + "/" + source.path;
                        if (fs::is_regular_file(path, ec)) files.push_back(path);
                    }
                }
                if (!files.empty()) {
                    // A target lists the headers it happens to name; the rest of the project's headers hold classes
                    // too (and the definitions of their methods live in the .cpp files above).
                    std::set<std::string> known;
                    for (const std::string& file : files) known.insert(lowered(cpptools::ProjectIndex::normalizePath(file)));
                    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                        const std::string name = it->path().filename().string();
                        std::error_code typeEc;
                        if (it->is_directory(typeEc)) {
                            if (name.empty() || name.front() == '.' || isSkippedExplorerFolder(name)) it.disable_recursion_pending();
                        } else if (isIndexedExtension(extensionOf(name)) && !isCppSourceExtension(extensionOf(name)) && files.size() < 20000) {
                            const std::string path = it->path().generic_string();
                            if (known.insert(lowered(cpptools::ProjectIndex::normalizePath(path))).second) files.push_back(path);
                        }
                    }
                    return files;
                }
            }
            for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
                const std::string name = it->path().filename().string();
                std::error_code typeEc;
                if (it->is_directory(typeEc)) {
                    if (name.empty() || name.front() == '.' || isSkippedExplorerFolder(name)) it.disable_recursion_pending();
                } else if (isIndexedExtension(extensionOf(name)) && files.size() < 20000) {
                    files.push_back(it->path().generic_string());
                }
            }
            return files;
        }

        // What the button at x of a program's row does.
        std::string runButtonTip(float x, float rowWidth)
        {
            if (x < ExplorerItem::runLeft(rowWidth) || x >= rowWidth - ExplorerItem::kEdgePad) return std::string();
            return x < ExplorerItem::addLeft(rowWidth) ? "Start Without Debugging" : "Start Debugging";
        }

        ExplorerMode modeFromName(const std::wstring& name)
        {
            const std::string n = lowered(wideToUtf8(name));
            if (n == "files") return ExplorerMode::Files;
            if (n == "products") return ExplorerMode::Products;
            if (n == "analysis") return ExplorerMode::Analysis;
            return ExplorerMode::Symbols;
        }
    }

    ProjectExplorer::ProjectExplorer(newui::View& host)
        : index_(std::make_shared<cpptools::ProjectIndex>()), products_(std::make_shared<FileProducts>()),
          alive_(std::make_shared<Alive>())
    {
        newui::RunLoop& loop = newui::RunLoop::current();
        loop_ = loop ? &loop : nullptr;

        newui::View* loadedView = newui::Bundle::instance().loadView("explorer");
        auto* sub = dynamic_cast<newui::SubView*>(loadedView);
        if (sub == nullptr) {
            if (loadedView != nullptr) {
                loadedView->destroy();
                delete loadedView;
            }
            logToDebugOut(L"ProjectExplorer: could not load explorer.newui");
            return;
        }
        sub->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        host.addChild(sub);
        view_ = sub;
        unsavedConnection_ = WorkspaceInfo::instance().onUnsavedChanged.add(this, &ProjectExplorer::handleUnsavedChanged);

        rootName_ = dynamic_cast<newui::Label*>(sub->findView("rootName"));
        rootPath_ = dynamic_cast<newui::Label*>(sub->findView("rootPath"));
        status_ = dynamic_cast<newui::Label*>(sub->findView("statusLabel"));
        filter_ = dynamic_cast<newui::TextField*>(sub->findView("filterInput"));
        infoButton_ = dynamic_cast<newui::Button*>(sub->findView("infoButton"));
        // Fluent chrome is painted from the role colors, so the host's palette reaches it as it is; the uxtheme parts
        // these start with are bitmaps that newui can only invert for a dark panel.
        if (filter_ != nullptr) {
            auto style = std::make_unique<newui::FluentEditStyle>();
            style->setFont(filter_->style().font());
            filter_->setStyle(std::move(style));
        }
        if (infoButton_ != nullptr) {
            auto style = std::make_unique<newui::FluentButtonStyle>();
            style->setFont(newui::FontManager::getSystemFont(newui::SystemUIFont::Message));   // else its text is not drawn
            infoButton_->setStyle(std::move(style));
        }
        auto* modeHost = dynamic_cast<newui::SubView*>(sub->findView("modeHost"));
        auto* analysisHost = dynamic_cast<newui::SubView*>(sub->findView("analysisHost"));
        auto* includeViewHost = dynamic_cast<newui::SubView*>(sub->findView("includeViewHost"));
        auto* macroScopeHost = dynamic_cast<newui::SubView*>(sub->findView("macroScopeHost"));
        auto* cardHost = dynamic_cast<newui::SubView*>(sub->findView("cardHost"));
        auto* treeHost = dynamic_cast<newui::SubView*>(sub->findView("treeHost"));
        auto* configHost = dynamic_cast<newui::SubView*>(sub->findView("configHost"));
        if (rootName_ == nullptr || rootPath_ == nullptr || status_ == nullptr || filter_ == nullptr || infoButton_ == nullptr ||
            modeHost == nullptr || analysisHost == nullptr || includeViewHost == nullptr || macroScopeHost == nullptr || configHost == nullptr ||
            cardHost == nullptr || treeHost == nullptr) {
            logToDebugOut(L"ProjectExplorer: explorer.newui is missing a named view");
            view_ = nullptr;
            return;
        }

        // The mode switch: a custom control, so built here rather than loaded.
        modeControl_ = new newui::SegmentedControl();
        modeControl_->setName("explorerModes");
        modeControl_->setVisible(true);
        modeControl_->setSegments({ "Files", "Symbols", "Products", "Analysis" });
        modeControl_->setDesiredSize(modeControl_->naturalSize());   // it never sizes itself
        modeHost->addChild(modeControl_);

        // Analysis's sub-tabs, and Includes' two views; each row shows only when it applies.
        analysisControl_ = new newui::SegmentedControl();
        analysisControl_->setName("analysisTabs");
        analysisControl_->setVisible(true);
        analysisControl_->setSegments({ "Includes", "Macros", "Templates" });
        analysisControl_->setDesiredSize(analysisControl_->naturalSize());
        analysisHost->addChild(analysisControl_);
        includeViewControl_ = new newui::SegmentedControl();
        includeViewControl_->setName("includeViews");
        includeViewControl_->setVisible(true);
        includeViewControl_->setSegments({ "Impact", "Per file" });
        includeViewControl_->setDesiredSize(includeViewControl_->naturalSize());
        includeViewHost->addChild(includeViewControl_);
        macroScopeControl_ = new newui::SegmentedControl();
        macroScopeControl_->setName("macroScope");
        macroScopeControl_->setVisible(true);
        macroScopeControl_->setSegments({ "This file", "Folder" });
        macroScopeControl_->setDesiredSize(macroScopeControl_->naturalSize());
        macroScopeHost->addChild(macroScopeControl_);
        macroScopeHost_ = macroScopeHost;
        configControl_ = new newui::SegmentedControl();
        configControl_->setName("codeSizeConfig");
        configControl_->setVisible(true);
        configHost->addChild(configControl_);
        configHost_ = configHost;

        // The detail pane under the tree: what the selected row has to say (an expansion's steps).
        cardTitle_ = new newui::Label();
        cardTitle_->setName("cardTitle");
        cardTitle_->setVisible(true);
        cardTitle_->setDesiredSize(newui::Size(1.0f, 20.0f));
        cardHost->addChild(cardTitle_);
        cardGraph_ = new newui::Button();
        cardGraph_->setName("cardGraph");
        cardGraph_->setText("Open include graph");
        cardGraph_->setVisible(false);
        cardGraph_->setDesiredSize(newui::Size(1.0f, 28.0f));
        cardHost->addChild(cardGraph_);
        cardSteps_ = new newui::SegmentedControl();
        cardSteps_->setName("cardSteps");
        cardSteps_->setVisible(false);
        cardSteps_->setSegments({ "0" });
        cardSteps_->setDesiredSize(cardSteps_->naturalSize());
        cardHost->addChild(cardSteps_);
        cardText_ = new newui::TextControl();
        cardText_->setName("cardText");
        cardText_->setVisible(true);
        cardText_->inputTraits().setReadOnly(true);
        cardText_->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        cardHost->addChild(cardText_);
        cardWarning_ = new newui::Label();
        cardWarning_->setName("cardWarning");
        cardWarning_->setVisible(false);
        cardWarning_->setDesiredSize(newui::Size(1.0f, 32.0f));
        cardHost->addChild(cardWarning_);
        cardHost_ = cardHost;

        analysisHost_ = analysisHost;
        includeViewHost_ = includeViewHost;

        // A thin progress bar above the tree: sweeps while CMake is read, fills while files are indexed.
        progress_ = new newui::Progress();
        progress_->setName("explorerProgress");
        progress_->setVisible(true);
        progress_->setDesiredSize(newui::Size(1.0f, 6.0f));
        treeHost->addChild(progress_);

        // The tree, in a scroll view - same shape as DirectoryTree.
        auto* scroll = new newui::ScrollView();
        scroll->setName("explorerScroll");
        scroll->setVisible(true);
        scroll->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
        treeHost->addChild(scroll);
        if (scroll->vBar() != nullptr) scroll->vBar()->useFluentStyle(true);
        if (scroll->hBar() != nullptr) scroll->hBar()->useFluentStyle(true);
        tree_ = new newui::TreeView();
        tree_->setName("explorerTree");
        tree_->setVisible(true);
        tree_->setController(new ExplorerController());   // makes the rows and names their icons
        auto model = std::make_unique<ExplorerTreeModel>();
        model_ = model.get();
        tree_->setModel(model.release());
        scroll->addChild(tree_);

        modeConnection_ = modeControl_->onSelectionChanged.add(this, &ProjectExplorer::handleModeChanged);
        analysisConnection_ = analysisControl_->onSelectionChanged.add(this, &ProjectExplorer::handleAnalysisTabChanged);
        includeViewConnection_ = includeViewControl_->onSelectionChanged.add(this, &ProjectExplorer::handleIncludeViewChanged);
        macroScopeConnection_ = macroScopeControl_->onSelectionChanged.add(this, &ProjectExplorer::handleMacroScopeChanged);
        configConnection_ = configControl_->onSelectionChanged.add(this, &ProjectExplorer::handleConfigChanged);
        cardStepConnection_ = cardSteps_->onSelectionChanged.add(this, &ProjectExplorer::handleCardStepChanged);
        cardGraphConnection_ = cardGraph_->onClick.add([this](newui::Control&) {
            openIncludeGraph();
            return newui::SyncReturn::Handled;
        });
        tree_->onSelectionChanged.add(this, &ProjectExplorer::handleSelectionChanged);
        tree_->onMouseDblClick.add(this, &ProjectExplorer::handleDoubleClick);
        tree_->onMouseDown.add(this, &ProjectExplorer::handleTreeMouseDown);
        tree_->controller().onDataChanged.add(this, &ProjectExplorer::handleTreeDataChanged);
        ownProject_ = sub->createOwned<ProjectModel>();
        setProjectModel(nullptr);
        // The "+" of a Products row, a program's Run and Debug; the press leaves the selection as it is.
        addPressed_ = tree_->onRowPressed.add([this](newui::TreeView&, const std::vector<std::size_t>& path, const newui::Point& at, std::uint32_t, bool& claimed) {
            const ExplorerNode* node = model_->nodeAt(path);
            const std::optional<newui::Rect> row = tree_->rectForPath(path);
            if (node != nullptr && node->runButtons && row && loop_ != nullptr && at.x >= ExplorerItem::runLeft(row->width()) &&
                at.x < row->width() - ExplorerItem::kEdgePad) {
                claimed = true;
                rowTooltip_.hide();
                const ProductAction action = at.x < ExplorerItem::addLeft(row->width()) ? ProductAction::Run : ProductAction::Debug;
                loop_->post(this, [this, target = node->text, action]() { onRunProduct(*this, target, action); });
                return newui::SyncReturn::Handled;
            }
            if (node == nullptr || node->add == nullptr || !row || loop_ == nullptr || at.x < ExplorerItem::addLeft(row->width())) {
                return newui::SyncReturn::Ignored;
            }
            claimed = true;
            rowTooltip_.hide();
            loop_->post(this, [this, where = *node->add]() { addAt(where); });   // after the press, whose tail takes the focus
            return newui::SyncReturn::Handled;
        });

        // The class view: the published model, and the Symbols chips (explorer.newui).
        classView_ = sub->createOwned<ClassViewModel>();
        classView_->setFollowsCaret(followCaret_);
        wantedConnection_ = classView_->onWanted.add([this](ClassViewModel&) {
            refreshClassesIfWanted();
            return newui::SyncReturn::Handled;
        });
        // A class edit's diagnostics (CL-3a): the member rows show them, so the Symbols trees are made again.
        problemsConnection_ = classView_->onProblemsChanged.add([this](ClassViewModel&) {
            for (auto it = treeCache_.begin(); it != treeCache_.end();) {
                it = it->first.rfind("symbols|", 0) == 0 ? treeCache_.erase(it) : std::next(it);
            }
            if (mode_ == ExplorerMode::Symbols) rebuild();
            return newui::SyncReturn::Handled;
        });
        // Their messages on hover.
        hoverConnection_ = tree_->onMouseMove.add([this](newui::View&, const newui::Point& point, std::uint32_t, std::uint32_t) {
            const newui::TreeController& rows = tree_->controller();
            const std::size_t row = point.y >= 0.0f ? rows.indexAt(point.y) : rows.visibleCount();
            const ExplorerNode* node = row < rows.visibleCount() ? model_->nodeAt(rows.pathAt(row)) : nullptr;
            const std::optional<newui::Rect> at = node != nullptr && (node->add != nullptr || node->runButtons) ? tree_->rectForPath(rows.pathAt(row))
                                                                                                                 : std::nullopt;
            const std::string tip = at && node->runButtons ? runButtonTip(point.x - at->left(), at->width())
                                  : at && point.x - at->left() >= ExplorerItem::addLeft(at->width()) ? "Add to " + node->text
                                  : node != nullptr ? node->problems : std::string();
            if (tip.empty() || draft_ || tree_->rootView() == nullptr) {
                rowTooltip_.hide();
                return newui::SyncReturn::Ignored;
            }
            const newui::Point screen = tree_->localToScreen(newui::Point(point.x, point.y + kTooltipOffset));
            rowTooltip_.show(newui::win32::toHWND(tree_->rootView()->windowHandle()), long(screen.x), long(screen.y), utf8ToWide(tip));
            return newui::SyncReturn::Ignored;
        });
        undoKeyConnection_ = tree_->onKeyDown.add([this](newui::View&, std::uint32_t keys, int, int, std::uint32_t vk) {
            if (mode_ == ExplorerMode::Symbols && memberKey(keys, vk)) {
                return newui::SyncReturn::Handled;
            }
            if (mode_ != ExplorerMode::Symbols || vk != newui::vkLetterZ || (keys & newui::kmCtrl) == 0 || (keys & newui::kmShift) != 0) {
                return newui::SyncReturn::Ignored;
            }
            loop_->post(this, [this]() { onUndoClassEdit(*this); });   // the undo may close tabs
            return newui::SyncReturn::Handled;
        });
        leaveConnection_ = tree_->onMouseLeft.add([this](newui::View&, const newui::Point&, std::uint32_t, std::uint32_t) {
            rowTooltip_.hide();
            return newui::SyncReturn::Ignored;
        });
        // A class row dragged out (onto a diagram) carries its qualified name.
        auto dragSource = std::make_unique<newui::DropSource>();
        dragSource->onProvideText.add([this](newui::DropSource&, std::u16string& text) {
            const std::optional<std::vector<std::size_t>> selected = tree_->selectedPath();
            const ExplorerNode* node = selected.has_value() && mode_ == ExplorerMode::Symbols ? model_->nodeAt(*selected) : nullptr;
            const bool classRow = node != nullptr && !node->symbolId.empty() &&
                                  (node->kind == ExplorerNode::Kind::Class || node->kind == ExplorerNode::Kind::Struct);
            // A member row: its class and its id, for a drop on another section or member (an edit).
            MemberMenuPlace place;
            if (!classRow && node != nullptr && memberPlaceAt(*selected, place) && !place.memberId.empty()) {
                text = newui::utf8ToUtf16(std::string(kMemberDragPrefix) + place.classId + "\n" + place.memberId);
                return newui::SyncReturn::Handled;
            }
            const classmodel::Type* type = classRow ? classView_->snapshot()->find(node->symbolId) : nullptr;
            if (type == nullptr) return newui::SyncReturn::Ignored;
            text = newui::utf8ToUtf16(type->qualifiedName);
            return newui::SyncReturn::Handled;
        });
        tree_->setDragSource(std::move(dragSource));
        auto dropTarget = std::make_unique<newui::DropTarget>();
        dropTarget->onTextDragOver.add([this](newui::DropTarget&, const std::u16string& text, const newui::Point& at, newui::DropEffect& effect) {
            const std::string dragged = newui::utf16ToUtf8(text);
            const newui::TreeController& rows = tree_->controller();
            const std::size_t row = at.y >= 0.0f ? rows.indexAt(at.y) : rows.visibleCount();
            MemberMenuPlace place;
            const bool member = mode_ == ExplorerMode::Symbols && dragged.rfind(kMemberDragPrefix, 0) == 0;
            if (!member || row >= rows.visibleCount() || !memberPlaceAt(rows.pathAt(row), place) ||
                dragged.find(place.classId + "\n") != std::string(kMemberDragPrefix).size()) {
                effect = newui::DropEffect::None;
            } else {
                effect = newui::DropEffect::Move;
            }
            return newui::SyncReturn::Handled;
        });
        dropTarget->onTextDroppedAt.add([this](newui::DropTarget&, const std::u16string& text, const newui::Point& at) {
            const bool shift = ::GetKeyState(VK_SHIFT) < 0;
            loop_->post(this, [this, text = newui::toWideString(text), at, shift]() { dropMember(text, at, shift); });   // after the OLE drag returns
            return newui::SyncReturn::Handled;
        });
        tree_->setDropTarget(std::move(dropTarget));
        symbolsChips_ = sub->findView("symbolsChips");
        chipClassesOnly_ = dynamic_cast<newui::Button*>(sub->findView("chipClassesOnly"));
        chipNonPublic_ = dynamic_cast<newui::Button*>(sub->findView("chipNonPublic"));
        chipInherited_ = dynamic_cast<newui::Button*>(sub->findView("chipInherited"));
        chipFollowCaret_ = dynamic_cast<newui::Button*>(sub->findView("chipFollowCaret"));
        for (newui::Button* chip : { chipClassesOnly_, chipNonPublic_, chipInherited_, chipFollowCaret_ }) {
            if (chip == nullptr) continue;
            auto style = std::make_unique<newui::FluentButtonStyle>();
            style->setFont(newui::FontManager::getSystemFont(newui::SystemUIFont::Message));
            chip->setStyle(std::move(style));
            chip->onCheckedChanged.add(this, &ProjectExplorer::handleChip);
        }
        if (chipClassesOnly_ != nullptr) symbolsOptions_.classesOnly = chipClassesOnly_->isChecked();
        if (chipNonPublic_ != nullptr) symbolsOptions_.nonPublic = chipNonPublic_->isChecked();
        if (chipInherited_ != nullptr) symbolsOptions_.inherited = chipInherited_->isChecked();
        if (chipFollowCaret_ != nullptr) followCaret_ = chipFollowCaret_->isChecked();
        infoButton_->onCheckedChanged.add(this, &ProjectExplorer::handleInfoToggled);
        filter_->model().onChanged.add([this, alive = alive_](newui::Model&) {
            if (alive->alive.load()) scheduleRebuild();
            return newui::SyncReturn::Ignored;
        });

        mode_ = modeFromName(Settings::instance().getString(Settings::kExplorerDefaultView));
        modeControl_->setSelectedIndex(static_cast<std::size_t>(mode_));
        showAnalysisControls();
        setRoot(std::string());
    }

    ProjectExplorer::~ProjectExplorer()
    {
        alive_->alive.store(false);
        if (loop_ != nullptr) loop_->cancelPosts(this);
        if (view_ != nullptr) WorkspaceInfo::instance().onUnsavedChanged.remove(unsavedConnection_);
        watcher_.reset();   // stops its workers before anything they post can go stale
        stopWork();
        stopProgressSweep();
        if (loop_ != nullptr && filterTimer_ != newui::RunLoop::kInvalidTimerHandle) {
            loop_->cancelDelayed(filterTimer_);
        }
        if (loop_ != nullptr && caretTimer_ != newui::RunLoop::kInvalidTimerHandle) loop_->cancelDelayed(caretTimer_);
        if (loop_ != nullptr && bufferTimer_ != newui::RunLoop::kInvalidTimerHandle) loop_->cancelDelayed(bufferTimer_);
        if (tree_ != nullptr) tree_->setDragSource(nullptr);   // its handler reads this explorer
        if (tree_ != nullptr) {
            tree_->setDropTarget(nullptr);
        }
        wantedConnection_ = newui::ScopedConnection();
        problemsConnection_ = newui::ScopedConnection();
        hoverConnection_ = newui::ScopedConnection();
        undoKeyConnection_ = newui::ScopedConnection();
        leaveConnection_ = newui::ScopedConnection();
        projectChanged_ = newui::ScopedConnection();
        projectFreeing_ = newui::ScopedConnection();
        addPressed_ = newui::ScopedConnection();
        rowTooltip_.hide();
        if (modeControl_ != nullptr) {
            modeControl_->onSelectionChanged.remove(modeConnection_);
        }
        if (analysisControl_ != nullptr) analysisControl_->onSelectionChanged.remove(analysisConnection_);
        if (includeViewControl_ != nullptr) includeViewControl_->onSelectionChanged.remove(includeViewConnection_);
        if (macroScopeControl_ != nullptr) macroScopeControl_->onSelectionChanged.remove(macroScopeConnection_);
        if (configControl_ != nullptr) configControl_->onSelectionChanged.remove(configConnection_);
        if (cardSteps_ != nullptr) cardSteps_->onSelectionChanged.remove(cardStepConnection_);
        if (cardGraph_ != nullptr) cardGraph_->onClick.remove(cardGraphConnection_);
        stopMacroWork();
        stopTemplateWork();
        joinRetiredWorkers(false);
        stopSymbolsWork();
    }

    newui::SyncReturn ProjectExplorer::handleUnsavedChanged(WorkspaceInfo& /*sender*/)
    {
        // Edited buffers, every open one: their classes follow after a pause in typing (the Symbols worker parses each
        // that changed). When a buffer is saved or closed its file is read again.
        const std::map<std::string, std::shared_ptr<const std::string>> buffers = WorkspaceInfo::instance().unsavedTexts();
        bool classesChanged = false;
        // A C++ file made in the folder and not saved yet (Add Class, CL-3d) is read from its buffer too.
        const auto newFile = [this](const std::string& path) {
            std::error_code ec;
            const std::string folder = lowered(fs::u8path(root_).generic_u8string()) + "/";
            return !root_.empty() && isIndexedExtension(extensionOf(path)) && lowered(fs::u8path(path).generic_u8string()).rfind(folder, 0) == 0 &&
                   !fs::exists(fs::u8path(path), ec);
        };
        for (const auto& buffer : buffers) {
            auto was = lastBuffers_.find(buffer.first);
            if ((was == lastBuffers_.end() || was->second != buffer.second) && (index_->hasFile(buffer.first) || newFile(buffer.first))) {
                classBuffers_[buffer.first] = buffer.second;
                classesChanged = true;
            }
        }
        for (const auto& was : lastBuffers_) {
            if (buffers.count(was.first) == 0 && index_->hasFile(was.first)) {
                classBuffers_[was.first] = nullptr;
                classesChanged = true;
            }
        }
        lastBuffers_ = buffers;
        if (classesChanged && classesWanted() && loop_ != nullptr) {
            if (bufferTimer_ != newui::RunLoop::kInvalidTimerHandle) loop_->cancelDelayed(bufferTimer_);
            bufferTimer_ = loop_->postDelayed(std::chrono::milliseconds(kBufferPauseMs), [this, alive = alive_]() {
                if (alive->alive.load()) {
                    bufferTimer_ = newui::RunLoop::kInvalidTimerHandle;
                    rebuild();   // the pending buffer makes the Symbols tree be built again
                    refreshClassesIfWanted();
                }
                return true;
            });
        }

        // Typing in the active file: redo what the Macros / Templates tab shows, from the text now in the editor.
        if (mode_ != ExplorerMode::Analysis || showInfo_ || !followsActiveFile()) return newui::SyncReturn::Ignored;
        AnalysisTarget target;
        std::string message;
        if (!analysisTarget(analysisTab_ == AnalysisTab::Macros ? "macros" : "templates", target, message)) return newui::SyncReturn::Ignored;
        const std::string& shown = analysisTab_ == AnalysisTab::Macros ? macroKey_ : templateKey_;
        if (target.key != shown) rebuild();
        return newui::SyncReturn::Handled;
    }

    std::wstring ProjectExplorer::filter() const
    {
        return filter_ != nullptr ? newui::toWideString(filter_->text()) : std::wstring();
    }

    std::string ProjectExplorer::statusText() const { return status_text_; }
    std::string ProjectExplorer::rootName() const { return rootName_ != nullptr ? rootName_->text() : std::string(); }
    std::string ProjectExplorer::rootPath() const { return rootPath_ != nullptr ? rootPath_->text() : std::string(); }

    void ProjectExplorer::setStatus(const std::string& text)
    {
        status_text_ = text;
        if (status_ != nullptr) status_->setText(text);
    }

    void ProjectExplorer::stopProgressSweep()
    {
        if (loop_ != nullptr && progressTimer_ != newui::RunLoop::kInvalidTimerHandle) {
            loop_->cancelDelayed(progressTimer_);
        }
        progressTimer_ = newui::RunLoop::kInvalidTimerHandle;
    }

    void ProjectExplorer::setProgress(float progress)
    {
        if (progress_ == nullptr) return;
        if (progress != Found::kBusy) {
            stopProgressSweep();
            progress_->setValue(progress);
            return;
        }
        if (progressTimer_ != newui::RunLoop::kInvalidTimerHandle || loop_ == nullptr) return;
        progressTimer_ = loop_->postDelayed(std::chrono::milliseconds(30), [this, alive = alive_]() {
            if (!alive->alive.load()) return false;
            progressPhase_ += 0.08f;
            progress_->setValue(0.5f + 0.5f * std::sin(progressPhase_));
            return false;   // repeats until stopProgressSweep(), as CppEditor's load animation does
        });
    }

    void ProjectExplorer::setRoot(const std::string& folder)
    {
        if (!loaded()) return;
        stopWork();
        watcher_.reset();
        pendingReplyDir_.clear();
        stopSymbolsWork();
        dropTrees();
        replyDir_.clear();
        replyWatch_ = newui::FileWatcher::kInvalidWatch;
        loadedReplyIndex_.clear();
        treeViewKey_.clear();
        loading_ = false;
        refreshFull_ = false;
        refreshModified_.clear();
        setProgress(0.0f);
        root_ = folder;
        cmake_.reset();
        dropDraft();
        project_->clear();
        products_ = std::make_shared<FileProducts>();
        problems_.reset();
        includeGraph_.reset();
        WorkspaceInfo::instance().setCompileSettings(nullptr);   // the last folder's targets say nothing about this one
        buildDir_.clear();
        preferredBuildDir_.clear();   // the last folder's
        loadedTreeKey_.clear();
        note_.clear();
        stats_ = ProjectStats();
        stats_.root = folder;
        index_ = std::make_shared<cpptools::ProjectIndex>();
        newClassWork();

        fs::path path(folder);
        path.make_preferred();   // backslashes on Windows, as the user knows the path
        rootName_->setText(folder.empty() ? std::string() : (path.filename().empty() ? path.string() : path.filename().string()));
        rootPath_->setText(folder.empty() ? std::string() : path.string());
        setStatus(folder.empty() ? "No folder or solution is open." : "Reading the project...");
        rebuild();
        if (!folder.empty()) startWork();
    }

    void ProjectExplorer::setBuildDir(const std::string& folder)
    {
        preferredBuildDir_ = folder;
        if (!loaded() || root_.empty()) {
            return;
        }
        const BuildTree tree = findBuildTree(root_, preferredBuildDir_);
        const bool otherTree = tree.key() != loadedTreeKey_;
        // A load in progress rewrites CMake's description itself, so only another tree interrupts it.
        const bool described = !loading_ && tree.hasReply && latestReplyIndex(tree.dir + "/.cmake/api/v1") != loadedReplyIndex_;
        if (otherTree || described) {
            refresh(true, {});
        }
    }

    void ProjectExplorer::setMode(ExplorerMode mode)
    {
        const bool controlRebuilds = modeControl_ != nullptr && modeControl_->selectedIndex() != static_cast<std::size_t>(mode);
        mode_ = mode;
        if (modeControl_ != nullptr) modeControl_->setSelectedIndex(static_cast<std::size_t>(mode));
        showAnalysisControls();
        if (!controlRebuilds) rebuild();   // otherwise handleModeChanged() just did
    }

    void ProjectExplorer::setAnalysisTab(AnalysisTab tab)
    {
        analysisTab_ = tab;
        if (analysisControl_ != nullptr) analysisControl_->setSelectedIndex(static_cast<std::size_t>(tab));
        showAnalysisControls();
        rebuild();
    }

    void ProjectExplorer::setIncludeView(IncludeView view)
    {
        includeView_ = view;
        if (includeViewControl_ != nullptr) includeViewControl_->setSelectedIndex(static_cast<std::size_t>(view));
        rebuild();
    }

    void ProjectExplorer::showAnalysisControls()
    {
        const bool analysis = mode_ == ExplorerMode::Analysis;
        if (analysisHost_ != nullptr) analysisHost_->setVisible(analysis);
        if (includeViewHost_ != nullptr) includeViewHost_->setVisible(analysis && analysisTab_ == AnalysisTab::Includes);
        if (macroScopeHost_ != nullptr) macroScopeHost_->setVisible(analysis && (analysisTab_ == AnalysisTab::Macros || analysisTab_ == AnalysisTab::Templates));
        if (configHost_ != nullptr) configHost_->setVisible(analysis && analysisTab_ == AnalysisTab::Templates && configChoices_.size() > 1);
        showSymbolsChips();
    }

    // The selector lists every configuration with an object file for any of the files, and only shows when there is a choice.
    void ProjectExplorer::updateConfigChoices(const std::vector<TemplateFile>& files)
    {
        std::set<std::string> all;
        for (const TemplateFile& file : files) {
            all.insert(file.object.built.begin(), file.object.built.end());
        }
        std::vector<std::string> choices(all.begin(), all.end());
        if (choices == configChoices_) {
            return;
        }
        configChoices_ = std::move(choices);
        if (configControl_ != nullptr) {
            configControl_->setSegments(configChoices_);
            configControl_->setDesiredSize(configControl_->naturalSize());
            const std::string shown = !pinnedConfiguration_.empty() ? pinnedConfiguration_ : cmake_ != nullptr ? cmake_->configuration : std::string();
            auto at = std::find(configChoices_.begin(), configChoices_.end(), shown);
            if (at != configChoices_.end()) {
                configControl_->setSelectedIndex(static_cast<std::size_t>(at - configChoices_.begin()));
            }
        }
        showAnalysisControls();
    }

    newui::SyncReturn ProjectExplorer::handleConfigChanged(newui::SegmentedControl& sender)
    {
        const std::size_t index = sender.selectedIndex();
        if (index >= configChoices_.size() || configChoices_[index] == pinnedConfiguration_) {
            return newui::SyncReturn::Handled;
        }
        pinnedConfiguration_ = configChoices_[index];
        templateKey_.clear();   // the sizes come from other object files now
        if (!showInfo_) rebuild();
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn ProjectExplorer::handleAnalysisTabChanged(newui::SegmentedControl& sender)
    {
        analysisTab_ = static_cast<AnalysisTab>(sender.selectedIndex());
        showAnalysisControls();
        if (!showInfo_) rebuild();
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn ProjectExplorer::handleIncludeViewChanged(newui::SegmentedControl& sender)
    {
        includeView_ = static_cast<IncludeView>(sender.selectedIndex());
        if (!showInfo_) rebuild();
        return newui::SyncReturn::Handled;
    }

    void ProjectExplorer::setFilter(const std::wstring& text)
    {
        if (filter_ == nullptr) return;
        filter_->setText(newui::fromWide(text));
        if (loop_ != nullptr && filterTimer_ != newui::RunLoop::kInvalidTimerHandle) {
            loop_->cancelDelayed(filterTimer_);
            filterTimer_ = newui::RunLoop::kInvalidTimerHandle;
        }
        rebuild();
    }

    newui::SyncReturn ProjectExplorer::handleModeChanged(newui::SegmentedControl& sender)
    {
        mode_ = static_cast<ExplorerMode>(sender.selectedIndex());
        showAnalysisControls();
        if (showInfo_) {
            setInfoShown(false);   // rebuilds
        } else {
            rebuild();
        }
        return newui::SyncReturn::Handled;
    }

    void ProjectExplorer::setInfoShown(bool shown)
    {
        if (infoButton_ == nullptr || shown == showInfo_) return;
        infoButton_->setChecked(shown);   // handleInfoToggled does the rest
    }

    newui::SyncReturn ProjectExplorer::handleInfoToggled(newui::Button& sender)
    {
        showInfo_ = sender.isChecked();
        showSymbolsChips();
        rebuild();
        return newui::SyncReturn::Handled;
    }

    void ProjectExplorer::scheduleRebuild()
    {
        // A pause in typing, not every keystroke: the Files search reads the disk.
        if (loop_ == nullptr) {
            rebuild();
            return;
        }
        if (filterTimer_ != newui::RunLoop::kInvalidTimerHandle) {
            loop_->cancelDelayed(filterTimer_);
        }
        filterTimer_ = loop_->postDelayed(std::chrono::milliseconds(150), [this, alive = alive_]() {
            if (alive->alive.load()) {
                filterTimer_ = newui::RunLoop::kInvalidTimerHandle;
                rebuild();
            }
            return true;
        });
    }

    // The tree's open rows and its selection as names from the top, and where the open ones were by position:
    // positions mean nothing once the rows are rebuilt, so those are closed and the names are looked up afresh.
    struct ProjectExplorer::TreeState
    {
        std::vector<std::vector<std::string>> expandedNames;   // parents before children
        std::vector<std::vector<std::size_t>> expandedPaths;
        std::vector<std::string> selectedNames;
    };

    ProjectExplorer::TreeState ProjectExplorer::saveTreeState()
    {
        TreeState state;
        if (model_ == nullptr || tree_ == nullptr) return state;
        newui::TreeController& controller = tree_->controller();
        std::function<void(const std::vector<std::size_t>&, const std::vector<std::string>&)> walk =
            [&](const std::vector<std::size_t>& parent, const std::vector<std::string>& parentNames) {
                const std::size_t count = model_->childCount(parent);
                for (std::size_t i = 0; i < count; ++i) {
                    std::vector<std::size_t> path = parent;
                    path.push_back(i);
                    if (!controller.isExpanded(path)) continue;
                    const ExplorerNode* node = model_->nodeAt(path);
                    if (node == nullptr) continue;
                    std::vector<std::string> names = parentNames;
                    names.push_back(node->text);
                    state.expandedNames.push_back(names);
                    state.expandedPaths.push_back(path);
                    walk(path, names);
                }
            };
        walk({}, {});
        if (auto selected = tree_->selectedPath()) {
            std::vector<std::size_t> path;
            for (std::size_t index : *selected) {
                path.push_back(index);
                const ExplorerNode* node = model_->nodeAt(path);
                if (node == nullptr) {
                    state.selectedNames.clear();
                    break;
                }
                state.selectedNames.push_back(node->text);
            }
        }
        return state;
    }

    void ProjectExplorer::restoreTreeState(const TreeState& state, bool sameView)
    {
        if (model_ == nullptr || tree_ == nullptr || !sameView) return;
        newui::TreeController& controller = tree_->controller();
        // The path of the row named `names` from the top, if the tree still has it.
        auto find = [&](const std::vector<std::string>& names, std::vector<std::size_t>& path) {
            path.clear();
            for (const std::string& name : names) {
                const std::size_t count = model_->childCount(path);
                bool found = false;
                for (std::size_t i = 0; i < count && !found; ++i) {
                    path.push_back(i);
                    const ExplorerNode* node = model_->nodeAt(path);
                    if (node != nullptr && node->text == name) found = true;
                    else path.pop_back();
                }
                if (!found) return false;
            }
            return true;
        };
        std::vector<std::size_t> path;
        for (const std::vector<std::string>& names : state.expandedNames) {
            if (find(names, path)) controller.setExpanded(path, true);
        }
        if (!state.selectedNames.empty() && find(state.selectedNames, path)) tree_->setSelectedPath(path);
    }

    void ProjectExplorer::rebuild()
    {
        if (model_ == nullptr) return;
        if (draft_ && (mode_ != ExplorerMode::Products || showInfo_ || !filter().empty())) {
            draft_.reset();   // its row is not in this view
            inline_->cancel();
        }
        StallLog stall("rebuild(mode " + std::to_string(static_cast<int>(mode_)) + ")");
        const std::string viewKey = std::to_string(static_cast<int>(mode_)) + "|" + wideToUtf8(filter()) + (showInfo_ ? "|info" : "");
        const bool sameView = viewKey == treeViewKey_;
        std::optional<ExplorerNode> built = buildTree(sameView);
        if (!built.has_value()) return;   // the tree on show stays until the new one is built
        showCard(nullptr);   // the rows it described are about to go
        const TreeState state = saveTreeState();
        for (const std::vector<std::size_t>& path : state.expandedPaths) tree_->controller().setExpanded(path, false);
        model_->setRoot(std::move(*built));
        if (showInfo_ && !root_.empty()) {
            for (std::size_t i = 0; i < 4; ++i) tree_->controller().setExpanded({ i }, true);   // its groups, open
        }
        restoreTreeState(state, sameView);
        treeViewKey_ = viewKey;
        if (draft_ && inline_->editing()) {
            if (const std::optional<newui::Rect> row = draftRect()) inline_->moveTo(*row);
            else dropDraft();
        }
    }

    std::optional<ExplorerNode> ProjectExplorer::buildTree(bool sameView)
    {
        if (showInfo_ && !root_.empty()) return buildStatsTree(stats_);
        const std::string text = wideToUtf8(filter());
        ExplorerNode top;
        switch (mode_) {
            case ExplorerMode::Files:
                if (root_.empty()) {
                    top = buildMessageTree("Open a folder or solution.");
                } else if (text.empty()) {
                    std::shared_ptr<FileProducts> products = products_;
                    top = buildFilesTree(root_, [products](const std::string& path, bool isDirectory) -> std::string {
                        if (isDirectory || !products->known) return std::string();
                        const std::string ext = extensionOf(path);
                        if (!isIndexedExtension(ext)) return std::string();
                        auto it = products->byPath.find(lowered(cpptools::ProjectIndex::normalizePath(path)));
                        if (it == products->byPath.end()) return isCppSourceExtension(ext) ? "not built" : std::string();
                        return it->second.front() + (it->second.size() > 1 ? " +" + std::to_string(it->second.size() - 1) : std::string());
                    }, [problems = problems_](const std::string& path, bool) {
                        if (problems == nullptr) return ExplorerNode::Badge::None;
                        auto it = problems->worst.find(lowered(cpptools::ProjectIndex::normalizePath(path)));
                        return it == problems->worst.end() ? ExplorerNode::Badge::None : it->second;
                    });
                } else {
                    top = buildFileSearch(root_, text);
                }
                break;
            case ExplorerMode::Symbols:
                if (root_.empty()) {
                    top = buildMessageTree("Open a folder or solution.");
                } else {
                    const std::shared_ptr<const ExplorerNode> symbols = symbolsTree(text);
                    if (symbols != nullptr) {
                        top = *symbols;
                        if (!typesNote_.empty() && text.empty()) {
                            ExplorerNode note = buildMessageTree(typesNote_).children.front();
                            if (top.children.size() == 1 && top.children.front().kind == ExplorerNode::Kind::Note) {
                                top.children.front() = std::move(note);   // instead of "Nothing is indexed yet."
                            } else {
                                top.children.insert(top.children.begin(), std::move(note));
                            }
                        }
                    }
                    else if (sameView) return std::nullopt;
                    else top = buildMessageTree(loading_ ? "Reading the project; symbols appear when indexing is done." : "Reading the symbols...");
                }
                break;
            case ExplorerMode::Products:
                if (project_->description() != nullptr) {
                    ProductsTreeOptions options;
                    options.canAdd = !onAddToProject.empty();
                    options.canRun = !onRunProduct.empty();
                    options.draft = draft_ ? &*draft_ : nullptr;
                    options.pending = project_->pending() ? &*project_->pending() : nullptr;
                    top = buildProductsTree(*project_->description(), text, options);
                } else {
                    const std::string message = project_->message();
                    top = buildMessageTree(root_.empty() ? "Open a folder or solution."
                                         : !message.empty() ? message
                                         : note_.empty() ? "Reading the CMake build tree..." : note_);
                }
                break;
            case ExplorerMode::Analysis:
                top = buildAnalysisTree(text);
                break;
        }
        return top;
    }

    void ProjectExplorer::setCacheFolder(const std::string& folder)
    {
        cacheFolderOverride() = folder;
    }

    void ProjectExplorer::dropTrees()
    {
        treeCache_.clear();
        ++treeEpoch_;
    }

    void ProjectExplorer::stopSymbolsWork()
    {
        if (symbolsCancel_ != nullptr) symbolsCancel_->store(true);
        if (symbolsThread_.joinable()) symbolsThread_.join();
        symbolsRunningKey_.clear();
    }

    std::shared_ptr<const ExplorerNode> ProjectExplorer::symbolsTree(const std::string& filter)
    {
        const std::string key = "symbols|" + filter + "|" + symbolsOptions_.key();
        newui::RunLoop& current = newui::RunLoop::current();
        newui::RunLoop* loop = current ? &current : nullptr;
        const SymbolsOptions options = symbolsOptions_;
        if (!background_ || loop == nullptr) {
            // No run loop (tests): the same job, here. A load still running leaves its input for when it is done.
            std::shared_ptr<const ClassSnapshot> snapshot = classView_ != nullptr ? classView_->snapshot() : nullptr;
            if (!loading_) {
                std::vector<std::string> changed;
                snapshot = updateClasses(*classWork_, takeClassInput(), changed);
                if (classView_ != nullptr) classView_->publish(snapshot, changed);
            }
            if (classView_ != nullptr && snapshot != nullptr) snapshot = classView_->snapshot();   // with the edit problems
            return std::make_shared<const ExplorerNode>(buildSymbolsTree(*index_, filter, snapshot, options));
        }
        if (loading_) return nullptr;   // a half-built index is not worth a tree, and the load's end rebuilds
        const bool pending = classFull_ || !classFiles_.empty() || !classBuffers_.empty() || !classProvided_.empty();
        auto found = treeCache_.find(key);
        if (found != treeCache_.end() && !pending) return found->second;
        if (!symbolsRunningKey_.empty()) return nullptr;   // one at a time; the finish of that one rebuilds, and asks again
        if (symbolsThread_.joinable()) symbolsThread_.join();

        auto cancel = std::make_shared<std::atomic<bool>>(false);
        symbolsCancel_ = cancel;
        symbolsRunningKey_ = key;
        ClassInput input = takeClassInput();
        const bool applied = input.full || !input.files.empty() || !input.buffers.empty() || !input.provided.empty();
        symbolsThread_ = std::thread([this, loop, cancel, key, filter, options, applied, input = std::move(input),
                                      work = classWork_, epoch = treeEpoch_, index = index_, alive = alive_,
                                      problems = classView_ != nullptr ? classView_->problems() : nullptr]() mutable {
            std::vector<std::string> changed;
            std::shared_ptr<const ClassSnapshot> snapshot = updateClasses(*work, std::move(input), changed);
            std::shared_ptr<const ClassSnapshot> shown = snapshot;
            if (problems) {
                auto withProblems = std::make_shared<ClassSnapshot>(*snapshot);
                withProblems->problems = problems;
                shown = withProblems;
            }
            auto tree = std::make_shared<const ExplorerNode>(buildSymbolsTree(*index, filter, shown, options));
            if (cancel->load()) return;
            loop->post([this, alive, cancel, key, tree, epoch, snapshot, changed, applied]() {
                if (!alive->alive.load() || cancel->load()) return;
                symbolsRunningKey_.clear();
                if (classView_ != nullptr) classView_->publish(snapshot, changed);
                if (epoch == treeEpoch_) {
                    if (applied) {
                        // Trees for other filters and chips were built from the model before this change.
                        for (auto it = treeCache_.begin(); it != treeCache_.end();) {
                            it = it->first.rfind("symbols|", 0) == 0 ? treeCache_.erase(it) : std::next(it);
                        }
                    }
                    if (treeCache_.size() >= 8) treeCache_.clear();
                    treeCache_[key] = tree;
                }
                if (mode_ == ExplorerMode::Symbols) rebuild();   // the index changed meanwhile: this asks for a fresh one
                else refreshClassesIfWanted();   // input that came in meanwhile
            });
        });
        return nullptr;
    }

    std::vector<std::string> ProjectExplorer::unindexedFiles(std::size_t limit) const
    {
        return index_ != nullptr ? unindexedFilesIn(root_, *index_, limit) : std::vector<std::string>();
    }

    std::vector<std::string> ProjectExplorer::unindexedFilesIn(const std::string& root, const cpptools::ProjectIndex& index, std::size_t limit)
    {
        std::vector<std::string> out;
        if (root.empty()) {
            return out;
        }
        std::error_code ec;
        fs::recursive_directory_iterator it(fs::u8path(root), fs::directory_options::skip_permission_denied, ec);
        for (; !ec && it != fs::recursive_directory_iterator() && out.size() < limit; it.increment(ec)) {
            const std::string name = it->path().filename().u8string();
            if (it->is_directory(ec)) {
                if (isSkippedExplorerFolder(name) || (!name.empty() && name[0] == '.')) {
                    it.disable_recursion_pending();
                }
                continue;
            }
            const std::string extension = newui::toLowerCase(it->path().extension().u8string());
            static const char* const kinds[] = { ".c", ".cc", ".cpp", ".cxx", ".h", ".hh", ".hpp", ".hxx", ".inl" };
            bool source = false;
            for (const char* kind : kinds) {
                source = source || extension == kind;
            }
            const std::string path = it->path().generic_u8string();
            if (source && !index.hasFile(path)) {
                out.push_back(path);
            }
        }
        return out;
    }

    bool ProjectExplorer::indexNow(const std::string& path, const std::string& text, std::chrono::milliseconds wait)
    {
        auto done = std::make_shared<std::promise<void>>();
        std::future<void> ready = done->get_future();
        // The thread keeps the index alive: the explorer may go first.
        std::thread([index = index_, path, text, done]() {
            index->updateFile(path, &text);
            done->set_value();
        }).detach();
        return ready.wait_for(wait) == std::future_status::ready;
    }

    std::shared_ptr<const ClassSnapshot> ProjectExplorer::classesNow(const std::vector<std::pair<std::string, std::string>>& buffers)
    {
        if (loading_ || classWork_ == nullptr) {
            return nullptr;
        }
        answeringNow_ = true;   // what comes in is applied here, not by a job
        onClassesNow(*this, buffers);
        answeringNow_ = false;
        if (!classProvided_.empty() && loop_ != nullptr) {
            loop_->post(this, [this]() { rebuild(); });
        }
        for (const auto& buffer : buffers) {
            if (isIndexedExtension(extensionOf(buffer.first))) {
                classBuffers_[cpptools::ProjectIndex::normalizePath(fs::u8path(buffer.first).generic_u8string())] =
                    std::make_shared<const std::string>(buffer.second);
            }
        }
        std::vector<std::string> changed;
        std::shared_ptr<const ClassSnapshot> snapshot = updateClasses(*classWork_, takeClassInput(), changed);
        for (auto it = treeCache_.begin(); it != treeCache_.end();) {
            it = it->first.rfind("symbols|", 0) == 0 ? treeCache_.erase(it) : std::next(it);
        }
        if (classView_ != nullptr) {
            classView_->publish(snapshot, changed);
            return classView_->snapshot();
        }
        return snapshot;
    }

    ProjectExplorer::ClassInput ProjectExplorer::takeClassInput()
    {
        ClassInput input;
        input.full = classFull_;
        input.files = std::move(classFiles_);
        input.buffers = std::move(classBuffers_);
        input.provided = std::move(classProvided_);
        classProvided_.clear();
        classFull_ = false;
        classFiles_.clear();
        classBuffers_.clear();
        return input;
    }

    std::shared_ptr<const ClassSnapshot> ProjectExplorer::updateClasses(ClassWork& work, ClassInput input, std::vector<std::string>& changedIds)
    {
        std::lock_guard<std::mutex> lock(work.running);
        std::vector<std::string> files(input.files.begin(), input.files.end());
        for (const auto& buffer : input.buffers) {
            // A buffer as it is being typed, or (null) the file again once it is saved or closed.
            if (buffer.second != nullptr) {
                work.index->updateFile(buffer.first, buffer.second.get());
            } else if (std::error_code ec; !fs::exists(fs::u8path(buffer.first), ec)) {
                work.index->removeFile(buffer.first);   // a new file closed without saving
            } else {
                work.index->updateFile(buffer.first);
            }
            files.push_back(buffer.first);
        }
        if (input.full || !work.built) {
            work.model.update(work.provider, work.index->files());
            work.built = true;
        } else if (!files.empty()) {
            work.model.update(work.provider, files);
        }
        for (auto& language : input.provided) {
            ClassWork::ProvidedTypes provider(language.first);
            provider.byFile = std::move(language.second);
            std::vector<std::string> given;
            for (const auto& file : provider.byFile) {
                given.push_back(file.first);
            }
            work.model.update(provider, given);
        }
        for (const std::string& id : work.changed) {
            if (const classmodel::Type* type = work.model.find(id)) {
                work.published[id] = std::make_shared<const classmodel::Type>(*type);
            } else {
                work.published.erase(id);
            }
        }
        changedIds.assign(work.changed.begin(), work.changed.end());
        work.changed.clear();
        auto snapshot = std::make_shared<ClassSnapshot>();
        snapshot->types = work.published;   // pointers: a copy costs the map, not the types
        return snapshot;
    }

    void ProjectExplorer::newClassWork()
    {
        stopSymbolsWork();
        classWork_ = std::make_shared<ClassWork>(index_);
        if (!root_.empty()) {
            // Classification only: nothing in the file grants anything (docs/ide-mcp-security.md).
            std::string error;
            classWork_->model.setRules(classmodel::RuleTables::fromFile(
                (fs::path(root_) / ".codetools" / "classview.json5").string(), &error));
            if (!error.empty()) logToDebugOut(L"ProjectExplorer: .codetools/classview.json5: " + utf8ToWide(error));
        }
        classFull_ = true;
        classFiles_.clear();
        classBuffers_.clear();
        classProvided_.clear();
        typesNote_.clear();
        lastBuffers_.clear();
        defaultsOpened_.clear();
        if (classView_ != nullptr) classView_->publish(std::make_shared<ClassSnapshot>(), {});
    }

    bool ProjectExplorer::classesWanted() const
    {
        return mode_ == ExplorerMode::Symbols || (classView_ != nullptr && classView_->users() > 0);
    }

    void ProjectExplorer::setTypesNote(const std::string& note)
    {
        if (note == typesNote_) return;
        typesNote_ = note;
        if (mode_ == ExplorerMode::Symbols) rebuild();
    }

    void ProjectExplorer::provideTypes(const std::string& language, std::map<std::string, std::vector<classmodel::Type>> byFile)
    {
        if (byFile.empty()) return;
        auto& pending = classProvided_[language];
        for (auto& file : byFile) {
            pending[file.first] = std::move(file.second);
        }
        if (answeringNow_) return;
        if (mode_ == ExplorerMode::Symbols) rebuild();
        else refreshClassesIfWanted();
    }

    void ProjectExplorer::showSymbolsChips()
    {
        if (symbolsChips_ != nullptr) symbolsChips_->setVisible(mode_ == ExplorerMode::Symbols && !showInfo_);
    }

    void ProjectExplorer::setSymbolsOptions(const SymbolsOptions& options)
    {
        symbolsOptions_ = options;
        // The chips show what is set; their own handler sees nothing new.
        if (chipClassesOnly_ != nullptr) chipClassesOnly_->setChecked(options.classesOnly);
        if (chipNonPublic_ != nullptr) chipNonPublic_->setChecked(options.nonPublic);
        if (chipInherited_ != nullptr) chipInherited_->setChecked(options.inherited);
        if (mode_ == ExplorerMode::Symbols) rebuild();
    }

    void ProjectExplorer::refreshClassesIfWanted()
    {
        if (mode_ == ExplorerMode::Symbols || classView_ == nullptr || classView_->users() == 0 || root_.empty()) return;
        symbolsTree(wideToUtf8(filter()));   // a job only when something is pending; the tree it builds is kept
    }

    std::vector<std::string> ProjectExplorer::diagramFiles() const
    {
        std::vector<std::string> found;
        if (root_.empty()) return found;
        std::error_code ec;
        fs::recursive_directory_iterator it(fs::u8path(root_), fs::directory_options::skip_permission_denied, ec);
        for (; !ec && it != fs::recursive_directory_iterator() && found.size() < kMaxDiagramFiles; it.increment(ec)) {
            const std::string name = it->path().filename().u8string();
            if (it->is_directory(ec)) {
                if (name.empty() || name.front() == '.' || isSkippedExplorerFolder(name)) it.disable_recursion_pending();
                continue;
            }
            if (lowered(it->path().extension().u8string()) == ".ctdiagram") found.push_back(it->path().u8string());
        }
        std::sort(found.begin(), found.end());
        return found;
    }

    void ProjectExplorer::setFollowsCaret(bool follow)
    {
        followCaret_ = follow;
        if (classView_ != nullptr) classView_->setFollowsCaret(follow);
        if (chipFollowCaret_ != nullptr) chipFollowCaret_->setChecked(follow);
        if (follow && mode_ == ExplorerMode::Symbols) selectAtCaret();
    }

    newui::SyncReturn ProjectExplorer::handleChip(newui::Button& sender)
    {
        if (&sender == chipFollowCaret_) {
            if (followCaret_ != sender.isChecked()) setFollowsCaret(sender.isChecked());
            return newui::SyncReturn::Handled;
        }
        SymbolsOptions options = symbolsOptions_;
        if (&sender == chipClassesOnly_) options.classesOnly = sender.isChecked();
        if (&sender == chipNonPublic_) options.nonPublic = sender.isChecked();
        if (&sender == chipInherited_) options.inherited = sender.isChecked();
        if (options.key() != symbolsOptions_.key()) setSymbolsOptions(options);
        return newui::SyncReturn::Handled;
    }

    void ProjectExplorer::setCaret(const std::string& path, std::size_t line)
    {
        caretPath_ = path.empty() ? std::string() : cpptools::ProjectIndex::normalizePath(path);
        caretLine_ = line;
        if (!followCaret_ || mode_ != ExplorerMode::Symbols || showInfo_) return;
        if (loop_ == nullptr) {
            selectAtCaret();
            return;
        }
        if (caretTimer_ != newui::RunLoop::kInvalidTimerHandle) loop_->cancelDelayed(caretTimer_);
        caretTimer_ = loop_->postDelayed(std::chrono::milliseconds(kCaretPauseMs), [this, alive = alive_]() {
            if (alive->alive.load()) {
                caretTimer_ = newui::RunLoop::kInvalidTimerHandle;
                selectAtCaret();
            }
            return true;
        });
    }

    // The class or member the caret is in: the innermost row whose declaration (or, for a method, definition) in the
    // caret's file holds the caret's line, body included. A blank line between two members is in neither: the class.
    void ProjectExplorer::selectAtCaret()
    {
        if (model_ == nullptr || tree_ == nullptr || caretPath_.empty() || caretLine_ == 0) return;
        const ExplorerNode* root = model_->nodeAt({});
        if (root == nullptr) return;
        const std::string want = lowered(caretPath_);
        std::vector<std::size_t> best;
        std::size_t bestSize = 0;   // lines in the best one's span
        std::vector<std::size_t> at;
        // This runs over every symbol each time typing pauses. Normalizing a path asks the system, so do that last, and
        // once per path: many symbols share a file.
        std::unordered_map<std::string, bool> inCaretsFile;
        const auto holds = [&](const std::string& path, std::size_t line, std::size_t first, std::size_t last, std::size_t& size) {
            if (path.empty()) {
                return false;
            }
            const std::size_t from = first != 0 ? first : line;
            const std::size_t to = last >= from ? last : from;
            if (from == 0 || caretLine_ < from || caretLine_ > to) {
                return false;
            }
            const auto [known, added] = inCaretsFile.try_emplace(path, false);
            if (added) {
                known->second = lowered(cpptools::ProjectIndex::normalizePath(path)) == want;
            }
            if (!known->second) {
                return false;
            }
            size = to - from + 1;
            return true;
        };
        std::function<void(const ExplorerNode&)> walk = [&](const ExplorerNode& node) {
            for (std::size_t i = 0; i < node.children.size(); ++i) {
                const ExplorerNode& child = node.children[i];
                at.push_back(i);
                if (child.kind == ExplorerNode::Kind::Group && (child.isDerivedList || child.text == "Bases")) {
                    at.pop_back();
                    continue;   // links to other classes, not where things are
                }
                if (!child.symbolId.empty() && !child.muted) {
                    std::size_t size = 0;
                    std::size_t definitionSize = 0;
                    const bool declared = holds(child.path, child.line, child.spanFirst, child.spanLast, size);
                    const bool defined = holds(child.definitionPath, child.definitionLine, child.definitionSpanFirst,
                                               child.definitionSpanLast, definitionSize);
                    if (defined && (!declared || definitionSize < size)) {
                        size = definitionSize;
                    }
                    if ((declared || defined) && (best.empty() || size < bestSize || (size == bestSize && at.size() > best.size()))) {
                        best = at;
                        bestSize = size;
                    }
                }
                walk(child);
                at.pop_back();
            }
        };
        walk(*root);
        if (best.empty() || tree_->selectedPath() == std::optional<std::vector<std::size_t>>(best)) return;
        std::vector<std::size_t> parent;
        for (std::size_t i = 0; i + 1 < best.size(); ++i) {
            parent.push_back(best[i]);
            tree_->controller().setExpanded(parent, true);
        }
        tree_->setSelectedPath(best);
    }

    newui::SyncReturn ProjectExplorer::handleTreeDataChanged(newui::TreeController& controller)
    {
        if (openingDefaults_ || model_ == nullptr || mode_ != ExplorerMode::Symbols) return newui::SyncReturn::Ignored;
        openingDefaults_ = true;
        // Every open row's children that start open, the first time they are seen (by name, so a rebuild keeps what the
        // user closed since).
        std::vector<std::vector<std::size_t>> toOpen;
        const std::size_t count = controller.visibleCount();
        for (std::size_t v = 0; v < count; ++v) {
            const std::vector<std::size_t> path = controller.pathAt(v);
            if (!controller.isExpanded(path)) continue;
            const ExplorerNode* node = model_->nodeAt(path);
            if (node == nullptr) continue;
            std::vector<std::string> names;
            std::vector<std::size_t> prefix;
            for (std::size_t index : path) {
                prefix.push_back(index);
                const ExplorerNode* step = model_->nodeAt(prefix);
                names.push_back(step != nullptr ? step->text : std::string());
            }
            for (std::size_t i = 0; i < node->children.size(); ++i) {
                if (!node->children[i].expandByDefault) continue;
                std::vector<std::string> childNames = names;
                childNames.push_back(node->children[i].text);
                if (!defaultsOpened_.insert(childNames).second) continue;
                std::vector<std::size_t> child = path;
                child.push_back(i);
                toOpen.push_back(child);
            }
        }
        for (const std::vector<std::size_t>& path : toOpen) controller.setExpanded(path, true);
        openingDefaults_ = false;
        return newui::SyncReturn::Ignored;
    }

    newui::SyncReturn ProjectExplorer::handleTreeMouseDown(newui::View&, const newui::Point& point, std::uint32_t buttons, std::uint32_t)
    {
        if ((buttons & newui::mbmLeftButton) != 0 && loop_ != nullptr && mode_ == ExplorerMode::Symbols) {
            // A field's relationship badge (its last cell) opens the ownership menu.
            const std::optional<std::vector<std::size_t>> selected = tree_->selectedPath();
            const ExplorerNode* node = selected.has_value() ? model_->nodeAt(*selected) : nullptr;
            const std::optional<newui::Rect> r = selected.has_value() ? tree_->rectForPath(*selected) : std::nullopt;
            if (node != nullptr && r.has_value() && node->kind == ExplorerNode::Kind::Field && !node->cells.empty()) {
                const float cellWidth = node->cellWidth > 0.0f ? node->cellWidth : ExplorerItem::kCellWidth;
                const float right = r->right() - ExplorerItem::kEdgePad;
                if (point.x >= right - cellWidth && point.x <= right) {
                    const std::vector<std::size_t> path = *selected;
                    loop_->post(this, [this, path]() { showOwnershipMenu(path); });
                    return newui::SyncReturn::Handled;
                }
            }
        }
        if ((buttons & newui::mbmRightButton) != 0 && loop_ != nullptr && mode_ == ExplorerMode::Files && !root_.empty()) {
            const newui::TreeController& rows = tree_->controller();
            const std::size_t row = rows.indexAt(point.y);
            const ExplorerNode* node = row < rows.visibleCount() ? model_->nodeAt(rows.pathAt(row)) : nullptr;
            const std::string folder = row >= rows.visibleCount() ? root_
                : node != nullptr ? node->folder : std::string();
            if (folder.empty()) {
                if (node == nullptr || node->path.empty()) {
                    return newui::SyncReturn::Ignored;
                }
                loop_->post(this, [this, file = node->path]() { showFileMenu(file); });
                return newui::SyncReturn::Handled;
            }
            loop_->post(this, [this, folder]() { showFolderMenu(folder); });
            return newui::SyncReturn::Handled;
        }
        if ((buttons & newui::mbmRightButton) != 0 && loop_ != nullptr && mode_ == ExplorerMode::Products && !onRunProduct.empty()) {
            if (tree_->controller().indexAt(point.y) >= tree_->controller().visibleCount()) {
                return newui::SyncReturn::Ignored;   // under the rows: the selected one is not meant
            }
            loop_->post(this, [this]() { showProductMenu(); });
            return newui::SyncReturn::Handled;
        }
        // The tree has selected the row under the press already; the menu comes after the press.
        if ((buttons & newui::mbmRightButton) == 0 || loop_ == nullptr || mode_ != ExplorerMode::Symbols) {
            return newui::SyncReturn::Ignored;
        }
        loop_->post(this, [this]() { showContextMenu(); });
        return newui::SyncReturn::Handled;
    }

    void ProjectExplorer::showOwnershipMenu(const std::vector<std::size_t>& path)
    {
        MemberMenuPlace place;
        const newui::RootView* rootView = tree_->rootView();
        if (!memberPlaceAt(path, place) || place.memberId.empty() || rootView == nullptr || !classView_->snapshot()) {
            return;
        }
        const classmodel::Type* owner = classView_->snapshot()->find(place.classId);
        const ClassEditBackend* backend = nullptr;
        if (owner != nullptr) {
            onBackendWanted.syncCallFirst(*this, owner->language, backend);
        }
        if (backend != nullptr && !backend->supports(MemberEditRequest::Op::FieldType)) {
            return;
        }
        auto* menu = view_->createOwned<newui::MenuItem>();
        const bool any = addOwnershipItems(*menu, *classView_->snapshot(), place, [this](const MemberEditAction& action) {
            loop_->post(this, [this, action]() { runMemberAction(action); });   // after the menu has closed
        });
        if (any) {
            POINT at{};
            ::GetCursorPos(&at);
            newui::ContextMenu contextMenu;
            contextMenu.show(rootView->windowHandle(), *menu, at.x, at.y);
        }
        menu->free();
    }

    void ProjectExplorer::setFileStates(std::shared_ptr<const ExplorerFileStates> states)
    {
        if (model_ != nullptr) {
            model_->setFileStates(std::move(states));
        }
        if (tree_ != nullptr) {
            tree_->style().markDirty();
        }
    }

    void ProjectExplorer::addFileEntries(newui::MenuItem& menu, const std::string& path)
    {
        std::vector<FileMenuEntry> entries;
        onFileMenu.syncCallFirst(*this, path, entries);
        if (!entries.empty() && !menu.children().empty()) {
            menu.addChild(new newui::MenuItem("-"))->setSeparator(true);
        }
        for (const FileMenuEntry& entry : entries) {
            newui::MenuItem* item = menu.addChild(new newui::MenuItem(entry.label));
            item->onClick.add([this, path, id = entry.id](newui::MenuItem&) {
                loop_->post(this, [this, path, id]() { onFileMenuPicked(*this, path, id); });   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        }
    }

    void ProjectExplorer::showFileMenu(const std::string& file)
    {
        const newui::RootView* rootView = tree_->rootView();
        if (rootView == nullptr) {
            return;
        }
        auto* menu = view_->createOwned<newui::MenuItem>();
        addFileEntries(*menu, file);
        if (!menu->children().empty()) {
            POINT at{};
            ::GetCursorPos(&at);
            newui::ContextMenu contextMenu;
            contextMenu.show(rootView->windowHandle(), *menu, at.x, at.y);
        }
        menu->free();
    }

    void ProjectExplorer::showFolderMenu(const std::string& folder)
    {
        const newui::RootView* rootView = tree_->rootView();
        if (rootView == nullptr || (onNewFile.empty() && onNewFolder.empty())) {
            return;
        }
        auto* menu = view_->createOwned<newui::MenuItem>();
        auto add = [this, menu, &folder](const std::string& label, newui::Delegate<ProjectExplorer, const std::string&>& event) {
            if (event.empty()) {
                return;
            }
            newui::MenuItem* entry = menu->addChild(new newui::MenuItem(label));
            entry->onClick.add([this, folder, &event](newui::MenuItem&) {
                loop_->post(this, [this, folder, &event]() { event(*this, folder); });   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        };
        add("New &File...", onNewFile);
        add("New F&older...", onNewFolder);
        addFileEntries(*menu, folder);
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.show(rootView->windowHandle(), *menu, at.x, at.y);
        menu->free();
    }

    std::string ProjectExplorer::selectedProduct() const
    {
        const std::optional<std::vector<std::size_t>> selected = tree_ != nullptr ? tree_->selectedPath() : std::nullopt;
        const ExplorerNode* product = selected && mode_ == ExplorerMode::Products && !showInfo_ ? model_->productAt(*selected) : nullptr;
        return product != nullptr && product->role == ProductRole::Program ? product->text : std::string();
    }

    bool ProjectExplorer::hasFocus() const
    {
        const newui::RootView* root = tree_ != nullptr ? tree_->rootView() : nullptr;
        if (root == nullptr || root->windowHandle() == nullptr || ::GetFocus() != newui::win32::toHWND(root->windowHandle())) {
            return false;   // the editors have windows of their own
        }
        for (const newui::View* view = root->focusedSubView(); view != nullptr; view = view->parent()) {
            if (view == view_) return true;
        }
        return false;
    }

    void ProjectExplorer::showProductMenu()
    {
        const std::optional<std::vector<std::size_t>> selected = tree_->selectedPath();
        const ExplorerNode* product = selected ? model_->productAt(*selected) : nullptr;
        const newui::RootView* rootView = tree_->rootView();
        if (product == nullptr || product->role == ProductRole::Other || rootView == nullptr) return;
        auto* menu = view_->createOwned<newui::MenuItem>();
        const auto add = [this, menu, target = product->text](const std::string& label, ProductAction action) {
            newui::MenuItem* entry = menu->addChild(new newui::MenuItem(label));
            entry->onClick.add([this, target, action](newui::MenuItem&) {
                loop_->post(this, [this, target, action]() { onRunProduct(*this, target, action); });   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
            return entry;
        };
        if (product->role == ProductRole::Library) {
            add("Start &Debugging (a library, not a program)", ProductAction::Debug)->state().setEnabled(false);
            add("Start &Without Debugging (a library, not a program)", ProductAction::Run)->state().setEnabled(false);
        } else {
            add("Start &Debugging", ProductAction::Debug);
            add("Start &Without Debugging", ProductAction::Run);
            add("&Profile", ProductAction::Profile);
            add("&Build", ProductAction::Build);
            menu->addChild(new newui::MenuItem("-"))->setSeparator(true);
            add("&Launch Settings...", ProductAction::LaunchSettings);
            add("&Set as Startup Target", ProductAction::MakeStartup);
        }
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.show(rootView->windowHandle(), *menu, at.x, at.y);
        menu->free();
    }

    void ProjectExplorer::showContextMenu()
    {
        const std::optional<std::vector<std::size_t>> selected = tree_->selectedPath();
        const ExplorerNode* node = selected.has_value() ? model_->nodeAt(*selected) : nullptr;
        const newui::RootView* rootView = tree_->rootView();
        if (node == nullptr || rootView == nullptr) return;
        const std::vector<std::size_t> path = *selected;
        auto* menu = view_->createOwned<newui::MenuItem>();
        auto add = [this, menu](const std::string& label, std::function<void()> command) {
            newui::MenuItem* entry = menu->addChild(new newui::MenuItem(label));
            entry->onClick.add([this, command](newui::MenuItem&) {
                loop_->post(this, command);   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        };
        if (!node->path.empty()) add("Go to &Declaration", [this, path]() { goToDeclaration(path); });
        const bool classRow = !node->symbolId.empty() && (node->kind == ExplorerNode::Kind::Class || node->kind == ExplorerNode::Kind::Struct);
        if (!node->definitionPath.empty() || (classRow && !node->path.empty())) {
            add("Go to De&finition", [this, path]() { goToDefinition(path); });
        }
        bool hasDerived = false;
        for (const ExplorerNode& child : node->children) hasDerived = hasDerived || child.isDerivedList;
        if (hasDerived) add("Find Derived &Classes", [this, path]() { findDerivedClasses(path); });
        if (classRow) {
            const std::string id = node->symbolId;
            add("Show in New Dia&gram", [this, id]() { onShowInNewDiagram(*this, id); });
            const std::vector<std::string> diagrams = diagramFiles();
            if (!diagrams.empty()) {
                newui::MenuItem* into = menu->addChild(new newui::MenuItem("&Add to Diagram"));
                for (const std::string& diagram : diagrams) {
                    const std::string shown = fs::u8path(diagram).lexically_relative(fs::u8path(root_)).generic_u8string();
                    newui::MenuItem* entry = into->addChild(new newui::MenuItem(shown.empty() ? diagram : shown));
                    entry->onClick.add([this, id, diagram](newui::MenuItem&) {
                        loop_->post(this, [this, id, diagram]() { onAddToDiagram(*this, id, diagram); });
                        return newui::SyncReturn::Handled;
                    });
                }
            }
        }
        // Add Class in a namespace or a folder (CL-3d): a name field over the row.
        if (mode_ == ExplorerMode::Symbols && node->language.empty() &&
            (node->kind == ExplorerNode::Kind::Namespace || node->kind == ExplorerNode::Kind::Folder)) {
            const std::string scope = namespaceAt(path);
            const std::string folder = node->kind == ExplorerNode::Kind::Folder ? node->path : std::string();
            add("Add &Class", [this, path, scope, folder]() { beginAddClass(path, scope, folder); });
        }
        MemberMenuPlace place;
        if (mode_ == ExplorerMode::Symbols && memberPlaceAt(path, place)) {
            const classmodel::Type* type = classView_->snapshot()->find(place.classId);
            const ClassEditBackend* backend = nullptr;
            if (type != nullptr) {
                onBackendWanted.syncCallFirst(*this, type->language, backend);
            }
            if (!menu->children().empty()) {
                menu->addChild(new newui::MenuItem("-"))->setSeparator(true);
            }
            addMemberEditItems(*menu, *classView_->snapshot(), backend, place, [this](const MemberEditAction& action) {
                loop_->post(this, [this, action]() { runMemberAction(action); });   // after the menu has closed
            });
        }
        std::string undoLabel;
        if (mode_ == ExplorerMode::Symbols) {
            onClassEditUndoLabel.syncCallFirst(*this, undoLabel);
        }
        if (!undoLabel.empty()) {
            add("&Undo Last Class Edit (" + undoLabel + ")", [this]() { onUndoClassEdit(*this); });
        }
        if (!menu->children().empty()) {
            POINT at{};
            ::GetCursorPos(&at);
            newui::ContextMenu contextMenu;
            contextMenu.show(rootView->windowHandle(), *menu, at.x, at.y);
        }
        menu->free();
    }

    bool ProjectExplorer::memberPlaceAt(const std::vector<std::size_t>& path, MemberMenuPlace& place) const
    {
        if (model_ == nullptr || classView_ == nullptr || classView_->snapshot() == nullptr) {
            return false;
        }
        // The nearest class row above (or at) the path; the rows between say a section and a member.
        place = MemberMenuPlace();
        for (std::size_t n = path.size(); n > 0; --n) {
            const std::vector<std::size_t> up(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(n));
            const ExplorerNode* node = model_->nodeAt(up);
            if (node == nullptr) {
                return false;
            }
            const bool classRow = !node->symbolId.empty() && (node->kind == ExplorerNode::Kind::Class || node->kind == ExplorerNode::Kind::Struct);
            if (!classRow) {
                continue;
            }
            const classmodel::Type* type = classView_->snapshot()->find(node->symbolId);
            if (type == nullptr) {
                return false;
            }
            place.classId = type->id;
            if (n == path.size()) {
                return true;
            }
            const ExplorerNode* section = model_->nodeAt(std::vector<std::size_t>(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(n + 1)));
            const std::string& word = section->text;
            const bool isSection = word == "public" || word == "readable" || word == "protected" || word == "private";
            if (!isSection) {
                return false;   // the derived list, nested classes...
            }
            place.band = word == "public"      ? classmodel::Access::Public
                         : word == "readable"  ? classmodel::Access::Readable
                         : word == "protected" ? classmodel::Access::Protected
                                               : classmodel::Access::Private;
            if (n + 1 == path.size()) {
                place.isBand = true;
                return true;
            }
            const ExplorerNode* row = model_->nodeAt(path);
            if (n + 2 != path.size() || row->symbolId.empty() || row->muted) {
                return false;   // an inherited member edits in its own class
            }
            place.memberId = row->symbolId;
            return true;
        }
        return false;
    }

    void ProjectExplorer::runMemberAction(MemberEditAction action)
    {
        std::string current;
        MemberText what = MemberText::Comment;
        if (needsMemberText(action, what)) {
            onMemberTextWanted.syncCallFirst(*this, action.request.classId, action.request.memberId, what, current);
        }
        if ((action.ask == MemberEditAction::Ask::Rename || action.ask == MemberEditAction::Ask::FieldType) && beginInline(action, current)) {
            return;
        }
        if (askMemberEditText(static_cast<newui::View*>(tree_), *classView_->snapshot(), action, current)) {
            onMemberEdit(*this, action.request);
        }
    }

    bool ProjectExplorer::beginInline(const MemberEditAction& action, const std::string& current)
    {
        const std::optional<std::vector<std::size_t>> selected = tree_->selectedPath();
        MemberMenuPlace place;
        if (!selected.has_value() || !memberPlaceAt(*selected, place) || place.isBand || place.classId != action.request.classId ||
            place.memberId != action.request.memberId) {
            return false;
        }
        const std::optional<newui::Rect> row = tree_->rectForPath(*selected);
        if (!row.has_value()) {
            return false;
        }
        ensureInline();
        inlineRequest_ = action.request;
        const bool type = action.ask == MemberEditAction::Ask::FieldType;
        // Past the indent and icon: the name's column.
        const float indent = static_cast<float>(selected->size()) * kInlineIndent;
        const newui::Rect over(row->left() + indent, row->top(), row->width() - indent, row->height());
        inline_->begin(over, type ? current : currentName(*classView_->snapshot(), action.request), type);
        return true;
    }

    void ProjectExplorer::ensureInline()
    {
        if (inline_ != nullptr) {
            return;
        }
        inline_ = new InlineEditField();
        tree_->addChild(inline_);   // the tree owns it
        inline_->onCommitted.add([this](InlineEditField&, const std::string& text) {
            if (draft_) {
                loop_->post(this, [this, text]() { commitDraft(text); });   // it may ask, and open tabs
                return newui::SyncReturn::Handled;
            }
            MemberEditRequest request = inlineRequest_;
            request.text = text;
            if (request.op != MemberEditRequest::Op::NewClass || onMemberEditNow.empty()) {
                loop_->post(this, [this, request]() { onMemberEdit(*this, request); });   // the edit may open tabs
                return newui::SyncReturn::Handled;
            }
            loop_->post(this, [this, request]() {
                std::string error;
                onMemberEditNow.syncCallFirst(*this, request, error);
                if (!error.empty()) {
                    inlineRequest_ = request;
                    inline_->begin(inlineOver_, request.text, false, true);
                    inline_->showError(error);
                }
            });
            return newui::SyncReturn::Handled;
        });
        inline_->onCancelled.add([this](InlineEditField&) {
            if (draft_) {
                loop_->post(this, [this]() { dropDraft(); });
            }
            return newui::SyncReturn::Handled;
        });
        inline_->onCompletionsWanted.add([this](InlineEditField&, const std::string& typed, std::vector<std::string>& out) {
            if (draft_) {
                out = project_->suggestions(*draft_, typed);
                return newui::SyncReturn::Handled;
            }
            out = typeCompletions(*classView_->snapshot(), typed, InlineEditField::kMaxCompletions);
            return newui::SyncReturn::Handled;
        });
    }

    void ProjectExplorer::setProjectModel(ProjectModel* model)
    {
        ProjectModel* const next = model != nullptr ? model : ownProject_;
        if (next == project_) return;
        dropDraft();
        project_ = next;
        projectChanged_ = project_->onChanged.add([this](newui::Model&) {
            if (mode_ == ExplorerMode::Products) rebuild();
            return newui::SyncReturn::Handled;
        });
        projectFreeing_ = newui::Connection();
        if (project_ != ownProject_) {
            projectFreeing_ = project_->onFreeing().add([this](newui::Component&) {
                setProjectModel(nullptr);
                return newui::SyncReturn::Handled;
            });
        }
        if (cmake_ != nullptr) project_->cmakeRead(cmake_);
        if (mode_ == ExplorerMode::Products) rebuild();
    }

    void ProjectExplorer::addAt(const ProjectAdd& where)
    {
        if (!where.list.empty()) {
            beginAdd(where, std::string());
            return;
        }
        const std::vector<ProjectKind> kinds = project_->kinds(where.heading);
        const newui::RootView* rootView = tree_->rootView();
        if (kinds.empty() || rootView == nullptr) return;
        if (kinds.size() == 1) {
            ProjectAdd one = where;
            one.kind = kinds.front().id;
            beginAdd(one, kinds.front().suggestedName);
            return;
        }
        auto* menu = view_->createOwned<newui::MenuItem>();
        for (const ProjectKind& kind : kinds) {
            newui::MenuItem* entry = menu->addChild(new newui::MenuItem(kind.label));
            ProjectAdd one = where;
            one.kind = kind.id;
            entry->onClick.add([this, one, name = kind.suggestedName](newui::MenuItem&) {
                loop_->post(this, [this, one, name]() { beginAdd(one, name); });   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        }
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.show(rootView->windowHandle(), *menu, at.x, at.y);
        menu->free();
    }

    std::optional<std::vector<std::size_t>> ProjectExplorer::addRowPath(ExplorerNode::AddRow which) const
    {
        // Always the first or second row under a "+" row, so only those are looked at.
        std::function<bool(std::vector<std::size_t>&)> find = [&](std::vector<std::size_t>& path) {
            const std::size_t count = model_->childCount(path);
            for (std::size_t i = 0; i < count; ++i) {
                path.push_back(i);
                const ExplorerNode* node = model_->nodeAt(path);
                if (node != nullptr && (node->addRow == which || (!node->children.empty() && find(path)))) return true;
                path.pop_back();
            }
            return false;
        };
        std::vector<std::size_t> path;
        if (mode_ == ExplorerMode::Products && find(path)) return path;
        return std::nullopt;
    }

    std::optional<newui::Rect> ProjectExplorer::draftRect() const
    {
        const std::optional<std::vector<std::size_t>> path = addRowPath(ExplorerNode::AddRow::Draft);
        const std::optional<newui::Rect> row = path ? tree_->rectForPath(*path) : std::nullopt;
        if (!row) return std::nullopt;
        const float indent = static_cast<float>(path->size()) * kInlineIndent;
        return newui::Rect(row->left() + indent, row->top(), row->width() - indent, row->height());
    }

    void ProjectExplorer::beginAdd(const ProjectAdd& where, const std::string& name)
    {
        ensureInline();
        inline_->cancel();
        draft_ = where;
        rebuild();
        std::optional<std::vector<std::size_t>> path = addRowPath(ExplorerNode::AddRow::Draft);
        if (!path) {
            draft_.reset();   // what it adds to has gone
            return;
        }
        path->pop_back();
        tree_->controller().setExpanded(*path, true);
        editDraft(name, std::string());
    }

    void ProjectExplorer::editDraft(const std::string& name, const std::string& error)
    {
        const std::optional<newui::Rect> row = draftRect();
        if (!row) {
            dropDraft();
            return;
        }
        inline_->begin(*row, name, !draft_->list.empty(), true, InlineEditField::Leaving::Cancels);
        if (!error.empty()) inline_->showError(error);
    }

    void ProjectExplorer::commitDraft(const std::string& name)
    {
        if (!draft_) return;
        const ProjectAdd where = *draft_;
        std::string error;
        onAddToProject.syncCallFirst(*this, where, name, error);
        if (!draft_) return;   // the folder was changed meanwhile
        if (!error.empty()) {
            editDraft(name, error);
            return;
        }
        dropDraft();
        if (const auto row = addRowPath(ExplorerNode::AddRow::Pending)) tree_->setSelectedPath(*row);
    }

    void ProjectExplorer::dropDraft()
    {
        if (!draft_) return;
        draft_.reset();
        inline_->cancel();
        rebuild();
    }

    std::string ProjectExplorer::namespaceAt(const std::vector<std::size_t>& path) const
    {
        std::string scope;
        for (std::size_t n = 1; n <= path.size(); ++n) {
            const ExplorerNode* node = model_->nodeAt(std::vector<std::size_t>(path.begin(), path.begin() + static_cast<std::ptrdiff_t>(n)));
            if (node != nullptr && node->kind == ExplorerNode::Kind::Namespace) {
                const std::string& name = node->text;
                // A row may already say the whole name ("geo::detail").
                scope = name.find("::") != std::string::npos || scope.empty() ? name : scope + "::" + name;
            }
        }
        return scope;
    }

    void ProjectExplorer::beginAddClass(const std::vector<std::size_t>& path, const std::string& scope, const std::string& folder)
    {
        const std::optional<newui::Rect> row = tree_->rectForPath(path);
        if (!row.has_value()) {
            return;
        }
        ensureInline();
        inlineRequest_ = MemberEditRequest();
        inlineRequest_.op = MemberEditRequest::Op::NewClass;
        inlineRequest_.scope = scope;
        inlineRequest_.folder = folder;
        const float indent = static_cast<float>(path.size() + 1) * kInlineIndent;
        inlineOver_ = newui::Rect(row->left() + indent, row->top(), row->width() - indent, row->height());
        inline_->begin(inlineOver_, "NewClass", false, true);
    }

    bool ProjectExplorer::memberKey(std::uint32_t keys, std::uint32_t vk)
    {
        const bool step = (keys & newui::kmAlt) != 0 && (vk == newui::vkUpArrow || vk == newui::vkDownArrow);
        const bool rename = vk == newui::vkF2 && keys == 0;
        if (!step && !rename && !(vk == newui::vkDelete && keys == 0)) {
            return false;
        }
        const std::optional<std::vector<std::size_t>> selected = tree_->selectedPath();
        MemberMenuPlace place;
        if (rename && selected.has_value() && memberPlaceAt(*selected, place) && !place.isBand) {
            const classmodel::Type* owner = classView_->snapshot()->find(place.classId);
            const ClassEditBackend* backend = nullptr;
            if (owner != nullptr) {
                onBackendWanted.syncCallFirst(*this, owner->language, backend);
            }
            if (backend == nullptr || !backend->supports(MemberEditRequest::Op::Rename) || (!place.memberId.empty() && !backend->notEditable(*owner, place.memberId).empty())) {
                return true;
            }
            MemberEditAction action;
            action.request.op = MemberEditRequest::Op::Rename;
            action.request.classId = place.classId;
            action.request.memberId = place.memberId;
            action.ask = MemberEditAction::Ask::Rename;
            loop_->post(this, [this, action]() { runMemberAction(action); });
            return true;
        }
        if (rename || !selected.has_value() || !memberPlaceAt(*selected, place) || place.memberId.empty()) {
            return rename;
        }
        const classmodel::Type* type = classView_->snapshot()->find(place.classId);
        MemberEditRequest request;
        if (vk == newui::vkDelete) {
            request.op = MemberEditRequest::Op::Delete;
            request.classId = place.classId;
            request.memberId = place.memberId;
        } else {
            const int dir = vk == newui::vkUpArrow ? -1 : 1;
            const bool ok = (keys & newui::kmShift) != 0 ? orderStep(*type, place.memberId, dir, request) : accessStep(*type, place.memberId, dir, request);
            if (!ok) {
                return true;
            }
        }
        loop_->post(this, [this, request]() { onMemberEdit(*this, request); });   // the edit may open tabs
        return true;
    }

    void ProjectExplorer::dropMember(const std::wstring& text, const newui::Point& at, bool shift)
    {
        const std::string dragged = wideToUtf8(text);
        const std::size_t prefix = std::string(kMemberDragPrefix).size();
        const std::size_t newline = dragged.find('\n');
        if (dragged.rfind(kMemberDragPrefix, 0) != 0 || newline == std::string::npos || tree_ == nullptr) {
            return;
        }
        const std::string classId = dragged.substr(prefix, newline - prefix);
        const std::string memberId = dragged.substr(newline + 1);
        const newui::TreeController& rows = tree_->controller();
        const std::size_t row = at.y >= 0.0f ? rows.indexAt(at.y) : rows.visibleCount();
        MemberMenuPlace place;
        if (row >= rows.visibleCount() || !memberPlaceAt(rows.pathAt(row), place) || place.classId != classId || place.memberId == memberId) {
            return;
        }
        const classmodel::Type* type = classView_->snapshot()->find(classId);
        classmodel::Access current = classmodel::Access::None;
        bool isField = false;
        if (type == nullptr || !memberAccess(*type, memberId, current, isField) || (place.memberId.empty() && !place.isBand)) {
            return;
        }
        MemberEditRequest request;
        request.classId = classId;
        request.memberId = memberId;
        if (place.band != current) {
            request.op = MemberEditRequest::Op::Access;
            request.access = place.band;
            request.moveField = shift && isField;
        } else {
            // Same section: before the member it lands on (after it in the row's lower half), same kind only.
            classmodel::Access anchorAccess = classmodel::Access::None;
            bool anchorField = false;
            if (place.memberId.empty() || !memberAccess(*type, place.memberId, anchorAccess, anchorField) || anchorField != isField) {
                return;
            }
            const std::optional<newui::Rect> r = tree_->rectForPath(rows.pathAt(row));
            request.op = MemberEditRequest::Op::Move;
            request.anchorId = place.memberId;
            request.after = r.has_value() && at.y > r->top() + r->height() * 0.5f;
        }
        onMemberEdit(*this, request);
    }

    bool ProjectExplorer::goToDeclaration(const std::vector<std::size_t>& path)
    {
        const ExplorerNode* node = model_ != nullptr ? model_->nodeAt(path) : nullptr;
        if (node == nullptr || node->path.empty() || !open_) return false;
        return open_(node->path, node->line, 0, 0, 0);
    }

    bool ProjectExplorer::goToDefinition(const std::vector<std::size_t>& path)
    {
        const ExplorerNode* node = model_ != nullptr ? model_->nodeAt(path) : nullptr;
        if (node == nullptr || !open_) return false;
        if (!node->definitionPath.empty()) return open_(node->definitionPath, node->definitionLine, 0, 0, 0);
        // A class row stands where the class is defined.
        const bool classRow = node->kind == ExplorerNode::Kind::Class || node->kind == ExplorerNode::Kind::Struct;
        return classRow && !node->path.empty() && open_(node->path, node->line, 0, 0, 0);
    }

    bool ProjectExplorer::findDerivedClasses(const std::vector<std::size_t>& path)
    {
        const ExplorerNode* node = model_ != nullptr ? model_->nodeAt(path) : nullptr;
        if (node == nullptr || tree_ == nullptr) return false;
        for (std::size_t i = 0; i < node->children.size(); ++i) {
            if (!node->children[i].isDerivedList) continue;
            std::vector<std::size_t> derived = path;
            derived.push_back(i);
            tree_->controller().setExpanded(path, true);
            tree_->controller().setExpanded(derived, true);
            tree_->setSelectedPath(derived);
            return true;
        }
        return false;
    }

    void ProjectExplorer::setActiveFile(const std::string& path)
    {
        const std::string normalized = path.empty() ? std::string() : cpptools::ProjectIndex::normalizePath(path);
        if (normalized == activeFile_) return;
        activeFile_ = normalized;
        if (mode_ == ExplorerMode::Analysis && followsActiveFile() && !showInfo_) rebuild();
    }

    bool ProjectExplorer::followsActiveFile() const
    {
        return analysisTab_ == AnalysisTab::Macros || analysisTab_ == AnalysisTab::Templates;
    }

    void ProjectExplorer::setMacroScope(MacroScope scope)
    {
        macroScope_ = scope;
        if (macroScopeControl_ != nullptr) macroScopeControl_->setSelectedIndex(static_cast<std::size_t>(scope));
        if (mode_ == ExplorerMode::Analysis && followsActiveFile() && !showInfo_) rebuild();
    }

    newui::SyncReturn ProjectExplorer::handleMacroScopeChanged(newui::SegmentedControl& sender)
    {
        macroScope_ = static_cast<MacroScope>(sender.selectedIndex());
        if (!showInfo_) rebuild();
        return newui::SyncReturn::Handled;
    }

    newui::SyncReturn ProjectExplorer::handleSelectionChanged(newui::TreeView&)
    {
        const std::optional<std::vector<std::size_t>> selected = tree_->selectedPath();
        const ExplorerNode* node = selected.has_value() && model_ != nullptr ? model_->nodeAt(*selected) : nullptr;
        showCard(node != nullptr ? node->card : nullptr);
        if (node != nullptr && node->swatch >= 0 && !node->children.empty()) expandAll(*selected, *node);   // a use: its macros, open
        if (node != nullptr && node->openOnSelect) activate(*selected);
        return newui::SyncReturn::Handled;
    }

    void ProjectExplorer::expandAll(const std::vector<std::size_t>& path, const ExplorerNode& node)
    {
        tree_->controller().setExpanded(path, true);
        std::vector<std::size_t> child = path;
        child.push_back(0);
        for (std::size_t i = 0; i < node.children.size(); ++i) {
            child.back() = i;
            if (!node.children[i].children.empty()) expandAll(child, node.children[i]);
        }
    }

    newui::SyncReturn ProjectExplorer::handleCardStepChanged(newui::SegmentedControl& sender)
    {
        showCardStep(sender.selectedIndex());
        return newui::SyncReturn::Handled;
    }

    void ProjectExplorer::showCard(const std::shared_ptr<const ExplorerCard>& card)
    {
        card_ = card;
        if (cardHost_ == nullptr) return;
        cardHost_->setVisible(card != nullptr);
        if (card == nullptr) return;

        cardTitle_->setText(card->title);
        std::string warnings;
        for (const std::string& warning : card->warnings) warnings += (warnings.empty() ? "" : "  ") + warning;
        cardWarning_->setText(warnings);
        cardWarning_->setVisible(!warnings.empty());
        cardGraph_->setVisible(!card->graphFile.empty());

        // A card of plain text is as tall as its lines need (up to a limit); the others keep the usual height.
        float height = kCardMinHeight;
        if (card->spans.empty() && card->steps.empty()) {
            const std::size_t lines = static_cast<std::size_t>(std::count(card->body.begin(), card->body.end(), '\n')) + 1;
            height = std::clamp(kCardChromeHeight + kCardLineHeight * static_cast<float>(lines), kCardMinHeight, kCardMaxHeight);
        }
        if (cardHost_->desiredSize().height != height) {
            cardHost_->setDesiredSize(newui::Size(cardHost_->desiredSize().width, height));
            if (newui::View* parent = cardHost_->parent()) parent->updateLayout();
        }

        if (!card->spans.empty()) {
            cardSteps_->setVisible(false);
            showCardSpans(*card);
            return;
        }
        cardSteps_->setVisible(!card->steps.empty());
        if (card->steps.empty()) {
            showCardStep(0);
            return;
        }
        std::vector<std::string> labels;
        for (const auto& step : card->steps) labels.push_back(step.first);
        cardSteps_->setSegments(labels);
        cardSteps_->setDesiredSize(cardSteps_->naturalSize());
        cardSteps_->setSelectedIndex(labels.size() - 1);   // what it became first
        showCardStep(labels.size() - 1);
    }

    void ProjectExplorer::openIncludeGraph()
    {
        if (card_ == nullptr || card_->graphFile.empty() || includeGraph_ == nullptr || cardGraph_ == nullptr) return;
        const newui::Rect anchor = cardGraph_->localToScreen(cardGraph_->getClientBounds());
        const std::string file = card_->graphFile;
        // Posted, never inline: this runs inside the button's mouse dispatch, and the mouse-down tail would take
        // focus straight back from a popup created now.
        auto show = [this, alive = alive_, anchor, file]() {
            if (cardGraph_ == nullptr) return;
            IncludeGraphPopup::show(*cardGraph_, anchor, includeGraph_, file, [this, alive](const std::string& path) {
                if (alive->alive.load() && open_) open_(path, 0, 0, 0, 0);
            });
        };
        if (loop_ != nullptr) loop_->post(this, std::move(show));
        else show();
    }

    // The card's text in pieces, each tinted like the row with its swatch.
    void ProjectExplorer::showCardSpans(const ExplorerCard& card)
    {
        const bool dark = newui::UIColorManager::isDarkMode();
        auto* sheet = new newui::TextStyleSheet();   // unowned: cardText_ adopts it and frees the one it replaces
        std::wstring text;
        std::vector<newui::text::TextStyleRange> ranges;
        for (const ExplorerCard::Span& span : card.spans) {
            const std::wstring piece = utf8ToWide(span.text);
            if (span.swatch >= 0) {
                const std::string name = "swatch" + std::to_string(span.swatch % 6);
                if (sheet->style(name) == nullptr) {
                    auto* style = new newui::TextStyle(name);
                    const std::uint32_t argb = explorerSwatchColor(span.swatch, dark);
                    newui::Color tint(float((argb >> 16) & 0xFF) / 255.0f, float((argb >> 8) & 0xFF) / 255.0f, float(argb & 0xFF) / 255.0f, 0.30f);
                    style->setBackgroundColor(tint);
                    sheet->addStyle(style);
                }
                // a leading space stays outside the tint
                const std::size_t lead = piece.empty() || piece.front() != L' ' ? 0 : 1;
                ranges.push_back({ text.size() + lead, piece.size() - lead, name });
            }
            text += piece;
        }
        cardText_->inputTraits().setReadOnly(false);
        cardText_->setText(newui::fromWide(text));
        cardText_->setStyleSheet(sheet);
        cardText_->setStyledRanges(std::move(ranges));
        cardText_->inputTraits().setReadOnly(true);
    }

    void ProjectExplorer::showCardStep(std::size_t index)
    {
        if (cardText_ == nullptr) return;
        std::string text;
        if (card_ != nullptr && index < card_->steps.size()) text = card_->steps[index].second;
        else if (card_ != nullptr && card_->steps.empty()) text = card_->body;
        cardText_->inputTraits().setReadOnly(false);   // read-only also stops this program from setting it
        cardText_->setText(newui::utf8ToUtf16(text));
        cardText_->inputTraits().setReadOnly(true);
    }

    void ProjectExplorer::retireWorker(std::thread& thread, const std::shared_ptr<std::atomic<bool>>& done)
    {
        joinRetiredWorkers(true);
        retired_.push_back(RetiredWorker{ std::move(thread), done });
    }

    void ProjectExplorer::joinRetiredWorkers(bool onlyFinished)
    {
        for (auto it = retired_.begin(); it != retired_.end();) {
            if (onlyFinished && !it->done->load()) {
                ++it;
                continue;
            }
            if (it->thread.joinable()) it->thread.join();
            it = retired_.erase(it);
        }
    }

    bool ProjectExplorer::sameBase(const std::string& key, const std::string& shown)
    {
        return !shown.empty() && key.substr(0, key.find('\x1f')) == shown.substr(0, shown.find('\x1f'));
    }

    void ProjectExplorer::stopMacroWork(bool wait)
    {
        if (macroCancel_ != nullptr) macroCancel_->store(true);
        if (macroThread_.joinable()) {
            if (wait) macroThread_.join();
            else retireWorker(macroThread_, macroDone_);
        }
        macroRunningKey_.clear();
    }

    bool ProjectExplorer::requestMacros(const std::string& key, const std::vector<std::string>& files)
    {
        if (macroRunningKey_ == key) return false;
        stopMacroWork(false);

        struct Job
        {
            std::string path;
            std::vector<std::string> args;
            std::shared_ptr<const std::string> unsaved;
        };
        std::vector<Job> jobs;
        for (const std::string& file : files) {
            jobs.push_back(Job{ file, WorkspaceInfo::instance().compileFlagsFor(file).args, WorkspaceInfo::instance().unsavedText(file) });
        }
        auto result = std::make_shared<std::vector<MacroFile>>();
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        auto done = std::make_shared<std::atomic<bool>>(false);
        macroCancel_ = cancel;
        macroDone_ = done;
        auto run = [jobs, result, cancel]() {   // each file as the editor would parse it: its flags, its text (unsaved, or on disk)
            for (const Job& job : jobs) {
                if (cancel->load()) return;
                std::string content;
                if (job.unsaved != nullptr) {
                    content = *job.unsaved;
                } else {
                    std::ifstream in(job.path, std::ios::binary);
                    content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                }
                MacroFile file;
                file.path = job.path;
                if (!cpptools::Quarantine::instance().holds(job.path, content, job.args, false)) {   // nothing recovers from a crash here
                    file.analysis = cpptools_analysis::analyzeMacros(content, job.path, cpptools::LocalFiles::instance().guard(job.path, job.args));
                }
                result->push_back(std::move(file));
            }
        };

        newui::RunLoop& current = newui::RunLoop::current();
        newui::RunLoop* loop = current ? &current : nullptr;
        if (!background_ || loop == nullptr) {
            run();
            macroKey_ = key;
            macroResult_ = result;
            return true;
        }
        macroRunningKey_ = key;
        macroThread_ = std::thread([this, run, loop, cancel, done, key, result, alive = alive_]() {
            struct Finish { std::shared_ptr<std::atomic<bool>> flag; ~Finish() { flag->store(true); } } finish{ done };
            run();
            if (cancel->load()) return;
            loop->post([this, alive, key, result, cancel]() {
                if (!alive->alive.load() || cancel->load()) return;
                macroKey_ = key;
                macroResult_ = result;
                macroRunningKey_.clear();
                rebuild();
            });
        });
        return false;
    }

    bool ProjectExplorer::analysisTarget(const std::string& what, AnalysisTarget& target, std::string& message)
    {
        if (!stats_.complete) {
            message = "Reading the project; " + what + " appear when indexing is done.";
            return false;
        }
        target.folder = macroScope_ == MacroScope::Folder;
        target.path = activeFile_;
        if (target.folder) target.path = activeFile_.empty() ? cpptools::ProjectIndex::normalizePath(root_) : fs::path(activeFile_).parent_path().generic_string();
        if (target.path.empty()) {
            message = "Open a C++ file in the editor to see its " + what + ".";
            return false;
        }

        target.key = std::string(target.folder ? "folder:" : "file:") + lowered(target.path) + "|" +
                     std::to_string(WorkspaceInfo::instance().compileSettingsVersion());
        target.files.clear();
        if (target.folder) {
            for (const std::string& file : index_->files()) {
                if (lowered(fs::path(file).parent_path().generic_string()) == lowered(target.path)) target.files.push_back(file);
            }
        } else {
            target.files.push_back(target.path);
            std::error_code ec;
            const auto stamp = fs::last_write_time(target.path, ec);
            target.key += "|" + std::to_string(ec ? 0 : stamp.time_since_epoch().count());
        }
        if (target.files.empty()) {
            message = "No C++ file is indexed in this folder.";
            return false;
        }
        // An editor's unsaved text changes the answer: the key says which version of it was analyzed.
        target.baseKey = target.key;
        if (std::any_of(target.files.begin(), target.files.end(),
                        [](const std::string& file) { return WorkspaceInfo::instance().unsavedText(file) != nullptr; })) {
            target.key += "\x1f" + std::to_string(WorkspaceInfo::instance().unsavedVersion());
        }
        return true;
    }

    ExplorerNode ProjectExplorer::buildMacroView(const std::string& filter)
    {
        AnalysisTarget target;
        std::string message;
        if (!analysisTarget("macros", target, message)) return buildMessageTree(message);

        if ((macroKey_ != target.key || macroResult_ == nullptr) && !requestMacros(target.key, target.files)) {
            if (macroResult_ == nullptr || !sameBase(target.key, macroKey_)) {
                return buildMessageTree("Analyzing " + fs::path(target.path).filename().string() + "...");
            }
        }
        return buildMacroTree(*macroResult_, root_, target.folder, filter);
    }

    void ProjectExplorer::stopTemplateWork(bool wait)
    {
        if (templateCancel_ != nullptr) templateCancel_->store(true);
        if (templateThread_.joinable()) {
            if (wait) templateThread_.join();
            else retireWorker(templateThread_, templateDone_);
        }
        templateRunningKey_.clear();
    }

    bool ProjectExplorer::requestTemplates(const std::string& key, const std::vector<std::string>& files)
    {
        if (templateRunningKey_ == key) return false;
        stopTemplateWork(false);

        struct Job
        {
            std::string path;
            std::vector<std::string> args;
            std::shared_ptr<const std::string> unsaved;
        };
        std::vector<Job> jobs;
        for (const std::string& file : files) {
            jobs.push_back(Job{ file, WorkspaceInfo::instance().compileFlagsFor(file).args, WorkspaceInfo::instance().unsavedText(file) });
        }
        // Object files, for the code size of each instantiation: only a CMake project knows where a build put them.
        std::shared_ptr<const cmakemodel::ObjectFileIndex> objects;
        std::shared_ptr<const cpptools::IncludeGraph> graph;
        std::string preferredConfiguration;
        if (cmake_ != nullptr) {
            objects = std::make_shared<const cmakemodel::ObjectFileIndex>(*cmake_);
            preferredConfiguration = pinnedConfiguration_.empty() ? cmake_->configuration : pinnedConfiguration_;
            if (stats_.complete && index_ != nullptr) {
                if (includeGraph_ == nullptr) includeGraph_ = std::make_shared<const cpptools::IncludeGraph>(*index_);
                graph = includeGraph_;
            }
        }
        auto result = std::make_shared<std::vector<TemplateFile>>();
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        auto done = std::make_shared<std::atomic<bool>>(false);
        templateCancel_ = cancel;
        templateDone_ = done;
        // Only the project's own templates: everything the standard library instantiates would drown them.
        const std::string declaredUnder = cpptools::ProjectIndex::normalizePath(root_);
        auto run = [jobs, result, cancel, declaredUnder, objects, graph, preferredConfiguration]() {   // each file as the editor would parse it: its flags, its text (unsaved, or on disk)
            for (const Job& job : jobs) {
                if (cancel->load()) return;
                std::string content;
                if (job.unsaved != nullptr) {
                    content = *job.unsaved;
                } else {
                    std::ifstream in(job.path, std::ios::binary);
                    content.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                }
                TemplateFile file;
                file.path = job.path;
                if (objects != nullptr) {
                    std::vector<std::string> inputs{ job.path };
                    if (graph != nullptr) {
                        const std::vector<std::string> included = graph->projectIncludesOf(job.path);
                        inputs.insert(inputs.end(), included.begin(), included.end());
                    }
                    file.object = chooseObjectFile(objects->find(job.path), inputs, preferredConfiguration);
                    // Text the editor holds but the disk does not is not what the build compiled.
                    if (job.unsaved != nullptr && file.object.status == ObjectChoice::Status::Found) {
                        file.object.status = ObjectChoice::Status::OutOfDate;
                    }
                }
                if (!cpptools::Quarantine::instance().holds(job.path, content, job.args, false)) {
                    file.analysis = cpptools_analysis::analyzeTemplates(content, job.path, cpptools::LocalFiles::instance().guard(job.path, job.args), declaredUnder,
                                                                        file.object.status == ObjectChoice::Status::Found ? file.object.path : std::string());
                }
                result->push_back(std::move(file));
            }
        };

        newui::RunLoop& current = newui::RunLoop::current();
        newui::RunLoop* loop = current ? &current : nullptr;
        if (!background_ || loop == nullptr) {
            run();
            templateKey_ = key;
            templateResult_ = result;
            return true;
        }
        templateRunningKey_ = key;
        templateThread_ = std::thread([this, run, loop, cancel, done, key, result, alive = alive_]() {
            struct Finish { std::shared_ptr<std::atomic<bool>> flag; ~Finish() { flag->store(true); } } finish{ done };
            run();
            if (cancel->load()) return;
            loop->post([this, alive, key, result, cancel]() {
                if (!alive->alive.load() || cancel->load()) return;
                templateKey_ = key;
                templateResult_ = result;
                templateRunningKey_.clear();
                rebuild();
            });
        });
        return false;
    }

    ExplorerNode ProjectExplorer::buildTemplateView(const std::string& filter)
    {
        AnalysisTarget target;
        std::string message;
        if (!analysisTarget("templates", target, message)) return buildMessageTree(message);

        // A folder's templates are counted per translation unit: a header is seen through the sources that include it,
        // so parsing it on its own only repeats them (and would count what it declares, like a specialization, once more).
        if (target.folder) {
            std::vector<std::string> sources;
            for (const std::string& file : target.files) {
                if (isCppSourceExtension(lowered(fs::path(file).extension().string()))) sources.push_back(file);
            }
            if (!sources.empty()) target.files = std::move(sources);
        }
        if ((templateKey_ != target.key || templateResult_ == nullptr) && !requestTemplates(target.key, target.files)) {
            // Typing only changes the text: the last result stays up (not a flash of a message) until the new one lands.
            if (templateResult_ == nullptr || !sameBase(target.key, templateKey_)) {
                return buildMessageTree("Analyzing " + fs::path(target.path).filename().string() + "...");
            }
        }
        updateConfigChoices(*templateResult_);
        return buildTemplateTree(*templateResult_, root_, target.folder, filter);
    }

    ExplorerNode ProjectExplorer::cachedTree(const std::string& key, const std::function<ExplorerNode()>& build)
    {
        if (!loading_) {
            auto found = treeCache_.find(key);
            if (found != treeCache_.end()) return *found->second;
        }
        ExplorerNode tree = build();
        if (!loading_) {
            if (treeCache_.size() >= 8) treeCache_.clear();   // filters come and go: keep it small
            treeCache_[key] = std::make_shared<const ExplorerNode>(tree);
        }
        return tree;
    }

    ExplorerNode ProjectExplorer::buildAnalysisTree(const std::string& filter)
    {
        if (root_.empty()) return buildMessageTree("Open a folder or solution.");
        switch (analysisTab_) {
            case AnalysisTab::Includes:
                if (!stats_.complete) return buildMessageTree("Reading the project; includes appear when indexing is done.");
                if (includeGraph_ == nullptr) includeGraph_ = std::make_shared<const cpptools::IncludeGraph>(*index_);
                return cachedTree(std::string("includes|") + (includeView_ == IncludeView::Impact ? "impact|" : "files|") + filter, [&]() {
                    return includeView_ == IncludeView::Impact ? buildIncludeImpactTree(includeGraph_, root_, filter)
                                                               : buildIncludeFileTree(includeGraph_, root_, filter);
                });
            case AnalysisTab::Macros:
                return buildMacroView(filter);
            case AnalysisTab::Templates:
                return buildTemplateView(filter);
        }
        return ExplorerNode();
    }

    bool ProjectExplorer::activate(const std::vector<std::size_t>& path)
    {
        if (model_ == nullptr) return false;
        const ExplorerNode* node = model_->nodeAt(path);
        if (node == nullptr || node->path.empty() || node->kind == ExplorerNode::Kind::Folder) return false;
        return open_ ? open_(node->path, node->line, node->endLine, node->column, node->endColumn) : false;
    }

    newui::SyncReturn ProjectExplorer::handleDoubleClick(newui::View&, const newui::Point&, std::uint32_t, std::uint32_t)
    {
        auto path = tree_->selectedPath();
        if (!path) return newui::SyncReturn::Ignored;
        return activate(*path) ? newui::SyncReturn::Handled : newui::SyncReturn::Ignored;
    }

    void ProjectExplorer::stopWork()
    {
        if (alive_) alive_->cancel.store(true);
        if (worker_.joinable()) worker_.join();
    }

    void ProjectExplorer::waitForIndexing()
    {
        if (worker_.joinable()) worker_.join();
    }

    void ProjectExplorer::applyFound(const std::shared_ptr<Found>& found)
    {
        StallLog stall(std::string("applyFound(") + (found->final ? "final" : found->model != nullptr ? "model" : found->stats != nullptr ? "stats" : "progress") + ")");
        if (!found->replyDir.empty()) pendingReplyDir_ = found->replyDir;
        if (found->model != nullptr) {
            cmake_ = found->model;
            buildDir_ = found->buildDir;
            loadedReplyIndex_ = latestReplyIndex(found->replyDir);
            note_.clear();
            auto products = std::make_shared<FileProducts>();
            products->known = true;
            for (const cmakemodel::Target& target : cmake_->targets) {
                if (target.kind == cmakemodel::ProductKind::Generated || target.kind == cmakemodel::ProductKind::Input) continue;
                if (isExternalTarget(target, *cmake_)) continue;
                for (const cmakemodel::SourceFile& source : cmake_->allSources(target)) {
                    const std::string path = isAbsolute(source.path) ? source.path : cmake_->sourceDir + "/" + source.path;
                    std::vector<std::string>& names = products->byPath[lowered(cpptools::ProjectIndex::normalizePath(path))];
                    if (std::find(names.begin(), names.end(), target.name) == names.end()) names.push_back(target.name);
                }
            }
            products_ = std::move(products);
            project_->cmakeRead(cmake_);
            rebuild();
        } else if (!found->note.empty()) {
            note_ = found->note;
            rebuild();
        }

        if (found->settings != nullptr) {
            WorkspaceInfo::instance().setCompileSettings(found->settings);   // the open editors take their flags from it too
        }
        if (found->stats != nullptr) {
            stats_ = *found->stats;
            if (showInfo_) rebuild();
        }
        if (found->progress != Found::kKeep) setProgress(found->progress);
        if (found->final) setProgress(0.0f);

        if (!found->status.empty()) {
            std::string text = found->status;
            if (cmake_ != nullptr && found->final) {
                text += "   CMake: " + fs::path(buildDir_).filename().string() +
                        (cmake_->configuration.empty() ? std::string() : " (" + cmake_->configuration + ")");
            } else if (found->final) {
                text += "   No CMake build tree";
            }
            setStatus(text);
        }
        if (found->final) {
            loading_ = false;
            dropTrees();   // the index changed
            // Watching starts once the first load is done, so indexing is never competing with (or redone for) events.
            startWatching();
            if (!pendingReplyDir_.empty()) watchReply(pendingReplyDir_);
            includeGraph_.reset();   // the index is complete: the next Analysis view reads it afresh
            collectProblems();
            rebuild();
            refreshClassesIfWanted();
            if (refreshFull_ || !refreshModified_.empty()) {   // changes that came in during the load
                const bool full = refreshFull_;
                std::set<std::string> modified = std::move(refreshModified_);
                refreshFull_ = false;
                refreshModified_.clear();
                refresh(full, std::move(modified));
            }
        }
    }

    ProjectExplorer::DiskChanges ProjectExplorer::summarizeChanges(const newui::FileWatcher::Changes& changes)
    {
        using Action = newui::FileWatcher::Action;
        DiskChanges summary;
        for (const newui::FileWatcher::Change& change : changes) {
            if (change.action != Action::Modified) {
                summary.full = true;   // a file came, went or moved (or events were lost): the listings changed
                continue;
            }
            const std::string ext = extensionOf(change.path);
            if (lowered(fs::path(change.path).filename().string()) == "cmakelists.txt" || ext == ".cmake") {
                summary.full = true;   // the description of the build may be out of date
            } else if (isIndexedExtension(ext)) {
                summary.modified.insert(change.path);
            }   // any other file's contents are not shown
        }
        return summary;
    }

    bool ProjectExplorer::watchIgnores(const std::string& root, const std::string& path)
    {
        const std::string base = newui::normalizePath(root);
        if (path.size() <= base.size() + 1) return true;
        std::size_t start = base.size() + 1;
        while (start < path.size()) {
            const std::size_t slash = path.find('/', start);
            const std::string name = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
            if (!name.empty() && (name.front() == '.' || isSkippedExplorerFolder(name))) return true;
            if (slash == std::string::npos) return isSkippedExplorerFile(name);
            start = slash + 1;
        }
        return false;
    }

    std::string ProjectExplorer::latestReplyIndex(const std::string& replyDir)
    {
        std::string latest;
        std::error_code ec;
        for (fs::directory_iterator it(fs::path(replyDir) / "reply", ec), end; !ec && it != end; it.increment(ec)) {
            const std::string name = it->path().filename().string();
            if (name.compare(0, 6, "index-") == 0 && extensionOf(name) == ".json" && name > latest) latest = name;   // stamped names sort by time
        }
        return latest;
    }

    void ProjectExplorer::watchReply(const std::string& replyDir)
    {
        if (watcher_ == nullptr || replyDir == replyDir_) return;
        if (replyWatch_ != newui::FileWatcher::kInvalidWatch) watcher_->unwatch(replyWatch_);
        replyDir_ = replyDir;
        newui::FileWatcher::Options options;
        options.debounce = std::chrono::milliseconds(400);
        replyWatch_ = watcher_->watch(replyDir, options);
    }

    void ProjectExplorer::startWatching()
    {
        if (watcher_ != nullptr || !background_ || loop_ == nullptr || root_.empty()) return;
        watcher_ = std::make_unique<newui::FileWatcher>(*loop_);
        watcherConnection_ = watcher_->onChanged.add(this, &ProjectExplorer::handleDiskChanges);
        newui::FileWatcher::Options options;
        options.debounce = std::chrono::milliseconds(400);   // a build or checkout is one batch, not hundreds
        options.ignore = [root = root_](const std::string& path) { return watchIgnores(root, path); };
        if (watcher_->watch(root_, options) == newui::FileWatcher::kInvalidWatch) watcher_.reset();
    }

    newui::SyncReturn ProjectExplorer::handleDiskChanges(newui::FileWatcher&, const newui::FileWatcher::Changes& changes)
    {
        newui::FileWatcher::Changes projectChanges;
        bool replyTouched = false;
        for (const newui::FileWatcher::Change& change : changes) {
            if (!replyDir_.empty() && change.path.compare(0, replyDir_.size(), replyDir_) == 0) replyTouched = true;
            else projectChanges.push_back(change);
        }
        if (!projectChanges.empty()) {
            project_->filesChanged();
            onDiskChanges(*this, projectChanges);
        }
        DiskChanges summary = summarizeChanges(projectChanges);
        // CMake configured again (here or elsewhere): its description of the build has a new index. Our own
        // load rewrites it too, which is why nothing is done during one.
        if (replyTouched && !loading_ && latestReplyIndex(replyDir_) != loadedReplyIndex_) summary.full = true;
        if (!summary.any()) return newui::SyncReturn::Ignored;
        if (loading_) {   // the load in progress may or may not have seen these: redo them once it ends
            refreshFull_ = refreshFull_ || summary.full;
            refreshModified_.insert(summary.modified.begin(), summary.modified.end());
        } else {
            refresh(summary.full, std::move(summary.modified));
        }
        return newui::SyncReturn::Handled;
    }

    void ProjectExplorer::refresh(bool full, std::set<std::string> modified)
    {
        if (full) startWork();   // re-reads the CMake description and the folders; a file that did not change costs a stat
        else refreshModified(std::move(modified));
    }

    void ProjectExplorer::readAgain(const std::string& path)
    {
        const std::set<std::string> files{ cpptools::ProjectIndex::normalizePath(path) };
        if (loading_) {
            refreshModified_.insert(files.begin(), files.end());
        } else {
            refreshModified(files);
        }
    }

    void ProjectExplorer::refreshModified(std::set<std::string> modified)
    {
        std::vector<std::string> files;
        for (const std::string& path : modified) {
            if (index_->hasFile(path)) files.push_back(path);   // a stray file is not part of the project
        }
        if (files.empty() || loop_ == nullptr) return;
        stopWork();
        alive_->cancel.store(false);
        loading_ = true;
        classFiles_.insert(files.begin(), files.end());   // their classes follow once they are re-read
        worker_ = std::thread([this, files, stats = stats_, index = index_, alive = alive_, loop = loop_]() mutable {
            for (const std::string& file : files) {
                if (alive->cancel.load()) return;
                index->updateFile(file);
            }
            // The info view's counts follow what was just read.
            summarizeIndex(*index, stats);
            stats.parsed = files.size();
            stats.upToDate = index->fileCount() > files.size() ? index->fileCount() - files.size() : 0;
            stats.failed = 0;
            auto done = std::make_shared<Found>();
            done->final = true;
            done->stats = std::make_shared<ProjectStats>(std::move(stats));
            loop->post([this, alive, done]() {
                if (alive->alive.load()) applyFound(done);
            });
        });
    }

    void ProjectExplorer::collectProblems()
    {
        StallLog stall("collectProblems");
        using Badge = ExplorerNode::Badge;
        auto problems = std::make_shared<FileProblems>();
        const std::string rootKey = lowered(cpptools::ProjectIndex::normalizePath(root_));
        // Marks a file and each folder above it up to the root with the worst badge seen.
        auto mark = [&](std::string key, Badge badge) {
            while (key.size() >= rootKey.size()) {
                Badge& slot = problems->worst[key];
                if (badge == Badge::Error || slot == Badge::None) slot = badge;
                const std::size_t slash = key.find_last_of('/');
                if (slash == std::string::npos) break;
                key.resize(slash);
            }
        };
        const std::vector<std::string> files = index_->files();
        std::set<std::string> included;   // every file some indexed file includes
        for (const std::string& file : files) {
            for (const cpptools::IncludeEdge& edge : index_->includesOf(file)) {
                included.insert(lowered(cpptools::ProjectIndex::normalizePath(edge.included)));
            }
        }
        for (const std::string& file : files) {
            const cpptools::ProjectIndex::Problems found = index_->problemsIn(file);
            const std::string key = lowered(cpptools::ProjectIndex::normalizePath(file));
            if (found.errors == 0 && found.warnings == 0 && found.unresolvedIncludes == 0) {
                // a header nothing includes; only the file is marked, a folder of them is not a problem
                const std::string ext = extensionOf(file);
                if ((ext == ".h" || ext == ".hpp" || ext == ".hxx") && included.count(key) == 0) {
                    problems->worst[key] = Badge::Unreferenced;
                }
                continue;
            }
            // A header libclang cannot find leaves its names undeclared, and every use of one is another error, so
            // a file with an unresolved include is only a warning: the cause is the flags, not the code.
            mark(key, found.errors > 0 && found.unresolvedIncludes == 0 ? Badge::Error : Badge::Warning);
        }

        // CMake's side: a CMakeLists.txt whose target names a source that is not on disk.
        if (cmake_ != nullptr) {
            std::error_code ec;
            for (const cmakemodel::Target& target : cmake_->targets) {
                if (target.kind == cmakemodel::ProductKind::Generated || target.kind == cmakemodel::ProductKind::Input) continue;
                if (isExternalTarget(target, *cmake_)) continue;
                for (const cmakemodel::SourceFile& source : target.sources) {
                    if (source.generated) continue;
                    const std::string path = isAbsolute(source.path) ? source.path : cmake_->sourceDir + "/" + source.path;
                    if (fs::exists(path, ec)) continue;
                    const std::string list = cmake_->sourceDir + (target.directory.empty() || target.directory == "." ? "" : "/" + target.directory) + "/CMakeLists.txt";
                    mark(lowered(cpptools::ProjectIndex::normalizePath(list)), Badge::Error);
                    break;
                }
            }
        }
        problems_ = std::move(problems);
    }

    void ProjectExplorer::startWork()
    {
        stopWork();
        alive_->cancel.store(false);
        loading_ = true;
        classFull_ = true;   // everything may be re-read: the class model is rebuilt when the load is done

        // The loop may not have been pumping when this was constructed (a plain newui app builds its views
        // first), so look again now; with none running the work falls back to this thread.
        newui::RunLoop& current = newui::RunLoop::current();
        loop_ = current ? &current : nullptr;

        const std::string root = root_;
        cpptools::LocalFiles::instance().setRoots({ root });   // before any parse of its files
        const std::string preferredBuildDir = preferredBuildDir_;
        loadedTreeKey_ = findBuildTree(root, preferredBuildDir).key();
        const std::string configuration = WorkspaceInfo::instance().configuration();
        std::shared_ptr<Alive> alive = alive_;
        std::shared_ptr<cpptools::ProjectIndex> index = index_;
        newui::RunLoop* loop = loop_;
        const bool inBackground = background_ && loop != nullptr;

        auto deliver = [this, alive, loop, inBackground](std::shared_ptr<Found> found) {
            auto apply = [this, alive, found]() {
                if (alive->alive.load()) applyFound(found);
            };
            if (inBackground) loop->post(apply);
            else apply();
        };

        auto job = [root, preferredBuildDir, configuration, alive, index, deliver]() {   // all on the worker
            // The CMake build tree first: the product views and the Files badges need only that.
            using Clock = std::chrono::steady_clock;
            auto since = [](Clock::time_point start) {
                return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
            };
            const Clock::time_point began = Clock::now();
            ProjectStats stats;
            stats.root = root;
            auto publish = [&](Found& found) {
                stats.totalMs = since(began);
                found.stats = std::make_shared<ProjectStats>(stats);
            };

            // Pass 1: the top-level folders, counted a folder per task on several threads.
            {
                const Clock::time_point start = Clock::now();
                stats.scan = scanProjectFolders(root,
                    [&](std::size_t done, std::size_t total, const std::string& folder) {
                        auto update = std::make_shared<Found>();
                        update->status = "Scanning folders (" + std::to_string(done) + " of " + std::to_string(total) + "): " + folder + "/";
                        update->progress = total > 0 ? static_cast<float>(done) / static_cast<float>(total) : 0.0f;
                        deliver(update);
                    },
                    &alive->cancel);
                stats.scanMs = since(start);
            }
            if (alive->cancel.load()) return;

            // Pass 2: what CMake says is built, then the index.
            auto first = std::make_shared<Found>();
            {
                auto reading = std::make_shared<Found>();
                reading->status = "Reading the CMake build...";
                reading->progress = Found::kBusy;
                publish(*reading);
                deliver(reading);
            }
            const Clock::time_point cmakeStart = Clock::now();
            const BuildTree build = findBuildTree(root, preferredBuildDir);
            if (!build.dir.empty()) first->replyDir = build.dir + "/.cmake/api/v1";
            std::string buildNote;   // said beside the counts when the description is incomplete
            if (build.dir.empty()) {
                first->note = "No CMake build folder found in this workspace.";
            } else if (!build.hasReply) {
                std::string ignored;
                cmakemodel::requestQueries(build.dir, &ignored);
                first->note = "CMake has not described this build yet: configure the project once and it will appear here.";
            } else {
                cmakemodel::LoadResult loaded = cmakemodel::loadFileApi(build.dir, configuration);
                // A reply with files missing (a configure rewrote the folder) is repaired by configuring again.
                if ((!loaded.ok() || loaded.skipped > 0) && !loaded.cmakeExe.empty() && !alive->cancel.load()) {
                    auto refreshing = std::make_shared<Found>();
                    refreshing->status = "Refreshing CMake's description of the build (configuring)...";
                    deliver(refreshing);
                    const Clock::time_point refreshStart = Clock::now();
                    if (runCMakeConfigure(loaded.cmakeExe, root, build.dir, alive->cancel)) {
                        loaded = cmakemodel::loadFileApi(build.dir, configuration);
                    }
                    stats.cmakeRefreshMs = since(refreshStart);
                }
                if (loaded.ok()) {
                    stats.targets = loaded.model.targets.size();
                    stats.targetsMissing = static_cast<std::size_t>(loaded.skipped);
                    stats.buildDir = build.dir;
                    stats.configuration = loaded.model.configuration;
                    first->model = std::make_shared<cmakemodel::Model>(std::move(loaded.model));
                    first->buildDir = build.dir;
                    if (loaded.skipped > 0) buildNote = std::to_string(loaded.skipped) + " targets missing from CMake's reply";
                } else {
                    first->note = loaded.error;
                    buildNote = loaded.error;
                }
            }
            stats.cmakeMs = since(cmakeStart) - stats.cmakeRefreshMs;
            first->status = "Loading the index cache...";
            first->progress = Found::kBusy;
            publish(*first);
            deliver(first);
            if (alive->cancel.load()) return;

            const std::vector<std::string> files = filesToIndex(root, first->model.get());
            stats.filesToIndex = files.size();
            for (const std::string& known : index->files()) {   // a file deleted since the last pass
                std::error_code existsEc;
                if (!fs::exists(known, existsEc)) index->removeFile(known);
            }
            // What the explorer never reads (3rdparty/, build output, dot folders) is not the project either: newui's
            // classes there are a library's, with their bases recorded at index time.
            index->setMaxFileSize(static_cast<std::uint64_t>(Settings::instance().getInt(Settings::kLargeFileAnalysisMb, 0, Settings::kMaxLargeFileMb)) * 1024 * 1024);
            index->setRoots({ root }, [](const std::string& name) { return name.front() == '.' || isSkippedExplorerFolder(name); });
            std::shared_ptr<const cmakemodel::CompileSettingsIndex> settings;   // how the build compiles each file
            if (first->model != nullptr) {
                // What the build really compiles a file with: its target's include folders and definitions, added to the
                // flags found the usual way (compile_commands.json), which may not cover a target (it did not cover
                // the tests, the codegen library, or the generated headers) and so miss a -D or a -I.
                settings = std::make_shared<const cmakemodel::CompileSettingsIndex>(*first->model);
                index->setFlagsProvider([settings](const std::string& file) { return compileFlagsWithBuild(file, settings.get()).args; });
                // Also handed to the editors, so their squiggles agree with this index. A delivery of its own: `first`
                // went to the UI thread already, and is not to be written to from here.
                auto flagsSource = std::make_shared<Found>();
                flagsSource->settings = settings;
                deliver(flagsSource);
            }
            const std::string cache = cachePathFor(root);
            {
                const Clock::time_point start = Clock::now();
                if (!cache.empty()) index->load(cache);
                stats.cacheLoadMs = since(start);
            }

            // A header no target lists is compiled as part of what includes it: give it that file's settings. Needs the
            // include edges, so once from the cache (a header parsed with these settings last time is then up to date)
            // and again after the files are parsed, for the ones that were new or changed.
            std::set<std::string> borrowedHeaders;
            auto borrowHeaders = [&]() -> std::vector<std::string> {
                if (settings == nullptr) return {};
                auto withHeaders = std::make_shared<cmakemodel::CompileSettingsIndex>(*settings);
                std::vector<std::string> all;
                borrowHeaderSettings(*index, *withHeaders, &all);
                std::vector<std::string> fresh;
                for (const std::string& header : all) {
                    if (borrowedHeaders.insert(header).second) fresh.push_back(header);
                }
                if (fresh.empty()) return fresh;
                index->setFlagsProvider([withHeaders](const std::string& file) { return compileFlagsWithBuild(file, withHeaders.get()).args; });
                auto flagsSource = std::make_shared<Found>();
                flagsSource->settings = withHeaders;
                deliver(flagsSource);
                return fresh;
            };
            borrowHeaders();

            // Half the cores: with all but one busy, the UI thread was starved (gaps of up to 2 s on a cold load).
            const unsigned cores = std::thread::hardware_concurrency();
            const unsigned fileCount = files.size() > 1 ? static_cast<unsigned>(files.size()) : 1u;
            const unsigned half = cores / 2 < fileCount ? cores / 2 : fileCount;
            stats.indexThreads = half > 1u ? half : 1u;
            const Clock::time_point indexStart = Clock::now();
            Clock::time_point lastSave = indexStart;
            cpptools::IndexProgress result = index->indexFiles(files,
                [&](const cpptools::IndexProgress& progress) {
                    if (alive->cancel.load() || !alive->alive.load()) return false;
                    // A long first read is saved as it goes, so closing the app part way does not start over.
                    if (!cache.empty() && progress.done != progress.total && since(lastSave) >= kSaveEveryMs) {
                        index->save(cache);
                        lastSave = Clock::now();
                    }
                    if (progress.done % 5 == 0 && progress.done != progress.total) {
                        auto update = std::make_shared<Found>();
                        update->status = "Indexing " + std::to_string(progress.done) + " of " + std::to_string(progress.total) +
                                         ": " + fs::path(progress.current).filename().string();
                        update->progress = progress.total > 0 ? static_cast<float>(progress.done) / static_cast<float>(progress.total) : 0.0f;
                        deliver(update);
                    }
                    return true;
                },
                stats.indexThreads);
            if (alive->cancel.load()) return;
            const std::vector<std::string> reread = borrowHeaders();
            if (!reread.empty()) {   // their flags changed, so the index parses them again
                const cpptools::IndexProgress again = index->indexFiles(reread,
                    [&](const cpptools::IndexProgress& progress) {
                        if (alive->cancel.load() || !alive->alive.load()) return false;
                        auto update = std::make_shared<Found>();
                        update->status = "Reading headers with the settings of what includes them (" + std::to_string(progress.done) + " of " +
                                         std::to_string(progress.total) + ")";
                        update->progress = progress.total > 0 ? static_cast<float>(progress.done) / static_cast<float>(progress.total) : 0.0f;
                        deliver(update);
                        return true;
                    },
                    stats.indexThreads);
                result.parsed += again.parsed;
                result.failed += again.failed;
                result.reread.insert(result.reread.end(), again.reread.begin(), again.reread.end());
                if (alive->cancel.load()) return;
            }
            stats.indexMs = since(indexStart);
            if (result.reread.size() <= 5) {   // a warm open reads next to nothing: say what it did read
                for (const std::string& file : result.reread) log(cpptools::Severity::Note, "ProjectExplorer: index read " + file);
            }
            stats.filesToIndex = result.total;   // CMake lists a shared source once per target; the index counts it once
            if (!cache.empty()) index->save(cache);

            summarizeIndex(*index, stats);
            const std::size_t symbols = stats.symbols;
            stats.parsed = result.parsed;
            stats.upToDate = result.skipped;
            stats.failed = result.failed;
            stats.complete = true;
            auto done = std::make_shared<Found>();
            publish(*done);
            done->final = true;
            done->status = std::to_string(result.total) + " files, " + std::to_string(symbols) + " symbols";
            if (result.failed > 0) done->status += ", " + std::to_string(result.failed) + " not read";
            if (!buildNote.empty()) done->status += " (" + buildNote + ")";
            deliver(done);
        };

        if (inBackground) worker_ = std::thread(job);
        else job();
    }
}
