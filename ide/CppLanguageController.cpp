#include "CppLanguageController.h"

#include <newui/runloop.h>

namespace codetools
{
    bool CppLanguageController::handles(const CodeToolsVsix::CppEditor& editor) const
    {
        return editor.fileKind() == CodeToolsVsix::CppEditor::FileKind::Cpp;
    }

    void CppLanguageController::connectEditor(CodeToolsVsix::CppEditor& editor, std::vector<newui::ScopedConnection>& connections)
    {
        connections.emplace_back(editor.onDescribed.add([](CodeToolsVsix::CppEditor& sender, const CodeToolsVsix::CppEditor::Description& description) {
            sender.showHover(description.offset, description.version, description.text);
            return newui::SyncReturn::Handled;
        }));
        connections.emplace_back(editor.onDefinitionFound.add([this](CodeToolsVsix::CppEditor&, const CodeToolsVsix::CppEditor::DefinitionTarget& target) {
            loop_->post(this, [this, target]() { definitionFound(target); });   // opening a tab: not inside the editor's event
            return newui::SyncReturn::Handled;
        }));
    }

    void CppLanguageController::pointerRested(CodeToolsVsix::CppEditor& editor, const std::string& /*path*/, std::size_t offset)
    {
        editor.describeAt(offset);
    }

    bool CppLanguageController::goToDefinition(CodeToolsVsix::CppEditor& editor, const std::string& /*path*/)
    {
        sync();   // its events are connected
        return editor.goToDefinition();
    }
}
