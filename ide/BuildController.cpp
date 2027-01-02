#include "BuildController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "InstallerSettingsDialog.h"
#include "LanguageController.h"
#include "OutputController.h"

#include <ClassEdits.h>
#include <CppEditor.h>
#include <DocumentEditService.h>
#include <Settings.h>
#include <WorkspaceInfo.h>

#include <build/bobbackend.h>
#include <build/cmakebackend.h>
#include <build/directories.h>
#include <build/installer.h>
#include <build/installerconfig.h>

#include <cpptools/compileflags.h>

#include <newui/bundle.h>
#include <newui/controls.h>
#include <newui/dockcontroller.h>
#include <newui/fontmanager.h>
#include <newui/layout.h>
#include <newui/menus.h>
#include <newui/runloop.h>
#include <newui/texthistory.h>
#include <newui/utils.h>

#include <shellapi.h>

#include <algorithm>
#include <fstream>

namespace codetools
{
    namespace
    {
        std::filesystem::path devEnvCachePath()
        {
            const std::string folder = newui::SpecialFolders::localAppData();
            return folder.empty() ? std::filesystem::path() : std::filesystem::u8path(folder) / "codetools" / "devenv.txt";
        }

        // Diagnostics compare without their fixes.
        bool sameFixes(const std::vector<build::Diagnostic>& a, const std::vector<build::Diagnostic>& b)
        {
            const auto same = [](const build::FixIt& x, const build::FixIt& y) {
                return x == y && x.line == y.line && x.column == y.column && x.endLine == y.endLine && x.endColumn == y.endColumn && x.context == y.context;
            };
            return std::equal(a.begin(), a.end(), b.begin(), b.end(), [&same](const build::Diagnostic& x, const build::Diagnostic& y) {
                return std::equal(x.fixes.begin(), x.fixes.end(), y.fixes.begin(), y.fixes.end(), same);
            });
        }

        // A panel whose body is a view loaded from a .newui fragment; null when the fragment is missing.
        newui::SubView* loadPanelBody(const char* name)
        {
            newui::View* loaded = newui::Bundle::instance().loadView(name);
            auto* sub = dynamic_cast<newui::SubView*>(loaded);
            if (sub == nullptr && loaded != nullptr)
            {
                loaded->destroy();
                delete loaded;
            }
            if (sub != nullptr)
            {
                sub->setLayoutParams(std::make_unique<newui::FlexLayoutParams>(1.0f));
            }
            return sub;
        }

        void addPanel(IdeContext& context, const char* id, const char* title, newui::SubView* body)
        {
            auto* panel = new newui::Panel(id, title, newui::PanelBody::Fill);
            if (body != nullptr)
            {
                panel->body().addChild(body);
            }
            newui::PanelSpec spec;
            spec.id = id;
            spec.title = title;
            spec.side = newui::DockSide::Bottom;
            spec.panel = panel;
            context.docks->add(spec);
        }
    }

    // ---- ProblemsTableModel ----

    void ProblemsTableModel::set(const std::vector<build::Diagnostic>& all)
    {
        all_ = all;
        rows_.clear();
        for (const build::Diagnostic& d : all)
        {
            if (d.severity != build::Severity::Note)
            {
                rows_.push_back(d);
            }
        }
        onChanged(*this);
    }

    std::string ProblemsTableModel::columnTitle(std::size_t column) const
    {
        static const char* const titles[] = {"Type", "Code", "Description", "File", "Line"};
        return column < 5 ? titles[column] : "";
    }

    std::any ProblemsTableModel::value(const std::any& key)
    {
        const auto* cell = std::any_cast<std::pair<std::size_t, std::size_t>>(&key);
        if (cell == nullptr || cell->first >= rows_.size())
        {
            return std::any();
        }
        const build::Diagnostic& d = rows_[cell->first];
        switch (cell->second)
        {
        case 0: return std::string(build::severityName(d.severity));
        case 1: return d.code;
        case 2:
        {
            std::string text = d.message;
            for (const build::FixIt& fix : d.fixes)
            {
                text += "  (fix: replace '" + fix.replace + "' with '" + fix.with + "')";
            }
            return text;
        }
        case 3: return d.file.empty() ? std::string() : newui::wideToUtf8(d.file.filename().wstring());
        case 4: return d.line > 0 ? std::to_string(d.line) : std::string();
        }
        return std::any();
    }

    // ---- BuildController ----

    BuildController::BuildController() : session_(devEnvCachePath())
    {
    }

    BuildController::~BuildController() = default;

