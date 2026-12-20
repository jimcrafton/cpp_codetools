#include "ExplorerController.h"

#include "CommandsController.h"
#include "DocumentsController.h"

#include <ClassDiagramEditor.h>
#include <ProjectExplorer.h>

#include <classmodel/diagram.h>

#include <filesystem>
#include <fstream>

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
        context.commands->add({"file.newClassDiagram", [this]() { newClassDiagram(); }, [this]() { return !folder_.empty(); }});

        context.commands->add({"file.openFolder", [this]() {
            newui::FileDialogOptions options;
            options.title = "Select a project folder";
            std::string selected;
            if (newui::Dialog::showBrowseForFolder(context_->frame->frameHandle(), options, selected))
            {
                openFolder(selected);
            }
        }, {}, newui::vkLetterO, newui::kmCtrl | newui::kmShift});
    }

    void ExplorerController::openFolder(const std::string& folder)
    {
        if (!explorer_ || folder.empty())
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
        for (int n = 2; fs::exists(candidate); ++n)
        {
            candidate = folder / fs::u8path(stem + " " + std::to_string(n) + ".ctdiagram");
        }
        return candidate.u8string();
    }

    std::string ExplorerController::writeDiagram(const std::string& stem, const std::string& text)
    {
        if (folder_.empty())
        {
            return std::string();
        }
        const std::string path = freeDiagramPath(stem);
        std::ofstream out(std::filesystem::u8path(path), std::ios::binary);
        if (!out || !out.write(text.data(), static_cast<std::streamsize>(text.size())))
        {
            if (context_->status)
            {
                context_->status("Couldn't write " + path);
            }
            return std::string();
        }
        return path;
    }

    std::string ExplorerController::newClassDiagram()
    {
        const std::string path = writeDiagram("Untitled", classmodel::writeDiagram(classmodel::DiagramDocument()));
        if (!path.empty())
        {
            context_->documents->open(newui::utf8ToWide(path));
        }
        return path;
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
        const std::string path = writeDiagram(type->name, classmodel::writeDiagram(document));
        if (path.empty())
        {
            return path;
        }
        const std::wstring wide = newui::utf8ToWide(path);
        if (NativeEditor* editor = context_->documents->open(wide))
        {
            editor->save(wide.c_str(), wide.size());   // keeps the layout it was opened with
        }
        return path;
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
