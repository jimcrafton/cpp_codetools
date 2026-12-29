#include "ExplorerController.h"

#include "CommandsController.h"
#include "DocumentsController.h"

#include <ClassDiagramEditor.h>
#include <ClassEdits.h>
#include <ExplorerClasses.h>
#include <WorkspaceInfo.h>
#include <cpptools/projectindex.h>
#include <ProjectExplorer.h>

#include <classmodel/diagram.h>

#include <filesystem>

#include <newui/dialogs.h>
#include <newui/dockcontroller.h>
#include <newui/frame.h>
#include <newui/utils.h>

using namespace CodeToolsVsix;

namespace codetools
{
    ExplorerController::ExplorerController() = default;

    ExplorerController::~ExplorerController() = default;

    void ExplorerController::bind(IdeContext& context)
    {
        context_ = &context;
        auto* panel = new newui::Panel("explorer", "Explorer", newui::PanelBody::Fill);
        explorer_ = std::make_unique<ProjectExplorer>(panel->body());
        newui::PanelSpec spec;
        spec.id = "explorer";
        spec.title = "Explorer";
        spec.side = newui::DockSide::Left;
        spec.panel = panel;
        context.docks->add(spec);

        // What a row opens: a tab, at the line (and tinted) when the row names one.
        explorer_->setOpenHandler([this](const std::string& path, std::size_t line, std::size_t endLine, std::size_t column, std::size_t endColumn) {
            const std::wstring wide = newui::utf8ToWide(path);
            NativeEditor* editor = context_->documents->openAt(wide, line, column);
            if (editor != nullptr && line > 0 && endLine >= line && DocumentsController::typeFor(wide) == DocumentType::CppSource)
            {
                const bool exact = column > 0 && endColumn > 0;
                DocumentsController::highlight(*editor, line, endLine, exact ? column : 0, exact ? endColumn : 0);
            }
            return editor != nullptr;
        });
        connect(explorer_->onNewFile, [this](ProjectExplorer&, const std::string& folder) {
            onNewFile(*this, folder);
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onNewFolder, [this](ProjectExplorer&, const std::string& parent) {
            onNewFolder(*this, parent);
            return newui::SyncReturn::Handled;
        });
        // The Macros view follows the C++ file in the selected tab.
        connect(context.documents->onActiveSourceChanged, [this](DocumentsController&, const std::wstring& path) {
            if (explorer_)
            {
                explorer_->setActiveFile(newui::wideToUtf8(path));
            }
            return newui::SyncReturn::Handled;
        });

        // Follow caret in the Symbols view.
        connect(context.documents->onActiveCaretLine, [this](DocumentsController&, const std::wstring& path, std::size_t line) {
            if (explorer_)
            {
                explorer_->setCaret(newui::wideToUtf8(path), line);
            }
            return newui::SyncReturn::Handled;
        });

        // Class diagrams read the explorer's classes.
        context.documents->setClassView(explorer_->classView());
        connect(explorer_->onShowInNewDiagram, [this](ProjectExplorer&, const std::string& id) {
            showInNewDiagram(id);
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onAddToDiagram, [this](ProjectExplorer&, const std::string& id, const std::string& path) {
            addToDiagram(id, path);
            return newui::SyncReturn::Handled;
        });
        // Class edits (CL-3a): undo from Symbols, and their checks' findings on the member rows.
        connect(explorer_->onUndoClassEdit, [this](ProjectExplorer&) {
            context_->documents->undoClassEdit();
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onMemberEdit, [this](ProjectExplorer&, const CodeToolsVsix::MemberEditRequest& request) {
            context_->documents->requestMemberEdit(request);
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onMemberEditNow, [this](ProjectExplorer&, const CodeToolsVsix::MemberEditRequest& request, std::string& error) {
            if (!context_->documents->classEdits().request(request, error) && error.empty())
            {
                error = "couldn't make the change";
            }
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onBackendWanted, [this](ProjectExplorer&, const std::string& language, const CodeToolsVsix::ClassEditBackend*& backend) {
            backend = context_->documents->classEdits().backendFor(language);
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onMemberTextWanted, [this](ProjectExplorer&, const std::string& classId, const std::string& memberId, MemberText what,
                                                      std::string& text) {
            text = context_->documents->classEdits().memberText(classId, memberId, what);
            return newui::SyncReturn::Handled;
        });
        connect(explorer_->onClassEditUndoLabel, [this](ProjectExplorer&, std::string& label) {
            const CodeToolsVsix::ClassEdits& edits = context_->documents->classEdits();
            label = edits.canUndo() ? edits.undoLabel() : std::string();
            return newui::SyncReturn::Handled;
        });
        // What checks read besides the files, and when they read again: a buffer changed, or the index (the classes are
        // published after each index update, a file changed on disk included).
        CodeToolsVsix::ClassEdits& classEdits = context.documents->classEdits();
        connect(classEdits.onContextWanted, [this](CodeToolsVsix::ClassEdits&, std::shared_ptr<const classmodel::CodeIndex>& index,
                                                  std::shared_ptr<const ClassSnapshot>& classes) {
            if (const cpptools::ProjectIndex* projectIndex = this->index())
            {
                index = projectIndex->snapshot();
            }
            if (explorer_ && explorer_->classView() != nullptr)
            {
                classes = explorer_->classView()->snapshot();
            }
            return newui::SyncReturn::Handled;
        });
        connect(classEdits.onIndexRefreshWanted, [this](CodeToolsVsix::ClassEdits&, const std::string& file, const std::string& text,
                                                        std::shared_ptr<const classmodel::CodeIndex>& index) {
            if (explorer_ && explorer_->indexNow(file, text, kIndexWait))
            {
                index = explorer_->index().snapshot();
            }
            return newui::SyncReturn::Handled;
        });
        // Add Class and the template edits add and take .cpp files from the build (CL-3d).
        connect(classEdits.onProjectWanted, [this](CodeToolsVsix::ClassEdits&, std::shared_ptr<const cmakemodel::Model>& cmake, std::string& root) {
            if (explorer_)
            {
                cmake = explorer_->cmakeShared();
                root = explorer_->rootPath();
            }
            return newui::SyncReturn::Handled;
        });
        connect(classEdits.onUnindexedFilesWanted, [this](CodeToolsVsix::ClassEdits&, std::vector<std::string>& files) {
            if (explorer_)
            {
                files = explorer_->unindexedFiles(kMaxUnindexedFiles);
            }
            return newui::SyncReturn::Handled;
        });
        if (explorer_ && explorer_->classView() != nullptr)
        {
            connect(explorer_->classView()->onTypesChanged, [this](ClassViewModel&, const std::vector<std::string>&) {
                context_->documents->classEdits().recheck();
                return newui::SyncReturn::Handled;
            });
        }
        connect(CodeToolsVsix::WorkspaceInfo::instance().onUnsavedChanged, [this](CodeToolsVsix::WorkspaceInfo&) {
            context_->documents->classEdits().recheck();   // fired on the UI run loop
            return newui::SyncReturn::Handled;
        });
        connect(context.documents->classEdits().onChanged, [this](newui::Model& sender) {
            const auto& edits = static_cast<CodeToolsVsix::ClassEdits&>(sender);
            if (edits.diagnosticsRun() == problemsRun_ || !explorer_ || explorer_->classView() == nullptr)
            {
                return newui::SyncReturn::Handled;
            }
            problemsRun_ = edits.diagnosticsRun();
            ClassSnapshot::Problems problems;
            for (const CodeToolsVsix::EditDiagnostic& d : edits.diagnostics())
            {
                if (!d.symbolId.empty())
                {
                    problems[d.symbolId].push_back(d.message);
                }
            }
            explorer_->classView()->setProblems(std::move(problems));
            return newui::SyncReturn::Handled;
        });
        context.commands->add({"file.newClassDiagram", [this]() { newClassDiagram(); }, [this]() { return !folder_.empty(); }});

        context.commands->add(withIcon("Images/icons/toolbar/open.svg", {"file.openFolder", [this]() {
            newui::FileDialogOptions options;
            options.title = "Select a project folder";
            std::string selected;
            if (newui::Dialog::showBrowseForFolder(context_->frame->frameHandle(), options, selected))
            {
                openFolder(selected);
            }
        }, {}, newui::vkLetterO, newui::kmCtrl | newui::kmAlt}));
    }

    void ExplorerController::openFolder(const std::string& folder)
    {
        if (!explorer_ || folder.empty())
        {
            return;
        }
        // A class edit's unsaved hidden buffers belong to this folder: asked about once, by edit.
        if (context_ != nullptr && context_->documents != nullptr && !context_->documents->settleHiddenBuffers())
        {
            return;
        }
        onFolderChanging(*this, folder);
        folder_ = folder;
        explorer_->setRoot(folder);
        onFolderChanged(*this, folder_);
    }

    std::string ExplorerController::freeDiagramPath(const std::string& stem) const
    {
        namespace fs = std::filesystem;
        const fs::path folder = fs::u8path(folder_);
        fs::path candidate = folder / fs::u8path(stem + ".ctdiagram");
        const auto open = [this](const fs::path& path) {
            CodeToolsVsix::DocumentTabs& tabs = context_->documents->tabs();
            for (std::size_t i = 0; i < tabs.count(); ++i)
            {
                if (newui::toLowerCase(fs::path(tabs.pathAt(i)).lexically_normal().u8string()) ==
                    newui::toLowerCase(path.lexically_normal().u8string()))
                {
                    return true;
                }
            }
            return false;
        };
        for (int n = 2; fs::exists(candidate) || open(candidate); ++n)
        {
            candidate = folder / fs::u8path(stem + " " + std::to_string(n) + ".ctdiagram");
        }
        return candidate.u8string();
    }

    std::string ExplorerController::openNewDiagram(const std::string& stem, const std::string& text, bool askName)
    {
        if (folder_.empty())
        {
            return std::string();
        }
        const std::string path = freeDiagramPath(stem);
        return context_->documents->openNewDiagram(newui::utf8ToWide(path), text, askName) != nullptr ? path : std::string();
    }

    std::string ExplorerController::newClassDiagram()
    {
        return openNewDiagram("Untitled", classmodel::writeDiagram(classmodel::DiagramDocument()), true);
    }

    std::string ExplorerController::showInNewDiagram(const std::string& classId)
    {
        ClassViewModel* classes = explorer_ ? explorer_->classView() : nullptr;
        const classmodel::Type* type = classes != nullptr ? classes->snapshot()->find(classId) : nullptr;
        if (type == nullptr)
        {
            return std::string();
        }
        const classmodel::DiagramDocument document = ClassDiagramModel::related(*classes->snapshot(), classId);
        return openNewDiagram(type->name, classmodel::writeDiagram(document), false);
    }

    std::shared_ptr<const CodeToolsVsix::ClassSnapshot> ExplorerController::classesNow(const std::vector<std::pair<std::wstring, std::wstring>>& files)
    {
        if (!explorer_)
        {
            return nullptr;
        }
        std::vector<std::pair<std::string, std::string>> buffers;
        for (const auto& f : files)
        {
            buffers.emplace_back(newui::wideToUtf8(f.first), newui::wideToUtf8(f.second));
        }
        return explorer_->classesNow(buffers);
    }

    bool ExplorerController::addToDiagram(const std::string& classId, const std::string& diagramPath)
    {
        auto* editor = dynamic_cast<ClassDiagramEditor*>(context_->documents->open(newui::utf8ToWide(diagramPath)));
        if (editor == nullptr || editor->view() == nullptr)
        {
            return false;
        }
        const bool added = editor->view()->model().addClass(classId);
        editor->view()->canvas().select(classId);
        return added;
    }

    void ExplorerController::setBuildDir(const std::string& folder)
    {
        if (explorer_)
        {
            explorer_->setBuildDir(folder);
        }
    }

    void ExplorerController::shutdown()
    {
        explorer_.reset();
    }

    void ExplorerController::beforeDestruction()
    {
        shutdown();
        newui::Controller::beforeDestruction();
    }

    const cpptools::ProjectIndex* ExplorerController::index() const
    {
        return explorer_ ? &explorer_->index() : nullptr;
    }
}
