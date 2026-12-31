#pragma once

#include "../IdeContext.h"

#include <functional>
#include <optional>
#include <string>

namespace CodeToolsVsix
{
    class DocumentTabs;
}

namespace codetools
{
    class MergeView;
}

// A merge editor's file, read and written through its own editor, so that the result can be undone there too.
namespace codetools::mergefile
{
    std::wstring withoutReturns(std::wstring text);

    // The file's text as its editor has it, with "\n"; nothing when it can't be opened as text. open: opens it, behind the one shown.
    std::optional<std::wstring> textNow(CodeToolsVsix::DocumentTabs& tabs, const std::wstring& path, bool open);

    // Writes the view's result to the file. before: what the file had when it was read; when it has something else now, the user is asked.
    // isOpen: the view still is, after the question. False: not written, and said.
    bool write(IdeContext& context, MergeView& view, const std::wstring& path, const std::wstring& before, const std::function<bool()>& isOpen,
               const std::function<void(const std::string&)>& say);
}
