// McpController's cmake_* tools: read the selected preset's File API model and edit the project's CMake files through
// CMakeEditService (docs/ide-plan.md, "CMake project editing"). On the UI thread, like the other IDE tools.

#include "McpController.h"

#include "BuildController.h"
#include "DocumentsController.h"
#include "McpArgs.h"

#include <CMakeEditService.h>
#include <DocumentTabs.h>

#include <newui/utils.h>

#include <algorithm>

using namespace CodeToolsVsix;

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
        void addPreview(mcp::ResultBuilder& b, const std::wstring& before, const std::vector<cmakemodel::TextEdit>& edits)
        {
            std::wstring after = before;
            if (!cmakemodel::applyEdits(after, edits))
            {
                return;
            }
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

        std::string absolute(const cmakemodel::Model& model, const std::string& file)
        {
            const std::filesystem::path p = std::filesystem::u8path(file);
            return (p.is_absolute() ? p : std::filesystem::u8path(model.sourceDir) / p).lexically_normal().u8string();
        }

        void addLocation(mcp::ResultBuilder& b, const cmakemodel::Model& model, const cmakemodel::Location& at)
        {
            if (at.valid())
            {
                b.str("file", absolute(model, at.file)).num("line", at.line);
            }
        }
    }

    std::vector<mcp::ToolInfo> McpController::cmakeTools()
    {
        const mcp::ParamInfo kTarget{"target", "string", "Target name (see build_presets or cmake_target)."};
        const mcp::ParamInfo kDryRun{"dryRun", "boolean", "Only show what would change (default false)."};
        const mcp::ParamInfo kConfigure{"configure", "boolean",
                                        "After the edit, configure the selected preset, which saves open documents first (default true)."};
        const mcp::ParamInfo path{"path", "string", "The source file: absolute, or relative to the project's source folder."};
        const mcp::ParamInfo item{"item", "string", "What target_link_libraries takes: a target or library name."};
        return {
            {"cmake_target",
             "A target as CMake reports it for the selected preset (after a configure): where it is declared, its sources and "
             "links, each with the CMake file and line that lists it.",
             {kTarget},
             {"target"}},
            {"cmake_add_source",
             "Adds a source file to a target's CMake file: next to its other sources, in their layout (or the PRIVATE section "
             "of target_sources, or the set() of the variable it uses). Refuses what it can't edit safely (file(GLOB), targets "
             "made in a foreach or function) and says why. An open CMake file gets one undoable edit.",
             {kTarget, path, kDryRun, kConfigure},
             {"target", "path"}},
            {"cmake_remove_source", "Removes a source file from a target's CMake file (wherever it is listed literally).",
             {kTarget, path, kDryRun, kConfigure},
             {"target", "path"}},
            {"cmake_add_link",
             "Adds a library to a target's target_link_libraries (the matching scope section, or a new call after the "
             "target's other target_* commands).",
             {kTarget, item, {"scope", "string", "private (default), public or interface."}, kDryRun, kConfigure},
             {"target", "item"}},
            {"cmake_remove_link", "Removes a library from a target's target_link_libraries calls.",
             {kTarget, item, kDryRun, kConfigure},
             {"target", "item"}},
        };
    }

    mcp::JsonReply McpController::cmakeTarget(const json5::value& args)
    {
        const std::shared_ptr<const cmakemodel::Model> model = build_.session().model();
        if (model == nullptr)
        {
            return mcp::errorResult("no CMake model yet for " + build_.selectedPreset() + ": build_configure first");
        }
        const std::string name = argString(args, "target");
        const cmakemodel::Target* t = model->find(name);
        if (t == nullptr)
        {
            return mcp::errorResult("no target " + name + " in " + build_.selectedPreset() + " (see build_presets)");
        }
        mcp::ResultBuilder b;
        // Lower case, as build_presets gives them.
        b.str("target", t->name).str("type", newui::toLowerCase(cmakemodel::toString(t->type)));
        b.str("kind", newui::toLowerCase(cmakemodel::toString(t->kind)));
        b.beginObject("declared").str("command", t->defined.command);
        addLocation(b, *model, t->defined);
        b.end();
        b.beginArray("sources");
        for (const cmakemodel::SourceFile& s : model->allSources(*t))
        {
            b.beginObject().str("path", absolute(*model, s.path));
            if (!s.via.empty())
            {
                b.str("via", s.via);
            }
            if (s.generated)
            {
                b.boolean("generated", true);
            }
            if (s.via.empty() && s.defined.valid())
            {
                b.num("listedAt", s.defined.line).str("listedIn", absolute(*model, s.defined.file));
            }
            b.end();
        }
        b.end().beginArray("links");
        for (const cmakemodel::LinkItem& l : t->links)
        {
            const char* kind = l.kind == cmakemodel::LinkKind::Target ? "target" : l.kind == cmakemodel::LinkKind::Imported ? "imported" : "file";
            b.beginObject().str("name", l.name).str("kind", kind);
            addLocation(b, *model, l.defined);
            b.end();
        }
        b.end();
        return b.finish();
    }

    std::string McpController::cmakeEditFile(const std::string& name, const json5::value& args)
    {
        const std::shared_ptr<const cmakemodel::Model> model = build_.session().model();
        CMakeEditRequest request;
        std::string error;
        if (model == nullptr || !cmakeRequest(name, args, request, error))
        {
            return {};
        }
        const CMakeEditOutcome outcome = CMakeEditService(documentEditService()).plan(*model, request);
        return outcome.status == cmakemodel::EditStatus::Changed ? outcome.file.u8string() : std::string();
    }

    bool McpController::cmakeRequest(const std::string& name, const json5::value& args, CMakeEditRequest& request, std::string& error)
    {
        request.target = argString(args, "target");
        if (name == "cmake_add_source" || name == "cmake_remove_source")
        {
            request.kind = name == "cmake_add_source" ? CMakeEditRequest::Kind::AddSource : CMakeEditRequest::Kind::RemoveSource;
            request.item = argString(args, "path");
        }
        else
        {
            request.kind = name == "cmake_add_link" ? CMakeEditRequest::Kind::AddLink : CMakeEditRequest::Kind::RemoveLink;
            request.item = argString(args, "item");
            const std::string scope = newui::toLowerCase(argString(args, "scope"));
            if (scope == "public")
            {
                request.scope = cmakemodel::LinkScope::Public;
            }
            else if (scope == "interface")
            {
                request.scope = cmakemodel::LinkScope::Interface;
            }
            else if (!scope.empty() && scope != "private")
            {
                error = "scope must be private, public or interface";
                return false;
            }
        }
        if (request.target.empty() || request.item.empty())
        {
            error = request.kind == CMakeEditRequest::Kind::AddSource || request.kind == CMakeEditRequest::Kind::RemoveSource
                        ? "target and path are required"
                        : "target and item are required";
            return false;
        }
        return true;
    }

    mcp::JsonReply McpController::cmakeEdit(const std::string& name, const json5::value& args)
    {
        const std::shared_ptr<const cmakemodel::Model> model = build_.session().model();
        if (model == nullptr)
        {
            return mcp::errorResult("no CMake model yet for " + build_.selectedPreset() + ": build_configure first");
        }
        CMakeEditRequest request;
        std::string error;
        if (!cmakeRequest(name, args, request, error))
        {
            return mcp::errorResult(error);
        }

        CMakeEditService service(documentEditService());
        const bool dryRun = argBool(args, "dryRun", false);
        const CMakeEditOutcome outcome = dryRun ? service.plan(*model, request) : service.apply(*model, request);

        mcp::ResultBuilder b(outcome.status != cmakemodel::EditStatus::Refused && (dryRun || outcome.status != cmakemodel::EditStatus::Changed || outcome.applied));
        b.str("status", toString(outcome.status)).boolean("applied", outcome.applied);
        if (!outcome.file.empty())
        {
            b.str("file", outcome.file.u8string());
        }
        if (outcome.line > 0)
        {
            b.num("line", outcome.line);
        }
        if (!outcome.reason.empty())
        {
            b.str("reason", outcome.reason);
        }
        if (outcome.status == cmakemodel::EditStatus::Changed)
        {
            addPreview(b, outcome.before, outcome.edits);
        }
        if (outcome.applied)
        {
            const bool open = tabIndexOf(outcome.file.u8string()) != static_cast<std::size_t>(-1);
            b.boolean("openInEditor", open);
            if (open)
            {
                context_->documents->tabs().refreshTitles();
            }
            context_->status("MCP: " + name + " " + request.target + " " + request.item);
            if (argBool(args, "configure", true))
            {
                std::string error;
                if (build_.run(build::Action::Configure, "", error))
                {
                    b.str("configure", "started: build_status with waitSeconds waits for it");
                }
                else
                {
                    b.str("configure", "not started: " + error);
                }
            }
        }
        return b.finish();
    }
}
