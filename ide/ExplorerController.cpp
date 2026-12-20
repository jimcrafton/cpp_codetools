#include "ExplorerController.h"

#include "CommandsController.h"
#include "DocumentsController.h"

#include <ProjectExplorer.h>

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
