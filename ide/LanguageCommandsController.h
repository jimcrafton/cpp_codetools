#pragma once

#include "IdeContext.h"

#include <newui/controllers.h>

#include <vector>

namespace CodeToolsVsix
{
    class CppEditor;
}

namespace codetools
{
    class LanguageController;

    // The Edit commands a language answers (Go to Definition, F12), routed to the language of the selected tab.
    class LanguageCommandsController : public newui::Controller
    {
    public:
        // The languages are the window's, like this.
        void bind(IdeContext& context, std::vector<LanguageController*> languages);
        // False when no language handles the selected tab.
        bool goToDefinition();
        bool complete();

    private:
        LanguageController* languageOf(const CodeToolsVsix::CppEditor* editor) const;
        CodeToolsVsix::CppEditor* activeEditor() const;

        IdeContext* context_ = nullptr;
        std::vector<LanguageController*> languages_;
    };
}
