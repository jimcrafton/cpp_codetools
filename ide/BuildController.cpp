#include "BuildController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "LanguageController.h"
#include "OutputController.h"

#include <ClassEdits.h>
#include <CppEditor.h>
#include <Settings.h>
#include <WorkspaceInfo.h>

#include <build/bobbackend.h>
#include <build/directories.h>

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

#include <algorithm>

namespace codetools
{
    namespace
    {
        std::filesystem::path devEnvCachePath()
        {
            const std::string folder = newui::SpecialFolders::localAppData();
            return folder.empty() ? std::filesystem::path() : std::filesystem::u8path(folder) / "codetools" / "devenv.txt";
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
        const auto start = [this](build::Action action) {
            return [this, action]() {
                std::string error;
                if (!run(action, "", error))
                {
                    context_->status(error);
                }
            };
        };
        commands.add(withIcon("Images/icons/toolbar/configure.svg", mcpSafe({"build.configure", start(build::Action::Configure), idle})));
        commands.add(withIcon("Images/icons/toolbar/build.svg", mcpSafe({"build.build", start(build::Action::Build), idle, newui::vkLetterB, newui::kmCtrl | newui::kmShift})));
        commands.add(withIcon("Images/icons/toolbar/rebuild.svg", mcpSafe({"build.rebuild", start(build::Action::Rebuild), idle})));
        commands.add(withIcon("Images/icons/toolbar/clean.svg", mcpSafe({"build.clean", start(build::Action::Clean), idle})));
        commands.add(withIcon("Images/icons/toolbar/cancel.svg", mcpSafe({"build.cancel", [this]() { session_.cancel(); }, [this]() { return session_.status().running; }})));
        commands.add(mcpSafe({"build.createBobProject", [this]() { createBobProject(); }, [this]() { return !session_.folder().empty(); }}));
        commands.add(mcpSafe({"view.build", [this]() { context_->docks->showPanel("build"); }}));
        commands.add(mcpSafe({"view.problems", [this]() { context_->docks->showPanel("problems"); }}));
        commands.add(mcpSafe({"edit.quickFix", [this]() { showQuickFixes(); },
                              [this]() { return dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->tabs().activeEditor()) != nullptr; },
                              newui::vkPeriod, newui::kmCtrl}));
        updateFixButtons();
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