    void BuildController::bind(IdeContext& context)
    {
        context_ = &context;
        // What the checks after a class edit found (CL-3a) is listed with the build's problems, first.
        connect(context.documents->classEdits().onChanged, [this](newui::Model& sender) {
            const auto& edits = static_cast<CodeToolsVsix::ClassEdits&>(sender);
            std::vector<build::Diagnostic> found;
            for (const CodeToolsVsix::EditDiagnostic& d : edits.diagnostics())
            {
                build::Diagnostic row;
                row.severity = d.isError ? build::Severity::Error : build::Severity::Warning;
                row.file = std::filesystem::path(d.path);
                row.line = static_cast<std::uint32_t>(d.line);
                row.column = static_cast<std::uint32_t>(d.column);
                row.code = "class edit";
                row.message = d.message;
                row.tool = "class edit";
                found.push_back(std::move(row));
            }
            if (found != editProblems_)
            {
                editProblems_ = std::move(found);
                seenProblems_ = static_cast<std::size_t>(-1);   // the next poll shows them
                seenVersion_ = kNoVersion;                      // even with no build since
            }
            return newui::SyncReturn::Handled;
        });

        applyDirectories();
        connect(CodeToolsVsix::Settings::instance().onChanged, [this](CodeToolsVsix::Settings&, const std::string&) {
            applyDirectories();
            return newui::SyncReturn::Handled;
        });

        newui::SubView* buildBody = loadPanelBody("buildpanel");
        newui::SubView* problemsBody = loadPanelBody("problemspanel");
        if (buildBody == nullptr || problemsBody == nullptr)
        {
            OutputController::append("build: could not load buildpanel.newui / problemspanel.newui");
        }
        if (buildBody != nullptr)
        {
            statusLabel_ = buildBody->findView<newui::Label>("buildStatus");
            createBobButton_ = buildBody->findView<newui::Button>("buildCreateBobButton");
            if (createBobButton_ != nullptr)
            {
                createBobButton_->onClick.add([this](newui::Control&) {
                    context_->commands->run("build.createBobProject");
                    return newui::SyncReturn::Handled;
                });
            }
            output_ = buildBody->findView<newui::TextControl>("buildOutput");
            if (auto* scroll = buildBody->findView<newui::ScrollView>("buildOutputScroll"))
            {
                scroll->vBar()->useFluentStyle(true);
                scroll->hBar()->useFluentStyle(true);
            }
            cancelButton_ = buildBody->findView<newui::Button>("buildCancelButton");
            if (cancelButton_ != nullptr)
            {
                connect(cancelButton_->onClick, [this](newui::Control&) {
                    context_->commands->run("build.cancel");
                    return newui::SyncReturn::Handled;
                });
            }
        }
        if (output_ != nullptr)
        {
            output_->setFont(newui::FontManager::monospaceFont(12.0f));
            output_->inputTraits().setReadOnly(true);
        }
        if (problemsBody != nullptr)
        {
            problemsSummary_ = problemsBody->findView<newui::Label>("problemsSummary");
            problemsView_ = problemsBody->findView<newui::TableView>("problemsTable");
            if (auto* scroll = problemsBody->findView<newui::ScrollView>("problemsTableScroll"))
            {
                scroll->vBar()->useFluentStyle(true);
                scroll->hBar()->useFluentStyle(true);
            }
            fixButton_ = problemsBody->findView<newui::Button>("problemsFixButton");
            fixAllButton_ = problemsBody->findView<newui::Button>("problemsFixAllButton");
            applyFixButton_ = problemsBody->findView<newui::Button>("problemsApplyFixButton");
            if (applyFixButton_ != nullptr)
            {
                connect(applyFixButton_->onClick, [this](newui::Control&) {
                    const std::optional<std::size_t> row = selectedProblem();
                    if (!row)
                    {
                        return newui::SyncReturn::Ignored;
                    }
                    const build::Diagnostic problem = problemsModel_->rows()[*row];
                    const std::optional<std::size_t> fix = rangedFix(problem);
                    newui::RunLoop::current().post(this, [this, problem, fix]() {   // after the click
                        std::string why;
                        if (!fix || !applyFix(problem, *fix, why))
                        {
                            context_->status("Fix not applied: " + (fix ? why : std::string("this problem has no fix with a place")));
                        }
                    });
                    return newui::SyncReturn::Handled;
                });
            }
            for (const auto& [button, command] : {std::make_pair(fixButton_, "claude.fixProblem"), std::make_pair(fixAllButton_, "claude.fixBuildErrors")})
            {
                if (button != nullptr)
                {
                    button->onClick.add([this, id = std::string(command)](newui::Control&) {
                        context_->commands->run(id);
                        return newui::SyncReturn::Handled;
                    });
                }
            }
        }
        if (problemsView_ != nullptr)
        {
            problemsModel_ = new ProblemsTableModel();
            problemsView_->setModel(problemsModel_);
            problemsView_->controller().setRowHeaderWidth(0.0f);
            problemsView_->controller().setColumnWidth(0, 64.0f);
            problemsView_->controller().setColumnWidth(1, 70.0f);
            problemsView_->controller().setColumnWidth(2, 560.0f);
            problemsView_->controller().setColumnWidth(3, 180.0f);
            problemsView_->controller().setColumnWidth(4, 50.0f);
            problemsView_->onSelectionChanged.add([this](newui::TableView& view) {
                updateFixButtons();
                if (updating_ || !view.hasActiveCell())
                {
                    return newui::SyncReturn::Ignored;
                }
                openProblem(view.activeRow());
                return newui::SyncReturn::Handled;
            });
        }
        addPanel(context, "build", "Build", buildBody);
        addPanel(context, "problems", "Problems", problemsBody);

        CommandsController& commands = *context.commands;
        const auto idle = [this]() { return !session_.status().running; };
        // On the host only the user starts one: it runs what the project's files say.
        const auto userOnlyOnHost = [this](Command command) {
            command.usesHost = [this]() { return buildsThere(); };
            return command;
        };
        const auto start = [this](build::Action action) {
            return [this, action]() {
                std::string error;
                if (!run(action, "", error))
                {
                    context_->status(error);
                }
            };
        };
        commands.add(userOnlyOnHost(withIcon("Images/icons/toolbar/configure.svg", mcpSafe({"build.configure", start(build::Action::Configure), idle}))));
        commands.add(userOnlyOnHost(withIcon("Images/icons/toolbar/build.svg", mcpSafe({"build.build", start(build::Action::Build), idle, newui::vkLetterB, newui::kmCtrl | newui::kmShift}))));
        commands.add(userOnlyOnHost(withIcon("Images/icons/toolbar/rebuild.svg", mcpSafe({"build.rebuild", start(build::Action::Rebuild), idle}))));
        commands.add(userOnlyOnHost(withIcon("Images/icons/toolbar/clean.svg", mcpSafe({"build.clean", start(build::Action::Clean), idle}))));
        // Not for MCP: the first two can open a dialog.
        commands.add({"build.installer", [this]() { buildInstaller(); }, [this, idle]() { return idle() && session_.backend() != nullptr && !onHost(); }});
        commands.add({"build.installerSettings", [this]() { editInstallerSettings(); }, [this]() { return !session_.folder().empty(); }});
        commands.add({"build.showInstaller", [this]() { showInstaller(); }, [this]() {
            std::error_code ec;
            return !installerFile().empty() && std::filesystem::exists(installerFile(), ec);
        }});
        commands.add(withIcon("Images/icons/toolbar/cancel.svg", mcpSafe({"build.cancel", [this]() { session_.cancel(); }, [this]() { return session_.status().running; }})));
        commands.add(mcpSafe({"build.createBobProject", [this]() { createBobProject(); }, [this]() { return !session_.folder().empty(); }}));
        commands.add(mcpSafe({"view.build", [this]() { context_->docks->showPanel("build"); }}));
        commands.add(mcpSafe({"view.problems", [this]() { context_->docks->showPanel("problems"); }}));
        commands.add(mcpSafe({"edit.quickFix", [this]() { showQuickFixes(); },
                              [this]() { return dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->tabs().activeEditor()) != nullptr; },
                              newui::vkPeriod, newui::kmCtrl}));
        updateFixButtons();
        connect(context.documents->onActiveCaretLine, [this](DocumentsController&, const std::wstring&, std::size_t) {
            updateFixMarksSoon();
            return newui::SyncReturn::Ignored;
        });
        connect(context.documents->onEditorCreated, [this](DocumentsController&) {
            newui::RunLoop::current().post(this, [this]() { connectFixMarks(); });   // the tab has it by then
            return newui::SyncReturn::Ignored;
        });
    }

    ToolbarSpec BuildController::toolbar()
    {
        const auto idle = [this]() { return !session_.status().running; };
        ToolbarDropDown presets;
        presets.name = "buildPreset";
        presets.tooltip = "Preset to build with";
        presets.width = kPresetWidth;
        presets.rows = [this]() { return presetRows_; };
        presets.selected = [this]() { return presetRow_; };
        presets.pick = [this](std::size_t row) {
            if (row < choiceIds_.size())
            {
                select(std::string(choiceIds_[row]));   // a copy: selecting may read the choices again
            }
        };
        presets.enabled = idle;
        ToolbarDropDown targets;
        targets.name = "buildTarget";
        targets.tooltip = "Target to build and start";
        targets.width = kTargetWidth;
        targets.rows = [this]() { return targetRows_; };
        targets.selected = [this]() { return targetRow_; };
        targets.pick = [this](std::size_t row) {
            if (row < targetNames_.size())
            {
                selectTarget(std::string(targetNames_[row]));
            }
        };
        targets.enabled = idle;
        ToolbarSpec spec;
        spec.id = "build";
        spec.title = "Build";
        spec.items = { ToolbarItem::list(std::move(presets)), ToolbarItem::list(std::move(targets)), ToolbarItem::run("build.configure"),
                       ToolbarItem::run("build.build"), ToolbarItem::run("build.rebuild"), ToolbarItem::run("build.clean"),
                       ToolbarItem::run("build.cancel") };
        return spec;
    }

    ToolbarSpec BuildController::hostToolbar()
    {
        ToolbarDropDown hosts;
        hosts.name = "buildHost";
        hosts.tooltip = "Computer to build on";
        hosts.width = kHostWidth;
        hosts.rows = [this]() { return hostRows(); };
        hosts.selected = [this]() { return std::optional<std::size_t>(onHost() ? 1 : 0); };
        hosts.pick = [this](std::size_t row) { buildOnHost(row == 1); };
        hosts.enabled = [this]() { return !session_.status().running; };
        ToolbarSpec spec;
        spec.id = "buildHost";
        spec.title = "Build Host";
        spec.items = { ToolbarItem::list(std::move(hosts)) };
        spec.shown = [this]() { return hostRows().size() > 1; };
        return spec;
    }

    std::vector<std::string> BuildController::hostRows() const
    {
        if (!livesOn_.empty())
        {
            return { livesOn_ };   // no choice
        }
        std::vector<std::string> rows{ "This computer" };
        const std::shared_ptr<build::Backend> backend = session_.backend();
        if (backend != nullptr && !backend->host().empty())
        {
            rows.push_back(backend->host());
        }
        else if (backend != nullptr && backend->kind() == build::CMakeBackend::kKind && !offeredHost_.empty())
        {
            rows.push_back(offeredHost_);
        }
        return rows;
    }

    void BuildController::offerHost(const std::string& name)
    {
        const bool offered = !name.empty() && name != offeredHost_;
        offeredHost_ = name;
        hostGone_ = onHost() || waitsForHost_;
        if (hostGone_ && !session_.status().running)
        {
            leaveHost();
        }
        if (offered && !onHost() && hostRows().size() > 1)
        {
            OutputController::append("build: builds still run on this computer; to build on " + name + ", pick it in the Build Host toolbar");
        }
    }

    bool BuildController::onHost() const
    {
        const std::shared_ptr<build::Backend> backend = session_.backend();
        return backend != nullptr && !backend->host().empty();
    }

    bool BuildController::buildsThere() const
    {
        const std::shared_ptr<build::Backend> backend = session_.backend();
        return onHost() || (!livesOn_.empty() && backend == nullptr);
    }

    std::string BuildController::hostName() const
    {
        return onHost() ? session_.backend()->host() : livesOn_;
    }

    std::string BuildController::waitsForHost() const
    {
        return waitsForHost_ ? "This folder is built on " + livesOn_ + ": connect first (Tools > Connect to Host...)" : std::string();
    }

    void BuildController::readFolder(const std::filesystem::path& folder)
    {
        session_.setFolder(folder);
        waitsForHost_ = false;
        const std::shared_ptr<build::Backend> found = session_.backend();
        if (livesOn_.empty() || found == nullptr || found->kind() != build::CMakeBackend::kKind)
        {
            return;
        }
        std::shared_ptr<build::Backend> there;
        if (!offeredHost_.empty())
        {
            onMakeHostBackend.syncCallFirst(*this, there);
        }
        session_.setFolder(folder, there);
        waitsForHost_ = there == nullptr;
    }

    bool BuildController::buildOnHost(bool host)
    {
        if (session_.status().running || host == onHost() || !livesOn_.empty())
        {
            return host == onHost();
        }
        if (!host)
        {
            leaveHost();
            return true;
        }
        std::shared_ptr<build::Backend> backend;
        if (!offeredHost_.empty())
        {
            onMakeHostBackend.syncCallFirst(*this, backend);
        }
        if (backend == nullptr)
        {
            return false;
        }
        localPreset_ = session_.selected();
        hostGone_ = false;
        session_.setFolder(session_.folder(), backend);
        if (!hostPreset_.empty())
        {
            session_.select(hostPreset_);
        }
        poll();
        context_->commands->invalidate();
        const std::string problem = backend->problem();
        context_->status(problem.empty() ? "Builds run on " + backend->host() + " now" : backend->host() + ": " + problem);
        return true;
    }

    void BuildController::leaveHost()
    {
        hostGone_ = false;
        session_.setFolder(session_.folder(), nullptr);
        readFolder(session_.folder());   // finds this computer's again, or the folder's host
        session_.select(livesOn_.empty() ? localPreset_ : preferred_);
        if (livesOn_.empty())
        {
            OutputController::append("build: builds run on this computer again");
        }
        poll();
        context_->commands->invalidate();   // its presets may have the same names: poll() sees no change
    }

    void BuildController::start()
    {
        newui::RunLoop::current().postDelayed(this, std::chrono::milliseconds(kPollMs), [this]() {
            poll();
            return false;   // repeats
        });
    }

    void BuildController::shutdown()
    {
        if (newui::RunLoop::current())
        {
            newui::RunLoop::current().cancelPosts(this);
        }
        session_.cancel();
        session_.waitIdle(std::chrono::seconds(10));
        cpptools::setProjectCompileDatabase("", "");
        statusLabel_ = nullptr;
        createBobButton_ = nullptr;
        output_ = nullptr;
        problemsSummary_ = nullptr;
        problemsView_ = nullptr;
        problemsModel_ = nullptr;
        fixButton_ = nullptr;
        fixAllButton_ = nullptr;
        applyFixButton_ = nullptr;
        cancelButton_ = nullptr;
    }

    void BuildController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    void BuildController::setFolder(const std::string& folder, const std::string& livesOn)
    {
        const std::filesystem::path opened = folder.empty() ? std::filesystem::path() : std::filesystem::u8path(folder);
        if (opened != session_.folder())
        {
            marks_.clear();
            markedRun_ = static_cast<std::size_t>(-1);
            hostPreset_.clear();
        }
        if (onHost())
        {
            hostGone_ = false;
            session_.setFolder(session_.folder(), nullptr);   // opening a folder on this computer never builds on a host
        }
        livesOn_ = livesOn;
        readFolder(opened);
        if (!preferred_.empty())
        {
            session_.select(preferred_);
        }
        session_.selectTarget("");   // the last folder's; syncTargets() selects preferredTarget_ once the targets are read
        poll();
    }

    bool BuildController::select(const std::string& id)
    {
        if (!session_.select(id))
        {
            return false;
        }
        (usesHostPreset() ? hostPreset_ : preferred_) = id;
        poll();
        return true;
    }

    bool BuildController::selectTarget(const std::string& name)
    {
        if (!session_.selectTarget(name))
        {
            return false;
        }
        preferredTarget_ = name == "all" ? "" : name;
        poll();
        return true;
    }

    void BuildController::applyDirectories()
    {
        using Settings = CodeToolsVsix::Settings;
        const auto list = [](const Settings::Def& def) { return newui::wideToUtf8(Settings::instance().getString(def)); };
        const build::DirectoryLists lists{list(Settings::kToolFolders), list(Settings::kIncludeFolders), list(Settings::kLibraryFolders),
                                          list(Settings::kNamedFolders)};
        std::vector<std::string> problems;
        const build::Directories read = build::readDirectories(lists, problems);
        build::setDirectories(read);
        std::vector<std::string> includes;
        for (const std::filesystem::path& folder : read.includes)
        {
            includes.push_back(folder.u8string());
        }
        CodeToolsVsix::WorkspaceInfo::instance().setIncludeFolders(std::move(includes));
        const std::string text = lists.tools + "\n" + lists.includes + "\n" + lists.libraries + "\n" + lists.named;
        if (text != directoryLists_)
        {
            directoryLists_ = text;
            for (const std::string& problem : problems)
            {
                OutputController::append("options: " + problem);
            }
        }
    }

    bool BuildController::run(build::Action action, const std::string& target, std::string& error)
    {
        if (session_.status().running)
        {
            error = "a build is already running";
            return false;
        }
        context_->documents->saveAll();
        using Settings = CodeToolsVsix::Settings;
        const auto path = [](const Settings::Def& def) { return std::filesystem::path(Settings::instance().getString(def)); };
        build::setBobToolOptions({path(Settings::kBobRoot), path(Settings::kBobQemu), path(Settings::kBobOvmf)});
        build::setWinstallerOption(path(Settings::kWinstaller));
        applyDirectories();
        const bool wasThere = buildsThere();
        readFolder(session_.folder());   // its project files (CMakePresets.json, ...) may have changed
        if (const std::string& preset = usesHostPreset() ? hostPreset_ : preferred_; !preset.empty())
        {
            session_.select(preset);
        }
        if (waitsForHost_)
        {
            error = waitsForHost();
            return false;
        }
        if (buildsThere() && !wasThere)
        {
            error = "This folder is built on " + hostName() + " now: start it again";   // who asked may only build here
            return false;
        }
        onStarting(*this);
        if (!session_.start(action, target, error))
        {
            return false;
        }
        context_->docks->showPanel("build");
        wasRunning_ = true;   // even if it has ended already
        poll();
        return true;
    }

    std::wstring BuildController::markKey(const std::filesystem::path& file)
    {
        return newui::utf8ToWide(newui::toLowerCase(newui::normalizePath(file.u8string())));
    }

    void BuildController::collectMarks(const build::Status& status, const std::vector<build::Diagnostic>& problems)
    {
        if (status.action == build::Action::Configure || status.action == build::Action::Clean)
        {
            return;   // configuring or cleaning says nothing about the code
        }
        PresetMarks& marks = marks_[status.host.empty() ? status.choice : status.host + ": " + status.choice];
        if (markedRun_ != status.firstLine)
        {
            markedRun_ = status.firstLine;
            marks = PresetMarks();
            marks.run = ++markRuns_;
        }
        for (; marks.collected < problems.size(); ++marks.collected)
        {
            const build::Diagnostic& d = problems[marks.collected];
            if (d.severity == build::Severity::Note || d.file.empty() || d.line == 0)
            {
                continue;
            }
            CodeToolsVsix::BuildProblem problem;
            problem.line = d.line;
            problem.column = d.column;
            problem.isError = d.severity == build::Severity::Error;
            problem.message = std::string("Build ") + build::severityName(d.severity) + (d.code.empty() ? "" : " " + d.code) + ": " + d.message;
            marks.files[markKey(d.file)].push_back(std::move(problem));
        }
    }

    void BuildController::showMarks()
    {
        if (marks_.empty())
        {
            return;
        }
        static const std::vector<CodeToolsVsix::BuildProblem> none;
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            CodeToolsVsix::NativeEditor* editor = tabs.editorAt(i);
            const std::wstring path = tabs.pathAt(i);
            if (editor == nullptr || path.empty())
            {
                continue;
            }
            const std::wstring key = markKey(path);
            for (const auto& [preset, marks] : marks_)
            {
                const auto found = marks.files.find(key);
                editor->showBuildProblems(preset, marks.run, found != marks.files.end() ? found->second : none);
            }
        }
    }

    void BuildController::poll()
    {
        showMarks();   // also in a tab opened since
        watchBobProject();
        const std::uint64_t version = session_.version();
        if (version == seenVersion_)
        {
            return;
        }
        seenVersion_ = version;
        const bool presetsChanged = syncPresets();
        const bool targetsChanged = syncTargets();
        if (presetsChanged || targetsChanged)
        {
            context_->commands->invalidate();
        }
        onSessionChanged(*this);
        // The editors parse with the selected preset's compile_commands.json.
        const std::filesystem::path database = localBuildDir();
        const std::filesystem::path root = session_.folder();
        if (database != compileDatabase_ || root != compileRoot_)
        {
            compileDatabase_ = database;
            compileRoot_ = root;
            cpptools::setProjectCompileDatabase(root.string(), database.string());
            onBuildTreeChanged(*this, database.u8string());
        }
        showHostEditing();

        const build::Status status = session_.status();
        if (status.firstLine != shownRun_)
        {
            // A new run: its output and problems replace the last one's.
            shownRun_ = status.firstLine;
            nextLine_ = status.firstLine;
            seenProblems_ = static_cast<std::size_t>(-1);
            if (problemsView_ != nullptr)
            {
                problemsView_->clearSelection();   // the row would be some other problem now
            }
            if (output_ != nullptr)
            {
                output_->inputTraits().setReadOnly(false);
                output_->model().remove(newui::text::TextRange(0, output_->model().length()));
                output_->inputTraits().setReadOnly(true);
            }
        }
        std::size_t next = nextLine_;
        const std::vector<std::string> lines = session_.output(nextLine_, next);
        nextLine_ = next;
        appendOutput(lines);

        const bool bobWithoutProject = session_.bobSourcesWithoutProject();
        if (createBobButton_ != nullptr && createBobButton_->isVisible() != bobWithoutProject)
        {
            createBobButton_->setVisible(bobWithoutProject);   // re-lays the toolbar out
        }
        if (statusLabel_ != nullptr)
        {
            std::string text = status.summary;
            if (text.empty() && bobWithoutProject)
            {
                text = "This folder has .bob files but no bob.json5.";
            }
            else if (text.empty())
            {
                const std::shared_ptr<build::Backend> backend = session_.backend();
                text = backend ? backend->problem() : waitsForHost();
            }
            statusLabel_->setText(text);
        }
        showRunning(status.running);

        const std::vector<build::Diagnostic> problems = session_.diagnostics();
        if (status.running || status.hasRun)
        {
            collectMarks(status, problems);
            showMarks();
        }
        if (problems.size() != seenProblems_ && problemsModel_ != nullptr)
        {
            seenProblems_ = problems.size();
            std::vector<build::Diagnostic> shown = editProblems_;
            const std::vector<build::Diagnostic> found = this->problems();
            shown.insert(shown.end(), found.begin(), found.end());
            fixableProblems_.clear();
            for (const build::Diagnostic& d : found)
            {
                if (!d.file.empty() && rangedFix(d))
                {
                    fixableProblems_[markKey(d.file)].push_back(d);
                }
            }
            std::size_t errors = 0;
            std::size_t warnings = 0;
            for (const build::Diagnostic& d : shown)
            {
                if (d.severity != build::Severity::Note)
                {
                    ++(d.severity == build::Severity::Error ? errors : warnings);
                }
            }
            updating_ = true;
            problemsModel_->set(shown);
            updating_ = false;
            if (problemsSummary_ != nullptr)
            {
                const auto plural = [](std::size_t n, const char* word) { return std::to_string(n) + " " + word + (n == 1 ? "" : "s"); };
                problemsSummary_->setText(problemsModel_->rowCount() == 0 ? "No problems"
                                                                          : plural(errors, "error") + ", " + plural(warnings, "warning"));
            }
            updateFixButtons();
            updateFixMarks();
        }
        const bool finished = wasRunning_ && !status.running;
        wasRunning_ = status.running;
        if (finished)
        {
            if (status.host.empty())
            {
                onBuildTreeChanged(*this, localBuildDir().u8string());
            }
            const bool madeInstaller = status.succeeded && status.action == build::Action::Installer;
            context_->status(status.summary + (madeInstaller ? ": " + installerFile().u8string() : std::string()));
            OutputController::append("build: " + status.summary);
            if (status.errors > 0)
            {
                context_->docks->showPanel("problems");
            }
            onRunFinished(*this, status);
        }
        if (hostGone_ && !session_.status().running)
        {
            leaveHost();
        }
    }

    void BuildController::showHostEditing()
    {
        const std::shared_ptr<build::Backend> backend = session_.backend();
        const build::HostEditing now = backend != nullptr ? backend->editing() : build::HostEditing{};
        if (!now.note.empty() && now.note != hostEditing_.note)
        {
            OutputController::append("remote: " + now.note);
        }
        const bool changed = now.database != hostEditing_.database || (!now.database.empty() && now.revision != hostEditing_.revision);
        hostEditing_ = now;
        if (!changed)
        {
            return;
        }
        // The explorer keeps this computer's build tree: its programs are here.
        const bool there = !now.database.empty();
        cpptools::setProjectCompileDatabase(compileRoot_.string(), (there ? now.database : compileDatabase_).string(), there);
        CodeToolsVsix::WorkspaceInfo::instance().compileDatabaseChanged();
        onCompileCommandsChanged(*this);
    }

    void BuildController::watchBobProject()
    {
        const std::filesystem::path folder = session_.folder();
        const std::shared_ptr<build::Backend> backend = session_.backend();
        const bool bob = backend ? backend->kind() == build::BobBackend::kKind : session_.bobSourcesWithoutProject();
        if (folder.empty() || !bob || session_.status().running)
        {
            bobProjectFolder_.clear();
            return;
        }
        std::error_code ec;
        const std::filesystem::file_time_type t = std::filesystem::last_write_time(folder / build::bob::Project::kFile, ec);
        const std::optional<std::filesystem::file_time_type> stamp = ec ? std::nullopt : std::optional<std::filesystem::file_time_type>(t);
        if (bobProjectFolder_ != folder)
        {
            bobProjectFolder_ = folder;
            bobProjectStamp_ = stamp;
            return;
        }
        if (stamp != bobProjectStamp_)
        {
            bobProjectStamp_ = stamp;
            session_.setFolder(folder);   // made: a bob backend; edited: its profiles and targets again
            if (!preferred_.empty())
            {
                session_.select(preferred_);
            }
        }
    }

    void BuildController::createBobProject()
    {
        const std::filesystem::path folder = session_.folder();
        if (folder.empty())
        {
            context_->status("Open a folder first.");
            return;
        }
        const std::filesystem::path file = folder / build::bob::Project::kFile;
        std::error_code ec;
        if (std::filesystem::exists(file, ec))
        {
            context_->documents->open(file.wstring());
            return;
        }
        if (context_->documents->openNewText(file.wstring(), newui::utf8ToWide(build::bob::draftProject(folder))) != nullptr)
        {
            context_->status("A draft bob.json5 from the folder's .bob files: check it, then save it to build.");
        }
    }

    std::filesystem::path BuildController::installerConfig() const
    {
        std::string error;
        const std::filesystem::path file = build::installerConfigFile(session_.folder(), error);
        if (file.empty())
        {
            context_->documents->open((session_.folder() / std::filesystem::u8path(build::kProjectFile)).wstring());
            context_->status(error);
        }
        return file;
    }

    std::filesystem::path BuildController::installerFile() const
    {
        const std::filesystem::path buildDir = session_.binaryDir();
        return buildDir.empty() ? std::filesystem::path() : build::installerFiles(session_.folder(), buildDir).msi;
    }

    void BuildController::buildInstaller()
    {
        std::error_code ec;
        const std::filesystem::path config = installerConfig();
        if (config.empty() || (!std::filesystem::exists(config, ec) && !editInstallerSettings()))
        {
            return;
        }
        std::string error;
        if (!run(build::Action::Installer, "", error))
        {
            context_->status(error);
        }
    }

    void BuildController::showInstaller()
    {
        // explorer.exe reads its command line its own way: the quotes go around the path alone.
        const std::wstring select = L"/select,\"" + installerFile().wstring() + L"\"";
        ::ShellExecuteW(nullptr, L"open", L"explorer.exe", select.c_str(), nullptr, SW_SHOWNORMAL);
    }

    bool BuildController::editInstallerSettings()
    {
        using CodeToolsVsix::EditStatus;
        const std::filesystem::path folder = session_.folder();
        std::filesystem::path file = installerConfig();
        if (file.empty())
        {
            return false;
        }
        const std::string place = file.lexically_relative(folder.lexically_normal()).generic_u8string();
        bool bob = false;
        std::error_code ec;
        const bool exists = std::filesystem::exists(file, ec);
        build::InstallerConfig config;
        CodeToolsVsix::DocumentSnapshot was;
        if (exists)
        {
            // The live text: an open tab's, else the file's. Both answer before getText returns.
            EditStatus status = EditStatus::IoError;
            CodeToolsVsix::documentEditService().getText(file, [&](EditStatus got, CodeToolsVsix::DocumentSnapshot snapshot) {
                status = got;
                was = std::move(snapshot);
            });
            std::string error = file.u8string() + " can't be read (is it UTF-8?)";
            if (status != EditStatus::Ok || !build::readInstallerConfig(was.text, config, error))
            {
                context_->documents->open(file.wstring());
                context_->status(error);
                return false;
            }
        }
        else
        {
            const std::shared_ptr<build::Backend> backend = session_.backend();
            bob = backend != nullptr && backend->kind() == build::BobBackend::kKind;
            config.settings.name = folder.filename().u8string();
            config.settings.version = "1.0.0";
            for (const build::TargetInfo& t : session_.targets())
            {
                if (t.kind == "application" && !t.artifact.empty())
                {
                    config.settings.program = (bob ? "" : "bin/") + std::filesystem::u8path(t.artifact).filename().u8string();
                    break;
                }
            }
        }

        InstallerSettingsDialog dialog(config, folder, place, exists);
        if (dialog.showModal(context_->frame) != newui::DialogResult::Ok || !dialog.result())
        {
            return false;
        }
        if (dialog.place() != place)
        {
            file = (folder / std::filesystem::u8path(dialog.place())).make_preferred();
            const bool there = std::filesystem::is_regular_file(file, ec);
            std::string error;
            if (!build::setInstallerPlace(folder, dialog.place(), error))
            {
                context_->status(error);
                return false;
            }
            if (there)
            {
                return editInstallerSettings();   // that file's settings, not the ones just shown
            }
            std::filesystem::create_directories(file.parent_path(), ec);   // a failure shows when the file is written
        }
        if (!exists)
        {
            // A new file's "source": from its own folder.
            const std::string shipped = bob ? session_.binaryDir().lexically_relative(file.parent_path()).generic_u8string() : std::string();
            std::ofstream out(file, std::ios::binary);
            out << newui::wideToUtf8(build::newInstallerConfig(*dialog.result(), shipped));
            out.close();
            if (!out)
            {
                context_->status("can't write " + file.u8string());
                return false;
            }
            context_->documents->open(file.wstring());
            context_->status("Made " + dialog.place() + ".");
            return true;
        }
        const std::optional<std::wstring> changed = build::changeInstallerConfig(was.text, config, *dialog.result());
        EditStatus status = EditStatus::Rejected;
        if (changed && *changed == was.text)
        {
            status = EditStatus::Ok;
        }
        else if (changed)
        {
            CodeToolsVsix::documentEditService().applyEdits(file, was.version, {{0, was.text.size(), *changed}}, [&status](EditStatus done) { status = done; });
        }
        if (status != EditStatus::Ok || !context_->documents->saveFile(file.wstring()))
        {
            context_->status(place + " could not be changed" + std::string(status == EditStatus::VersionMismatch ? ": it changed meanwhile, try again" : ""));
            return false;
        }
        context_->status("Changed " + place + ".");
        return true;
    }

    bool BuildController::syncPresets()
    {
        const std::vector<build::Choice> choices = session_.choices();
        std::vector<std::string> ids;
        for (const build::Choice& c : choices)
        {
            ids.push_back(c.id);
        }
        bool changed = false;
        if (ids != choiceIds_)
        {
            changed = true;
            choiceIds_ = ids;
            presetRows_.clear();
            for (const build::Choice& c : choices)
            {
                presetRows_.push_back(c.displayName);
            }
        }
        const auto it = std::find(choiceIds_.begin(), choiceIds_.end(), session_.selected());
        const std::optional<std::size_t> row = it == choiceIds_.end() ? std::nullopt : std::optional<std::size_t>(it - choiceIds_.begin());
        changed = changed || row != presetRow_;
        presetRow_ = row;
        return changed;
    }

    bool BuildController::syncTargets()
    {
        const std::vector<build::TargetInfo> targets = session_.targets();
        // The user's pick comes back once a configure lists it again.
        if (!preferredTarget_.empty() && session_.selectedTarget() != preferredTarget_ &&
            std::any_of(targets.begin(), targets.end(), [this](const build::TargetInfo& t) { return t.name == preferredTarget_; }))
        {
            session_.selectTarget(preferredTarget_);
        }
        std::vector<std::string> names{""};
        for (const build::TargetInfo& t : targets)
        {
            names.push_back(t.name);
        }
        bool changed = false;
        if (names != targetNames_)
        {
            changed = true;
            targetNames_ = names;
            targetRows_.clear();
            targetRows_.push_back(targets.empty() ? "All targets (configure to list them)" : "All targets");
            for (const build::TargetInfo& t : targets)
            {
                targetRows_.push_back(t.name + "  (" + t.kind + ")");
            }
        }
        const auto it = std::find(targetNames_.begin(), targetNames_.end(), session_.selectedTarget());
        const std::size_t row = it == targetNames_.end() ? 0 : static_cast<std::size_t>(it - targetNames_.begin());
        changed = changed || targetRow_ != row;
        targetRow_ = row;
        return changed;
    }

    void BuildController::appendOutput(const std::vector<std::string>& lines)
    {
        if (lines.empty() || output_ == nullptr)
        {
            return;
        }
        std::wstring added;
        for (const std::string& line : lines)
        {
            added += newui::utf8ToWide(line);
            added += L'\n';
        }
        newui::text::TextModel& model = output_->model();
        output_->inputTraits().setReadOnly(false);
        model.insert(model.length(), newui::fromWide(added));
        if (model.length() > kMaxOutputChars)
        {
            model.remove(newui::text::TextRange(0, model.length() - kMaxOutputChars));
        }
        output_->inputTraits().setReadOnly(true);
        output_->caret().setPosition(newui::text::TextPosition(model.length()));
    }

    void BuildController::showRunning(bool running)
    {
        if (cancelButton_ != nullptr && cancelButton_->isVisible() != running)
        {
            cancelButton_->setVisible(running);
        }
        if (shownRunning_ != running)
        {
            shownRunning_ = running;
            context_->commands->invalidate();
        }
        updateFixButtons();
    }

    void BuildController::updateFixButtons()
    {
        if (fixButton_ != nullptr)
        {
            fixButton_->setEnabled(selectedProblem().has_value());
        }
        if (fixAllButton_ != nullptr)
        {
            fixAllButton_->setEnabled(hasErrorsToFix());
        }
        if (applyFixButton_ != nullptr)
        {
            const std::optional<std::size_t> row = selectedProblem();
            applyFixButton_->setEnabled(row.has_value() && rangedFix(problemsModel_->rows()[*row]).has_value());
        }
        const std::pair<bool, bool> fixable{ selectedProblem().has_value(), hasErrorsToFix() };
        if (fixable != fixable_)
        {
            fixable_ = fixable;
            context_->commands->invalidate();
        }
    }

    void BuildController::setLiveProblems(const std::string& source, const std::filesystem::path& file, std::vector<build::Diagnostic> problems)
    {
        const auto key = std::make_pair(source, markKey(file));
        std::lock_guard<std::mutex> lock(liveMutex_);
        const auto found = live_.find(key);
        if (problems.empty() ? found == live_.end() : found != live_.end() && found->second == problems && sameFixes(found->second, problems))
        {
            return;
        }
        if (problems.empty())
        {
            live_.erase(found);
        }
        else
        {
            live_[key] = std::move(problems);
        }
        seenProblems_ = static_cast<std::size_t>(-1);   // the next poll shows them
        seenVersion_ = kNoVersion;
    }

    std::vector<build::Diagnostic> BuildController::problems() const
    {
        std::vector<build::Diagnostic> live;
        {
            std::lock_guard<std::mutex> lock(liveMutex_);
            for (const auto& [key, list] : live_)
            {
                live.insert(live.end(), list.begin(), list.end());
            }
        }
        std::vector<build::Diagnostic> built = session_.diagnostics();
        built.erase(std::remove_if(built.begin(), built.end(), [&live](const build::Diagnostic& d) {
            return std::find(live.begin(), live.end(), d) != live.end();
        }), built.end());
        // The compiler and libclang word one problem differently: on the same line it is listed once, as the build said it, with
        // libclang's fixes.
        live.erase(std::remove_if(live.begin(), live.end(), [&built](const build::Diagnostic& d) {
            if (d.tool != "clang")
            {
                return false;
            }
            const auto same = std::find_if(built.begin(), built.end(), [&d](const build::Diagnostic& b) {
                return b.tool == "compiler" && b.severity == d.severity && b.line == d.line && markKey(b.file) == markKey(d.file);
            });
            if (same == built.end())
            {
                return false;
            }
            same->fixes.insert(same->fixes.end(), d.fixes.begin(), d.fixes.end());
            return true;
        }), live.end());
        live.insert(live.end(), built.begin(), built.end());
        return live;
    }

    std::optional<std::size_t> BuildController::rangedFix(const build::Diagnostic& problem)
    {
        for (std::size_t i = 0; i < problem.fixes.size(); ++i)
        {
            if (problem.fixes[i].hasRange())
            {
                return i;
            }
        }
        return std::nullopt;
    }

    bool BuildController::applyFix(const build::Diagnostic& problem, std::size_t index, std::string& why)
    {
        if (index >= problem.fixes.size() || !problem.fixes[index].hasRange())
        {
            why = "the fix doesn't say where it goes";
            return false;
        }
        const build::FixIt& fix = problem.fixes[index];
        auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->openAt(problem.file.wstring(), fix.line, fix.column));
        if (editor == nullptr || editor->textControl() == nullptr)
        {
            why = "can't open " + problem.file.u8string();
            return false;
        }
        newui::TextFoldingControl& text = *editor->textControl();
        const std::string where = std::to_string(fix.line) + ":" + std::to_string(fix.column);
        const std::optional<newui::text::TextRange> place = placeOf(text.model().snapshot(), fix);
        if (!place)
        {
            why = "the text at " + where + " has changed since" + (fix.replace.empty() ? "" : " ('" + fix.replace + "' isn't there)");
            return false;
        }
        auto* history = dynamic_cast<newui::text::HistoryTextModel*>(&text.model());
        if (history != nullptr)
        {
            history->beginGroup();
        }
        text.model().replace(*place, newui::utf8ToUtf16(fix.with));
        if (history != nullptr)
        {
            history->endGroup();
        }
        context_->status("Fixed at " + where + ": " + fixLabel(fix));
        return true;
    }

    void BuildController::showQuickFixes(std::optional<std::size_t> onLine)
    {
        auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->tabs().activeEditor());
        if (editor == nullptr || editor->textControl() == nullptr || editor->windowHandle() == nullptr)
        {
            return;
        }
        const std::wstring path = context_->documents->tabs().activePath();
        const std::wstring key = markKey(std::filesystem::path(path));
        const std::size_t line = onLine ? *onLine
            : editor->textControl()->model().snapshot().lineOfOffset(editor->textControl()->controller().cursors().front().caret);
        const std::vector<Choice> choices = fixesOn(*editor, key, line);
        if (choices.empty())
        {
            context_->status("No quick fixes on line " + std::to_string(line + 1));
            return;
        }
        newui::MenuItem menu;
        const auto add = [this, &menu](const std::string& label, std::function<void()> run) {
            newui::MenuItem* entry = menu.addChild(new newui::MenuItem(label));
            entry->onClick.add([this, run = std::move(run)](newui::MenuItem&) {
                newui::RunLoop::current().post(this, run);   // after the menu has closed
                return newui::SyncReturn::Handled;
            });
        };
        for (const Choice& choice : choices)
        {
            add(fixLabel(choice.problem.fixes[choice.fix]), [this, choice]() {
                std::string why;
                if (!applyFix(choice.problem, choice.fix, why))
                {
                    context_->status("Fix not applied: " + why);
                }
            });
        }
        std::vector<std::string> kinds;
        for (const Choice& choice : choices)
        {
            const std::vector<build::FixIt> like = fixesLike(*editor, key, choice.problem);
            std::size_t all = 0;
            std::size_t files = 0;
            for (const auto& [other, open] : openEditors())
            {
                const std::size_t there = fixesLike(*open, markKey(std::filesystem::path(other)), choice.problem).size();
                all += there;
                files += there > 0 ? 1 : 0;
            }
            if (all < 2 || like.empty() || std::find(kinds.begin(), kinds.end(), kindOf(choice.problem)) != kinds.end())
            {
                continue;
            }
            if (kinds.empty())
            {
                menu.addChild(newui::MenuItem::Separator());
            }
            kinds.push_back(kindOf(choice.problem));
            const std::string what = choices.size() == 1 ? std::string() : ": " + fixLabel(choice.problem.fixes[choice.fix]);
            if (like.size() > 1)
            {
                add("Fix all " + std::to_string(like.size()) + " like this in the file" + what, [this, path, like]() {
                    if (auto* shown = dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->open(path)))
                    {
                        reportFixed(applyFixes(*shown, like), 1);
                    }
                });
            }
            if (files > 1)
            {
                add("Fix all " + std::to_string(all) + " like this in " + std::to_string(files) + " open files" + what,
                    [this, problem = choice.problem]() { fixEverywhere(problem); });
            }
        }
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.show(editor->windowHandle(), menu, at.x, at.y);
    }

    std::optional<newui::text::TextRange> BuildController::placeOf(const newui::text::PieceTree& text, const build::FixIt& fix)
    {
        if (!fix.hasRange() || fix.endLine < fix.line || fix.endLine > text.lineCount() || fix.column == 0 || fix.endColumn == 0)
        {
            return std::nullopt;
        }
        const std::size_t lineStart = text.lineStart(fix.line - 1);
        const std::size_t begin = lineStart + fix.column - 1;
        const std::size_t end = text.lineStart(fix.endLine - 1) + fix.endColumn - 1;
        if (end < begin || end > text.length() || newui::utf16ToUtf8(text.substring(begin, end - begin)) != fix.replace)
        {
            return std::nullopt;
        }
        if (!fix.context.empty())
        {
            std::u16string lines = text.substring(lineStart, text.lineStart(fix.endLine) - lineStart);
            while (!lines.empty() && (lines.back() == u'\n' || lines.back() == u'\r'))
            {
                lines.pop_back();
            }
            if (newui::utf16ToUtf8(lines) != fix.context)
            {
                return std::nullopt;
            }
        }
        return newui::text::TextRange(begin, end - begin);
    }

    std::string BuildController::fixLabel(const build::FixIt& fix)
    {
        const auto shown = [](const std::string& text) {
            constexpr std::size_t kMaxChars = 60;
            std::wstring wide = newui::utf8ToWide(text);
            const std::size_t end = wide.find_first_of(L"\r\n");
            if (end != std::wstring::npos || wide.size() > kMaxChars)
            {
                wide = wide.substr(0, end != std::wstring::npos && end < kMaxChars ? end : kMaxChars) + L"...";
            }
            return "'" + newui::wideToUtf8(wide) + "'";
        };
        return fix.replace.empty() ? "Insert " + shown(fix.with)
               : fix.with.empty()  ? "Delete " + shown(fix.replace)
                                   : "Replace " + shown(fix.replace) + " with " + shown(fix.with);
    }

    std::vector<BuildController::Choice> BuildController::fixesOn(const CodeToolsVsix::CppEditor& editor, const std::wstring& key, std::size_t line) const
    {
        std::vector<Choice> choices;
        const auto found = fixableProblems_.find(key);
        if (found == fixableProblems_.end())
        {
            return choices;
        }
        for (const build::Diagnostic& d : found->second)
        {
            for (std::size_t i = 0; i < d.fixes.size(); ++i)
            {
                const build::FixIt& fix = d.fixes[i];
                const bool here = d.line == line + 1 || (fix.line <= line + 1 && line + 1 <= fix.endLine);
                const bool seen = std::any_of(choices.begin(), choices.end(), [&fix](const Choice& c) {
                    const build::FixIt& other = c.problem.fixes[c.fix];
                    return other.line == fix.line && other.column == fix.column && other.endLine == fix.endLine &&
                           other.endColumn == fix.endColumn && other.with == fix.with;
                });
                if (here && !seen && placeOf(editor.textControl()->model().snapshot(), fix))
                {
                    choices.push_back({ d, i });
                }
            }
        }
        return choices;
    }

    std::string BuildController::kindOf(const build::Diagnostic& problem)
    {
        // libclang has no number for a message: it is the same one but for what is quoted in it.
        std::string kind = problem.tool + "|" + problem.code + "|";
        bool quoted = false;
        for (const char c : problem.message)
        {
            quoted = c == '\'' ? !quoted : quoted;
            if (!quoted)
            {
                kind += c;
            }
        }
        return kind;
    }

    std::vector<build::FixIt> BuildController::fixesLike(const CodeToolsVsix::CppEditor& editor, const std::wstring& key, const build::Diagnostic& problem) const
    {
        std::vector<build::FixIt> fixes;
        const auto found = fixableProblems_.find(key);
        const std::string kind = kindOf(problem);
        for (const build::Diagnostic& d : found != fixableProblems_.end() ? found->second : std::vector<build::Diagnostic>())
        {
            if (d.fixes.size() == 1 && kindOf(d) == kind && placeOf(editor.textControl()->model().snapshot(), d.fixes.front()))
            {
                fixes.push_back(d.fixes.front());
            }
        }
        return fixes;
    }

    std::size_t BuildController::applyFixes(CodeToolsVsix::CppEditor& editor, const std::vector<build::FixIt>& fixes)
    {
        const newui::text::PieceTree text = editor.textControl()->model().snapshot();
        std::vector<CodeToolsVsix::TextEdit> edits;
        for (const build::FixIt& fix : fixes)
        {
            const std::optional<newui::text::TextRange> place = placeOf(text, fix);
            const bool apart = place && std::none_of(edits.begin(), edits.end(), [&place](const CodeToolsVsix::TextEdit& e) {
                return place->start() <= e.offset + e.length && e.offset <= place->start() + place->length();
            });
            if (apart)
            {
                edits.push_back({ place->start(), place->length(), newui::utf8ToWide(fix.with) });
            }
        }
        return !edits.empty() && editor.replaceDocumentEdits(edits) ? edits.size() : 0;
    }

    void BuildController::reportFixed(std::size_t places, std::size_t files)
    {
        context_->status(places == 0 ? std::string("Fixes not applied: the text has changed since")
                                     : "Fixed " + std::to_string(places) + (places == 1 ? " place" : " places") +
                                           (files > 1 ? " in " + std::to_string(files) + " files" : std::string()));
    }

    std::vector<std::pair<std::wstring, CodeToolsVsix::CppEditor*>> BuildController::openEditors() const
    {
        std::vector<std::pair<std::wstring, CodeToolsVsix::CppEditor*>> editors;
        const CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(tabs.editorAt(i));
            if (editor != nullptr && editor->textControl() != nullptr)
            {
                editors.emplace_back(tabs.pathAt(i), editor);
            }
        }
        return editors;
    }

    void BuildController::fixEverywhere(const build::Diagnostic& problem)
    {
        std::size_t places = 0;
        std::size_t files = 0;
        for (const auto& [path, editor] : openEditors())
        {
            const std::vector<build::FixIt> like = fixesLike(*editor, markKey(std::filesystem::path(path)), problem);
            const std::size_t made = like.empty() ? 0 : applyFixes(*editor, like);
            places += made;
            files += made > 0 ? 1 : 0;
        }
        reportFixed(places, files);
        context_->documents->tabs().refreshTitles();
    }

    void BuildController::connectFixMarks()
    {
        CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
        for (std::size_t i = 0; i < tabs.count(); ++i)
        {
            auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(tabs.editorAt(i));
            if (editor != nullptr && editor->onFixMarkClicked.empty())
            {
                editor->onFixMarkClicked.add([this](CodeToolsVsix::CppEditor&, std::size_t line) {
                    newui::RunLoop::current().post(this, [this, line]() { showQuickFixes(line); });
                    return newui::SyncReturn::Handled;
                });
                editor->onScrolled.add([this](CodeToolsVsix::CppEditor&) {
                    updateFixMarksSoon();
                    return newui::SyncReturn::Ignored;
                });
            }
        }
    }

    void BuildController::updateFixMarks()
    {
        auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->tabs().activeEditor());
        if (editor == nullptr || editor->textControl() == nullptr || (fixableProblems_.empty() && editor->fixLines().empty()))
        {
            return;
        }
        const auto [first, last] = editor->linesOnScreen();
        std::set<std::size_t> lines;
        const auto found = fixableProblems_.find(markKey(std::filesystem::path(context_->documents->tabs().activePath())));
        const newui::text::PieceTree text = editor->textControl()->model().snapshot();
        for (const build::Diagnostic& d : found != fixableProblems_.end() ? found->second : std::vector<build::Diagnostic>())
        {
            // On the problem's line, else where the fix is (a missing ; is said of the line after it).
            for (const build::FixIt& fix : d.fixes)
            {
                const std::size_t line = (d.line != 0 ? d.line : fix.line) - 1;
                if (line >= first && line <= last && lines.count(line) == 0 && placeOf(text, fix))
                {
                    lines.insert(line);
                }
            }
        }
        editor->setFixLines(std::vector<std::size_t>(lines.begin(), lines.end()));
    }

    void BuildController::updateFixMarksSoon()
    {
        if (!fixMarkDue_)
        {
            fixMarkDue_ = true;
            newui::RunLoop::current().post(this, [this]() {   // the edit or the scrolling behind it is done by then
                fixMarkDue_ = false;
                updateFixMarks();
            });
        }
    }

    std::vector<build::Diagnostic> BuildController::shownDiagnostics() const
    {
        return problemsModel_ != nullptr ? problemsModel_->all() : std::vector<build::Diagnostic>();
    }

    std::optional<std::size_t> BuildController::selectedProblem() const
    {
        if (problemsView_ == nullptr || problemsModel_ == nullptr || !problemsView_->hasActiveCell() ||
            problemsView_->activeRow() >= problemsModel_->rowCount())
        {
            return std::nullopt;
        }
        return problemsView_->activeRow();
    }

    bool BuildController::hasErrorsToFix() const
    {
        const build::Status status = session_.status();
        return !status.running && status.errors > 0;
    }

    void BuildController::openProblem(std::size_t row)
    {
        if (problemsModel_ == nullptr || row >= problemsModel_->rows().size())
        {
            return;
        }
        const build::Diagnostic d = problemsModel_->rows()[row];
        context_->status(std::string(build::severityName(d.severity)) + (d.code.empty() ? "" : " " + d.code) + ": " + d.message);
        std::error_code ec;
        if (d.file.empty() || !std::filesystem::exists(d.file, ec))
        {
            return;
        }
        if (CodeToolsVsix::NativeEditor* editor = context_->documents->openAt(d.file.wstring(), d.line, d.column))
        {
            if (d.line > 0)
            {
                DocumentsController::highlight(*editor, d.line, d.line);
            }
        }
    }
}
