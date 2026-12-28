#pragma once

#include "IdeContext.h"

#include <CppEditor.h>

#include <newui/controllers.h>

#include <map>
#include <string>
#include <utility>
#include <vector>

namespace newui
{
    class MenuItem;
}

namespace codetools
{
    // Edit > Format Document and Format Selection (clang-format, CppEditor::formatNow()), and formatting on save
    // (Settings::kFormatOnSave).
    class FormatController : public newui::Controller
    {
    public:
        void bind(IdeContext& context);
        // The Edit menu's items: off, and saying why, for a file that isn't formatted. After the menus are bound.
        void bindMenu(std::vector<std::pair<newui::MenuItem*, std::string>> items);

        // An ask for `path` with the user's fallback style.
        static CodeToolsVsix::FormatAsk askFor(const std::wstring& path);

    private:
        CodeToolsVsix::CppEditor* activeEditor() const;
        bool canFormat() const;
        // "Format Document", or that and why it can't.
        std::string nameOf(const std::string& command) const;
        void format(bool selection);
        void report(const CodeToolsVsix::CppEditor::FormatReport& report);
        // Before a save: formats, and leaves in `note` why it didn't. A large text is saved as it is, then formatted and saved again.
        void formatForSave(CodeToolsVsix::CppEditor& editor, const std::wstring& path, std::string& note);
        void formatInBackground(CodeToolsVsix::CppEditor& editor, const CodeToolsVsix::FormatAsk& ask, bool save);
        void formatted(CodeToolsVsix::CppEditor& editor, const CodeToolsVsix::CppEditor::FormatReport& report);

        struct Running
        {
            std::wstring path;
            bool save = false;   // once formatted
            newui::ScopedConnection done;
        };
        IdeContext* context_ = nullptr;
        std::vector<std::pair<newui::MenuItem*, std::string>> menu_;   // the frame's, with their commands
        std::map<CodeToolsVsix::CppEditor*, Running> running_;         // dropped when done, or when the editor's tab is gone
        bool savingFormatted_ = false;
    };
}
