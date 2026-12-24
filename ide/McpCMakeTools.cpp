// McpController's cmake_* tools: read the selected preset's File API model and edit the project's CMake files through
// CMakeEditService (docs/ide-plan.md, "CMake project editing"). On the UI thread, like the other IDE tools.

#include "McpController.h"

#include "McpArgs.h"

#include <newui/utils.h>

namespace codetools
{
    namespace
    {
        std::vector<std::wstring> linesOf(const std::wstring& text)
        {
            std::vector<std::wstring> lines;
            std::wstring line;
            for (wchar_t c : text)
            {
                if (c == L'\n')
                {
                    lines.push_back(line);
                    line.clear();
                }
                else if (c != L'\r')
                {
                    line += c;
                }
            }
            lines.push_back(line);
            return lines;
        }

        // The lines that differ between before and after: removed and added, from `startLine` (1-based) on.
        void addPreview(mcp::ResultBuilder& b, const std::wstring& before, const std::wstring& after)
        {
            const std::vector<std::wstring> a = linesOf(before);
            const std::vector<std::wstring> z = linesOf(after);
            std::size_t head = 0;
            while (head < a.size() && head < z.size() && a[head] == z[head])
            {
                ++head;
            }
            std::size_t tail = 0;
            while (tail < a.size() - head && tail < z.size() - head && a[a.size() - 1 - tail] == z[z.size() - 1 - tail])
            {
                ++tail;
            }
            b.beginObject("preview").num("startLine", static_cast<double>(head + 1));
            b.beginArray("removed");
            for (std::size_t i = head; i < a.size() - tail; ++i)
            {
                b.str("", newui::wideToUtf8(a[i]));
            }
            b.end().beginArray("added");
            for (std::size_t i = head; i < z.size() - tail; ++i)
            {
                b.str("", newui::wideToUtf8(z[i]));
            }
            b.end().end();
        }

        scripting::CMakeEdit cmakeRequest(const std::string& name, const json5::value& args)
        {
            using Kind = scripting::CMakeEdit::Kind;
            const bool source = name == "cmake_add_source" || name == "cmake_remove_source";
            scripting::CMakeEdit edit;
            edit.kind = name == "cmake_add_source" ? Kind::AddSource
                        : name == "cmake_remove_source" ? Kind::RemoveSource
                        : name == "cmake_add_link" ? Kind::AddLink : Kind::RemoveLink;
            edit.target = argString(args, "target");
            edit.item = argString(args, source ? "path" : "item");
            edit.scope = argString(args, "scope");
            return edit;
        }
    }

    mcp::JsonReply McpController::cmakeTarget(const json5::value& args)
    {
        mcp::JsonReply reply;
        json5::from_string(context_->hosts.cmake->cmakeTarget(argString(args, "target")), reply.doc());
        return reply;
    }

    std::string McpController::cmakeEditFile(const std::string& name, const json5::value& args)
    {
        try
        {
            const scripting::CMakeEditResult plan = context_->hosts.cmake->editCMake(cmakeRequest(name, args), true);
            return plan.status == "changed" ? plan.file : std::string();
        }
        catch (const scripting::HostError&)
        {
            return {};   // the tool reports it
        }
    }

    mcp::JsonReply McpController::cmakeEdit(const std::string& name, const json5::value& args)
    {
        const bool dryRun = argBool(args, "dryRun", false);
        const scripting::CMakeEdit edit = cmakeRequest(name, args);
        const scripting::CMakeEditResult result = context_->hosts.cmake->editCMake(edit, dryRun);

        const bool changed = result.status == "changed";
        mcp::ResultBuilder b(result.status != "refused" && (dryRun || !changed || result.applied));
        b.str("status", result.status).boolean("applied", result.applied);
        if (!result.file.empty())
        {
            b.str("file", result.file);
        }
        if (result.line > 0)
        {
            b.num("line", static_cast<double>(result.line));
        }
        if (!result.reason.empty())
        {
            b.str("reason", result.reason);
        }
        if (changed)
        {
            addPreview(b, result.before, result.after);
        }
        if (result.applied)
        {
            if (editObserver_)
            {
                editObserver_(currentPid_, newui::utf8ToWide(result.file), result.before, result.after);
            }
            b.boolean("openInEditor", result.open);
            showStatus(name + " " + edit.target + " " + edit.item);
            if (argBool(args, "configure", true))
            {
                try
                {
                    context_->hosts.build->startBuild("configure", "", "");
                    b.str("configure", "started: build_status with waitSeconds waits for it");
                }
                catch (const scripting::HostError& e)
                {
                    b.str("configure", std::string("not started: ") + e.what());
                }
            }
        }
        return b.finish();
    }
}
