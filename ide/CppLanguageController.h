#pragma once

#include "LanguageController.h"

namespace codetools
{
    // C++ hover and Go to Definition, from each editor's own libclang parse (CppEditor::describeAt, goToDefinition).
    class CppLanguageController : public LanguageController
    {
    public:
        bool handles(const CodeToolsVsix::CppEditor& editor) const override;
        bool goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& path) override;

    protected:
        void pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& path, std::size_t offset) override;
        void connectEditor(CodeToolsVsix::CppEditor& editor, std::vector<newui::ScopedConnection>& connections) override;
    };
}
