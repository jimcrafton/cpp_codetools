#include "NewFileController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "NewFileDialog.h"
#include "hosts/CreateHostController.h"

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/textinputdialog.h>
#include <newui/utils.h>

#include <filesystem>

namespace codetools
{
    void NewFileController::bind(IdeContext& context, CreateHostController& creator, ExplorerController& explorer)
    {
        context_ = &context;
        creator_ = &creator;
        explorer_ = &explorer;
        context.commands->add(withIcon("Images/icons/toolbar/new.svg", {"file.newFile", [this]() { newFile(defaultFolder()); }, {}, newui::vkLetterN, newui::kmCtrl}));
        connect(explorer.onNewFile, [this](ExplorerController&, const std::string& folder) {
            newFile(folder);
            return newui::SyncReturn::Handled;
        });
        connect(explorer.onNewFolder, [this](ExplorerController&, const std::string& parent) {
            newFolder(parent);
            return newui::SyncReturn::Handled;
        });
    }

    std::string NewFileController::defaultFolder() const
    {
        const std::filesystem::path active(context_->documents->tabs().activePath());
        return active.has_parent_path() ? active.parent_path().u8string() : explorer_->folder();
    }

    void NewFileController::newFile(const std::string& folder)
    {
        NewFileDialog dialog;
        dialog.setContext(std::filesystem::u8path(folder), std::filesystem::u8path(explorer_->folder()), creator_->cmake());
        dialog.showModal(context_->frame);
        if (!dialog.result())
        {
            return;
        }
        const NewFileRequest& asked = *dialog.result();
        scripting::NewFileSpec spec;
        spec.path = (asked.folder / std::filesystem::u8path(asked.name)).u8string();
        for (const NewFileKindInfo& info : newFileKinds())
        {
            spec.kind = info.kind == asked.kind ? info.id : spec.kind;
        }
        spec.target = asked.target;
        try
        {
            context_->status(creator_->newFile(spec, false).summary);
        }
        catch (const scripting::HostError& e)
        {
            newui::Dialog::showMessageBox(context_->frame->frameHandle(), e.what(), "New File", newui::MessageBoxButtons::Ok, newui::MessageBoxIcon::Warning);
        }
    }

    void NewFileController::newFolder(const std::string& parent)
    {
        const std::filesystem::path at = std::filesystem::u8path(parent).make_preferred();
        std::u16string text;
        std::string message = "New folder in " + at.u8string();
        while (newui::TextInputDialog::ask(context_->frame, "New Folder", message, text))
        {
            const std::string name = newui::utf16ToUtf8(text);
            std::string problem = checkFileName(name);
            if (problem.empty())
            {
                std::error_code ec;
                if (std::filesystem::create_directory(at / std::filesystem::u8path(name), ec))
                {
                    context_->status("Created the folder " + name);
                    return;
                }
                problem = ec ? "Couldn't create it: Windows error " + std::to_string(ec.value()) : name + " is already there.";
            }
            message = "! " + problem;   // asked again, with what was typed
        }
    }
}
