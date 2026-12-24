#include "NewFileController.h"

#include "BuildController.h"
#include "CommandsController.h"
#include "DocumentsController.h"
#include "ExplorerController.h"
#include "NewFileDialog.h"

#include <build/cmakebackend.h>

#include <CMakeEditService.h>

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/textinputdialog.h>
#include <newui/utils.h>

#include <filesystem>

namespace codetools
{
    void NewFileController::bind(IdeContext& context, BuildController& build, ExplorerController& explorer)
    {
        context_ = &context;
        build_ = &build;
        explorer_ = &explorer;
        context.commands->add({"file.newFile", [this]() { newFile(defaultFolder()); }, {}, newui::vkLetterN, newui::kmCtrl});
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

    std::shared_ptr<const cmakemodel::Model> NewFileController::cmake() const
    {
        const std::shared_ptr<build::CMakeBackend> backend = build_->session().cmakeBackend();
        return backend != nullptr ? backend->model() : nullptr;
    }

    void NewFileController::newFile(const std::string& folder)
    {
        NewFileDialog dialog;
        dialog.setContext(std::filesystem::u8path(folder), std::filesystem::u8path(explorer_->folder()), cmake());
        dialog.showModal(context_->frame);
        if (dialog.result())
        {
            create(*dialog.result());
        }
    }

    void NewFileController::create(const NewFileRequest& request)
    {
        const std::vector<NewFileText> files = newFiles(request);
        std::string error;
        if (!writeNewFiles(files, error))
        {
            newui::Dialog::showMessageBox(context_->frame->frameHandle(), error, "New File", newui::MessageBoxButtons::Ok, newui::MessageBoxIcon::Warning);
            return;
        }
        std::string made;
        for (const NewFileText& file : files)
        {
            made += (made.empty() ? "Created " : " and ") + file.path.filename().u8string();
        }
        if (!request.target.empty())
        {
            made += addToTarget(request);
        }
        for (const NewFileText& file : files)
        {
            context_->documents->open(file.path.wstring());
        }
        context_->status(made);
    }

    std::string NewFileController::addToTarget(const NewFileRequest& request)
    {
        const std::shared_ptr<const cmakemodel::Model> model = cmake();
        if (model == nullptr)
        {
            return "; not added to " + request.target + ": the project is no longer configured";
        }
        CodeToolsVsix::CMakeEditRequest edit;
        edit.target = request.target;
        edit.item = sourceOf(request).u8string();
        const CodeToolsVsix::CMakeEditOutcome outcome = CodeToolsVsix::CMakeEditService(CodeToolsVsix::documentEditService()).apply(*model, edit);
        if (outcome.status == cmakemodel::EditStatus::Unchanged)
        {
            return "; " + request.target + " lists it already";
        }
        if (!outcome.applied)
        {
            return "; not added to " + request.target + ": " + outcome.reason;
        }
        context_->documents->tabs().refreshTitles();   // CMakeLists.txt may be open
        std::string error;
        const bool configuring = build_->run(build::Action::Configure, "", error);
        return ", added to " + request.target + (configuring ? "" : " (not configured: " + error + ")");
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
