#include "LanguageCommandsController.h"

#include "CommandsController.h"
#include "DocumentsController.h"
#include "LanguageController.h"

#include <newui/utils.h>

namespace codetools
{
    void LanguageCommandsController::bind(IdeContext& context, std::vector<LanguageController*> languages)
    {
        context_ = &context;
        languages_ = std::move(languages);
        context.commands->add(mcpSafe({"edit.goToDefinition", [this]() { goToDefinition(); },
                                       [this]() { return languageOf(activeEditor()) != nullptr; }, newui::vkF12}));
        context.commands->add(mcpSafe({"edit.complete", [this]() { complete(); }, [this]() { return languageOf(activeEditor()) != nullptr; },
                                       newui::vkSpaceBar, newui::kmCtrl}));
    }

    CodeToolsVsix::CppEditor* LanguageCommandsController::activeEditor() const
    {
        auto* editor = dynamic_cast<CodeToolsVsix::CppEditor*>(context_->documents->tabs().activeEditor());
        return editor != nullptr && editor->textControl() != nullptr ? editor : nullptr;
    }

    LanguageController* LanguageCommandsController::languageOf(const CodeToolsVsix::CppEditor* editor) const
    {
        if (editor == nullptr)
        {
            return nullptr;
        }
        for (LanguageController* language : languages_)
        {
            if (language->handles(*editor))
            {
                return language;
            }
        }
        return nullptr;
    }

    bool LanguageCommandsController::goToDefinition()
    {
        CodeToolsVsix::CppEditor* editor = activeEditor();
        LanguageController* language = languageOf(editor);
        if (language == nullptr)
        {
            return false;
        }
        if (!editor->analyzes())
        {
            context_->status("Off for this large file: Turn on, above its text, brings it back");
            return false;
        }
        return language->goToDefinition(*editor, newui::wideToUtf8(context_->documents->tabs().activePath()));
    }

    bool LanguageCommandsController::complete()
    {
        CodeToolsVsix::CppEditor* editor = activeEditor();
        LanguageController* language = languageOf(editor);
        if (language == nullptr)
        {
            return false;
        }
        if (!editor->analyzes())
        {
            context_->status("Off for this large file: Turn on, above its text, brings it back");
            return false;
        }
        return language->complete(*editor, newui::wideToUtf8(context_->documents->tabs().activePath()));
    }
}
