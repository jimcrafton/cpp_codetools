// class_* and diagram_edit tools (docs/class-view-plan.md §6, CL-5): the class model read as plain data, and class edits
// through the same ClassEdits back end as the views (ClassTools.cpp), one undo step a call.

#include "McpController.h"

#include "DocumentsController.h"
#include "ExplorerController.h"
#include "McpArgs.h"

#include <ClassDiagramEditor.h>
#include <ClassDiagramModel.h>
#include <ClassEdits.h>
#include <ClassTools.h>
#include <DocumentTabs.h>

#include <newui/utils.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <thread>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace
    {
        std::string fileText(const std::wstring& path)
        {
            return std::filesystem::path(path).generic_u8string();
        }
    }

    mcp::JsonReply McpController::classRead(const std::string& name, const json5::value& args)
    {
        const std::shared_ptr<const ClassSnapshot> classes = explorer_.classesNow({});
        if (classes == nullptr)
        {
            return mcp::errorResult("the class model isn't ready yet (no folder is open, or it is still loading)");
        }
        mcp::ResultBuilder b;
        std::string error;
        if (name == "class_find")
        {
            const long long limit = argInt(args, "limit", kDefaultClassFindLimit);
            findClasses(b, *classes, argString(args, "filter"), static_cast<std::size_t>(limit < 1 ? 1 : limit));
            return b.finish();
        }
        if (name == "class_info")
        {
            if (!describeClass(b, *classes, argString(args, "class"), argBool(args, "inherited", false), error))
            {
                return mcp::errorResult(error);
            }
            return b.finish();
        }
        long long depth = argInt(args, "depth", 1);
        depth = depth < 1 ? 1 : depth > static_cast<long long>(kMaxRelationDepth) ? static_cast<long long>(kMaxRelationDepth) : depth;
        if (!describeRelations(b, *classes, argString(args, "class"), static_cast<std::size_t>(depth), error))
        {
            return mcp::errorResult(error);
        }
        return b.finish();
    }

    mcp::JsonReply McpController::classEdit(const json5::value& args)
    {
        ClassEdits& edits = context_->documents->classEdits();
        const ClassToolEdit done = runClassEdit(edits, mcp::jget(args, "operations"),
                                                [this](const std::vector<std::pair<std::wstring, std::wstring>>& files) {
                                                    return explorer_.classesNow(files);
                                                });
        if (!done.ok)
        {
            return mcp::errorResult(done.error);
        }
        context_->documents->tabs().refreshTitles();
        showStatus(done.undo);
        mcp::ResultBuilder b;
        std::string summary;
        for (const std::string& w : done.done)
        {
            summary += (summary.empty() ? "" : "; ") + w;
        }
        b.str("summary", summary).str("undo", done.undo).num("editId", static_cast<double>(done.id));
        b.beginArray("operations");
        for (const std::string& w : done.done)
        {
            b.str("", w);
        }
        b.end().beginArray("files");
        for (const std::wstring& f : done.files)
        {
            b.str("", fileText(f));
        }
        b.end();
        return b.finish();
    }

    mcp::JsonReply McpController::callClassEdit(const json5::value& args)
    {
        mcp::JsonReply applied = runOnUi("class_edit", args);
        const json5::value& doc = applied.doc();
        if (!mcp::jget(doc, "ok").get_bool(false))
        {
            return applied;
        }
        const json5::value idValue = mcp::jget(doc, "editId");
        const std::uint64_t id = idValue.is_number() ? static_cast<std::uint64_t>(idValue.get<double>()) : 0;
        // The edit's checks (the compile check among them) run on the class edits' worker: wait for them, a while.
        long long waitSeconds = argInt(args, "waitSeconds", kClassEditWaitSeconds);
        waitSeconds = waitSeconds < 0 ? 0 : waitSeconds > kMaxClassEditWaitSeconds ? kMaxClassEditWaitSeconds : waitSeconds;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(waitSeconds);
        bool running = id != 0;
        while (running)
        {
            if (!waitOnUi([this, id, &running]() { running = context_->documents->classEdits().checking(id); }))
            {
                break;
            }
            if (!running || std::chrono::steady_clock::now() >= deadline)
            {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(kClassEditPollMs));
        }
        std::vector<EditDiagnostic> found;
        waitOnUi([this, id, &found]() { found = context_->documents->classEdits().diagnosticsOf(id); });

        mcp::ResultBuilder b;
        for (const char* key : {"summary", "undo"})
        {
            b.str(key, mcp::jget(doc, key).get_c_str(""));
        }
        for (const char* key : {"operations", "files"})
        {
            b.value(key, mcp::jget(doc, key));
        }
        b.beginArray("diagnostics");
        for (const EditDiagnostic& d : found)
        {
            b.beginObject().str("file", fileText(d.path)).num("line", static_cast<double>(d.line));
            if (d.column > 0)
            {
                b.num("column", static_cast<double>(d.column));
            }
            b.str("severity", d.isError ? "error" : "warning").str("message", d.message).end();
        }
        b.end();
        if (running)
        {
            b.boolean("checksRunning", true).str("note", "the edit's checks were still running when this answered; class_info shows "
                                                          "their problems once they finish");
        }
        return b.finish();
    }

    mcp::JsonReply McpController::diagramEdit(const json5::value& args)
    {
        const std::string path = argString(args, "path");
        if (path.empty() || !std::filesystem::u8path(path).is_absolute())
        {
            return mcp::errorResult("path must be the .ctdiagram's absolute path");
        }
        if (newui::toLowerCase(std::filesystem::u8path(path).extension().u8string()) != ".ctdiagram")
        {
            return mcp::errorResult(path + " is not a class diagram (.ctdiagram)");
        }
        auto* editor = dynamic_cast<ClassDiagramEditor*>(context_->documents->openAt(newui::utf8ToWide(path), 1, 1));
        if (editor == nullptr || editor->view() == nullptr)
        {
            return mcp::errorResult("can't open " + path + " as a class diagram");
        }
        ClassDiagramModel& model = editor->view()->model();
        const std::shared_ptr<const ClassSnapshot> classes = explorer_.classesNow({});
        if (classes == nullptr)
        {
            return mcp::errorResult("the class model isn't ready yet");
        }
        model.setSnapshot(classes);
        // Checked first, applied after: all or nothing.
        struct Step
        {
            std::string op;
            std::string id;
            classmodel::Access band = classmodel::Access::Public;
            bool folded = true;
            double x = 0.0;
            double y = 0.0;
        };
        std::vector<Step> steps;
        std::size_t index = 0;
        for (const json5::value& op : json5::array_view(mcp::jget(args, "operations")))
        {
            ++index;
            Step s;
            s.op = argString(op, "op");
            const auto refuse = [&](const std::string& why) {
                return mcp::errorResult("operation " + std::to_string(index) + " (" + s.op + "): " + why + "; nothing was changed");
            };
            if (s.op != "relayout")
            {
                std::string error;
                const classmodel::Type* type = classNamed(*classes, argString(op, "class"), error);
                if (type == nullptr)
                {
                    return refuse(error);
                }
                s.id = type->id;
                if ((s.op == "remove" || s.op == "fold" || s.op == "move") && model.box(s.id) == nullptr)
                {
                    return refuse(type->qualifiedName + " isn't on the diagram");
                }
            }
            if (s.op == "fold")
            {
                const std::string band = argString(op, "band");
                s.band = band == "private" ? classmodel::Access::Private : band == "protected" ? classmodel::Access::Protected : classmodel::Access::Public;
                if (band != "public" && band != "protected" && band != "private")
                {
                    return refuse("band is public, protected or private");
                }
                s.folded = argBool(op, "folded", true);
            }
            else if (s.op == "move")
            {
                s.x = static_cast<double>(argInt(op, "x", 0));
                s.y = static_cast<double>(argInt(op, "y", 0));
            }
            else if (s.op != "add" && s.op != "add_related" && s.op != "remove" && s.op != "relayout")
            {
                return refuse("unknown operation (add, add_related, remove, fold, move, relayout)");
            }
            steps.push_back(s);
        }
        if (steps.empty())
        {
            return mcp::errorResult("\"operations\" must be a non-empty array");
        }
        std::wstring before;
        editor->documentText(before);
        const bool onlyMcpBefore = !editor->isDirty() || editedOnlyByMcp(path, before);
        for (const Step& s : steps)
        {
            if (s.op == "add")
            {
                model.addClass(s.id);
            }
            else if (s.op == "add_related")
            {
                model.addRelated(s.id);
            }
            else if (s.op == "remove")
            {
                model.remove(s.id);
            }
            else if (s.op == "fold")
            {
                model.setFolded(s.id, s.band, s.folded);
            }
            else if (s.op == "move")
            {
                model.moveBox(s.id, static_cast<float>(s.x), static_cast<float>(s.y));
            }
            else
            {
                model.relayout();
            }
        }
        std::wstring after;
        editor->documentText(after);
        if (after != before)
        {
            noteMcpEdit(path, before, after, onlyMcpBefore);
        }
        context_->documents->tabs().refreshTitles();
        showStatus("Claude: edited the diagram " + std::filesystem::u8path(path).filename().u8string());
        mcp::ResultBuilder b;
        b.str("path", path).boolean("changed", after != before);
        b.beginArray("classes");
        for (const auto& box : model.boxes())
        {
            b.str("", box.name);
        }
        b.end();
        return b.finish();
    }
}