    void BuildController::setFolder(const std::string& folder)
    {
        const std::filesystem::path opened = folder.empty() ? std::filesystem::path() : std::filesystem::u8path(folder);
        if (opened != session_.folder())
        {
            marks_.clear();
            markedRun_ = static_cast<std::size_t>(-1);
        }
        session_.setFolder(opened);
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
        preferred_ = id;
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
        applyDirectories();
        session_.setFolder(session_.folder());   // its project files (CMakePresets.json, ...) may have changed
        if (!preferred_.empty())
        {
            session_.select(preferred_);
        }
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
        if (status.action != build::Action::Build && status.action != build::Action::Rebuild)
        {
            return;   // configuring or cleaning says nothing about the code
        }
        PresetMarks& marks = marks_[status.choice];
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
        const std::filesystem::path database = session_.binaryDir();
        const std::filesystem::path root = session_.folder();
        if (database != compileDatabase_ || root != compileRoot_)
        {
            compileDatabase_ = database;
            compileRoot_ = root;
            cpptools::setProjectCompileDatabase(root.string(), database.string());
            onBuildTreeChanged(*this, database.u8string());
        }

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
                text = backend ? backend->problem() : std::string();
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
            std::vector<build::Diagnostic> live;
            for (const auto& [key, list] : live_)
            {
                live.insert(live.end(), list.begin(), list.end());
            }
            shown.insert(shown.end(), live.begin(), live.end());
            for (const build::Diagnostic& d : problems)
            {
                if (std::find(live.begin(), live.end(), d) == live.end())
                {
                    shown.push_back(d);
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
        }
        const bool finished = wasRunning_ && !status.running;
        wasRunning_ = status.running;
        if (finished)
        {
            onBuildTreeChanged(*this, session_.binaryDir().u8string());
            context_->status(status.summary);
            OutputController::append("build: " + status.summary);
            if (status.errors > 0)
            {
                context_->docks->showPanel("problems");
            }
            onRunFinished(*this, status);
        }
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
        const auto found = live_.find(key);
        if (problems.empty() ? found == live_.end() : found != live_.end() && found->second == problems)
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
        const std::wstring all = newui::toWideString(text.model().text());
        const std::size_t begin = LanguageController::offsetOf(all, fix.line, fix.column);
        const std::size_t end = LanguageController::offsetOf(all, fix.endLine, fix.endColumn);
        const std::string where = std::to_string(fix.line) + ":" + std::to_string(fix.column);
        if (begin == std::wstring::npos || end == std::wstring::npos || end < begin || newui::wideToUtf8(all.substr(begin, end - begin)) != fix.replace)
        {
            why = "the text at " + where + " has changed since ('" + fix.replace + "' isn't there)";
            return false;
        }
        auto* history = dynamic_cast<newui::text::HistoryTextModel*>(&text.model());
        if (history != nullptr)
        {
            history->beginGroup();
        }
        text.model().replace(newui::text::TextRange(begin, end - begin), newui::utf8ToUtf16(fix.with));
        if (history != nullptr)
        {
            history->endGroup();
        }
        context_->status("Fixed at " + where + ": '" + fix.replace + "' is now '" + fix.with + "'");
        return true;
    }

    void BuildController::showQuickFixes()
    {
        auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->tabs().activeEditor());
        if (editor == nullptr || editor->textControl() == nullptr || editor->windowHandle() == nullptr)
        {
            return;
        }
        const std::wstring key = markKey(std::filesystem::path(context_->documents->tabs().activePath()));
        const std::wstring text = newui::toWideString(editor->textControl()->model().text());
        const std::size_t caret = editor->textControl()->controller().cursors().front().caret;
        const std::size_t line = 1 + static_cast<std::size_t>(std::count(text.begin(), text.begin() + (caret < text.size() ? caret : text.size()), L'\n'));
        struct Choice
        {
            build::Diagnostic problem;
            std::size_t fix = 0;
            std::string label;
        };
        std::vector<Choice> choices;
        for (const build::Diagnostic& d : shownDiagnostics())
        {
            if (d.line != line || d.file.empty() || markKey(d.file) != key)
            {
                continue;
            }
            for (std::size_t i = 0; i < d.fixes.size(); ++i)
            {
                const build::FixIt& fix = d.fixes[i];
                if (!fix.hasRange())
                {
                    continue;
                }
                const std::string label = fix.replace.empty() ? "Insert '" + fix.with + "'"
                                          : fix.with.empty()  ? "Delete '" + fix.replace + "'"
                                                              : "Replace '" + fix.replace + "' with '" + fix.with + "'";
                const bool seen = std::any_of(choices.begin(), choices.end(), [&](const Choice& c) {
                    const build::FixIt& other = c.problem.fixes[c.fix];
                    return other.line == fix.line && other.column == fix.column && other.endLine == fix.endLine &&
                           other.endColumn == fix.endColumn && other.with == fix.with;
                });
                if (!seen)
                {
                    choices.push_back({d, i, label});
                }
            }
        }
        if (choices.empty())
        {
            context_->status("No quick fixes on line " + std::to_string(line));
            return;
        }
        newui::MenuItem menu;
        for (const Choice& choice : choices)
        {
            newui::MenuItem* entry = menu.addChild(new newui::MenuItem(choice.label));
            entry->onClick.add([this, choice](newui::MenuItem&) {
                newui::RunLoop::current().post(this, [this, choice]() {   // after the menu has closed
                    std::string why;
                    if (!applyFix(choice.problem, choice.fix, why))
                    {
                        context_->status("Fix not applied: " + why);
                    }
                });
                return newui::SyncReturn::Handled;
            });
        }
        POINT at{};
        ::GetCursorPos(&at);
        newui::ContextMenu contextMenu;
        contextMenu.show(editor->windowHandle(), menu, at.x, at.y);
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
