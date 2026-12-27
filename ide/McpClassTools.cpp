// class_* and diagram_edit tools (docs/class-view-plan.md §6, CL-5): the class model read as plain data, and class edits
// through the same ClassEdits back end as the views (ClassTools.cpp), one undo step a call.

#include "McpController.h"

#include "McpArgs.h"

#include <ClassTools.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <thread>

using namespace CodeToolsVsix;

namespace codetools
{
    mcp::JsonReply McpController::classRead(const std::string& name, const json5::value& args)
    {
        scripting::ClassHost& classes = *context_->hosts.classes;
        std::string text;
        if (name == "class_find")
        {
            const long long limit = argInt(args, "limit", kDefaultClassFindLimit);
            text = classes.findClasses(argString(args, "filter"), static_cast<std::size_t>(limit < 1 ? 1 : limit));
        }
        else if (name == "class_info")
        {
            text = classes.classInfo(argString(args, "class"), argBool(args, "inherited", false));
        }
        else
        {
            const long long depth = argInt(args, "depth", 1);
            text = classes.classRelations(argString(args, "class"), depth > 1 ? static_cast<std::size_t>(depth) : 1);
        }
        mcp::JsonReply reply;
        json5::from_string(text, reply.doc());
        return reply;
    }

    mcp::JsonReply McpController::classEdit(const json5::value& args)
    {
        mcp::ResultBuilder request;
        if (const json5::value operations = mcp::jget(args, "operations"); operations.is_array())
        {
            request.value("operations", operations);
        }
        const scripting::ClassEditResult done = context_->hosts.classes->editClasses(mcp::toJsonText(request.finish()), "Claude");
        showStatus(done.undo);
        mcp::ResultBuilder b;
        std::string summary;
        for (const std::string& w : done.operations)
        {
            summary += (summary.empty() ? "" : "; ") + w;
        }
        b.str("summary", summary).str("undo", done.undo).num("editId", static_cast<double>(done.id));
        b.beginArray("operations");
        for (const std::string& w : done.operations)
        {
            b.str("", w);
        }
        b.end().beginArray("files");
        for (const std::string& f : done.files)
        {
            b.str("", f);
        }
        b.end();
        return b.finish();
    }

    mcp::JsonReply McpController::callClassEdit(const json5::value& args)
    {
        mcp::JsonReply applied = runOnUi("class_edit", args);
        if (!mcp::jget(applied.doc(), "ok").get_bool(false))
        {
            return applied;
        }
        return withEditChecks(args, applied, {"summary", "undo"}, {"operations", "files"});
    }

    mcp::JsonReply McpController::withEditChecks(const json5::value& args, const mcp::JsonReply& applied, const std::vector<const char*>& texts,
                                                 const std::vector<const char*>& lists)
    {
        const json5::value& doc = applied.doc();
        const json5::value idValue = mcp::jget(doc, "editId");
        const std::uint64_t id = idValue.is_number() ? static_cast<std::uint64_t>(idValue.get<double>()) : 0;
        // The edit's checks (the compile check among them) run on the class edits' worker: wait for them, a while.
        long long waitSeconds = argInt(args, "waitSeconds", kClassEditWaitSeconds);
        waitSeconds = waitSeconds < 0 ? 0 : waitSeconds > kMaxClassEditWaitSeconds ? kMaxClassEditWaitSeconds : waitSeconds;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(waitSeconds);
        scripting::ClassChecks checks;
        checks.running = id != 0;
        while (checks.running)
        {
            if (!waitOnUi([this, id, &checks]() { checks = context_->hosts.classes->classChecks(id); }))
            {
                break;
            }
            if (!checks.running || std::chrono::steady_clock::now() >= deadline)
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(kClassEditPollMs));
        }

        mcp::ResultBuilder b;
        for (const char* key : texts)
        {
            b.str(key, mcp::jget(doc, key).get_c_str(""));
        }
        for (const char* key : lists)
        {
            b.value(key, mcp::jget(doc, key));
        }
        b.beginArray("diagnostics");
        for (const scripting::Problem& p : checks.problems)
        {
            b.beginObject().str("file", p.file).num("line", static_cast<double>(p.line));
            if (p.column > 0)
            {
                b.num("column", static_cast<double>(p.column));
            }
            b.str("severity", p.severity).str("message", p.message).end();
        }
        b.end();
        if (checks.running)
        {
            b.boolean("checksRunning", true).str("note", "the edit's checks were still running when this answered; class_info shows "
                                                          "their problems once they finish");
        }
        return b.finish();
    }

    mcp::JsonReply McpController::diagramEdit(const json5::value& args)
    {
        const scripting::DiagramEditResult done =
            context_->hosts.classes->editDiagram(argString(args, "path"), exactJson(mcp::jget(args, "operations")));
        noteMcpEdit(done.edit);
        showStatus("Claude: edited the diagram " + std::filesystem::u8path(done.edit.path).filename().u8string());
        mcp::ResultBuilder b;
        b.str("path", done.edit.path).boolean("changed", done.edit.after != done.edit.before);
        b.beginArray("classes");
        for (const std::string& name : done.classes)
        {
            b.str("", name);
        }
        b.end();
        return b.finish();
    }
}
