#include "MergeFile.h"

#include "../DocumentsController.h"
#include "MergeView.h"

#include <CppEditor.h>
#include <DocumentTabs.h>

#include <newui/dialogs.h>
#include <newui/frame.h>
#include <newui/utils.h>

#include <cstddef>

namespace codetools::mergefile
{
    using CodeToolsVsix::CppEditor;

    namespace
    {
        // With the line ends most of `like` has.
        std::wstring withEndsOf(const std::wstring& text, const std::wstring& like)
        {
            std::size_t returns = 0;
            std::size_t ends = 0;
            for (std::size_t i = 0; i < like.size(); ++i)
            {
                ends += like[i] == L'\n' ? 1 : 0;
                returns += like[i] == L'\n' && i > 0 && like[i - 1] == L'\r' ? 1 : 0;
            }
            if (returns * 2 <= ends)
            {
                return text;
            }
            std::wstring out;
            for (const wchar_t c : text)
            {
                out += c == L'\n' ? L"\r\n" : std::wstring(1, c);
            }
            return out;
        }

        // What makes `now` into `wanted`, and no more than that: the caret and the undo step stay small.
        CodeToolsVsix::TextEdit editBetween(const std::wstring& now, const std::wstring& wanted)
        {
            const std::size_t least = now.size() < wanted.size() ? now.size() : wanted.size();
            std::size_t start = 0;
            while (start < least && now[start] == wanted[start])
            {
                ++start;
            }
            while (start > 0 && now[start - 1] != L'\n')
            {
                --start;   // whole lines: not inside of a line end or a character
            }
            std::size_t end = 0;
            while (end < least - start && now[now.size() - 1 - end] == wanted[wanted.size() - 1 - end])
            {
                ++end;
            }
            while (end > 0 && now[now.size() - end - 1] != L'\n')
            {
                --end;
            }
            return { start, now.size() - start - end, wanted.substr(start, wanted.size() - start - end) };
        }
    }

    std::wstring withoutReturns(std::wstring text)
    {
        std::size_t at = 0;
        while ((at = text.find(L"\r\n", at)) != std::wstring::npos)
        {
            text.erase(at, 1);
        }
        return text;
    }

    std::optional<std::wstring> textNow(CodeToolsVsix::DocumentTabs& tabs, const std::wstring& path, bool open)
    {
        const auto* editor = dynamic_cast<CppEditor*>(open ? tabs.openInBackground(path, DocumentType::CppSource) : tabs.bufferFor(path));
        if (editor == nullptr)
        {
            return std::nullopt;
        }
        return withoutReturns(editor->snapshot().text);
    }

    bool write(IdeContext& context, MergeView& view, const std::wstring& path, const std::wstring& before, const std::function<bool()>& isOpen,
               const std::function<void(const std::string&)>& say)
    {
        CodeToolsVsix::DocumentTabs& tabs = context.documents->tabs();
        if (view.data() == nullptr || dynamic_cast<CppEditor*>(tabs.openInBackground(path, DocumentType::CppSource)) == nullptr)
        {
            say("The file can't be written: it can't be opened as text");
            return false;
        }
        const std::optional<std::wstring> found = textNow(tabs, path, false);
        if (found && *found != before && *found != view.savedText() &&
            newui::Dialog::showMessageBox(context.frame->frameHandle(),
                view.relative() + " was changed outside of the merge editor since it was opened here.\n\nReplace that with this result? Undo in the file's own tab brings it back.",
                "Merge", newui::MessageBoxButtons::YesNo, newui::MessageBoxIcon::Warning) != newui::DialogResult::Yes)
        {
            return false;
        }
        auto* editor = dynamic_cast<CppEditor*>(tabs.bufferFor(path));   // the box runs the window's messages
        if (editor == nullptr || !isOpen())
        {
            return false;
        }
        const CodeToolsVsix::DocumentSnapshot now = editor->snapshot();
        const std::wstring wanted = withEndsOf(view.savedText(), now.text);
        if (wanted != now.text && editor->applyEdits(now.version, { editBetween(now.text, wanted) }) != CodeToolsVsix::EditStatus::Ok)
        {
            say("The file can't be written: its text can't be edited");
            return false;
        }
        if (!context.documents->saveFile(path))
        {
            return false;   // it said why
        }
        view.saved(textNow(tabs, path, false).value_or(view.savedText()));
        return true;
    }
}
