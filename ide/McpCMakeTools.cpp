// McpController's cmake_* tools: read the selected preset's File API model and edit the project's CMake files through
// CMakeEditService (docs/ide-plan.md, "CMake project editing"). On the UI thread, like the other IDE tools.

#include "McpController.h"

#include "BuildController.h"
#include "DocumentsController.h"
#include "McpArgs.h"

#include <build/cmakebackend.h>

#include <CMakeEditService.h>
#include <DocumentTabs.h>

#include <newui/utils.h>

#include <algorithm>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace
    {
        // The build's File API model when the folder builds with CMake; null with `error` otherwise.
        std::shared_ptr<const cmakemodel::Model> cmakeModel(BuildController& build, std::string& error)
        {
            const std::shared_ptr<build::CMakeBackend> cmake = build.session().cmakeBackend();
            std::shared_ptr<const cmakemodel::Model> model = cmake ? cmake->model() : nullptr;
            if (cmake == nullptr)
            {
                const std::shared_ptr<build::Backend> backend = build.session().backend();
                error = "the folder is not built with CMake" +
                        (backend ? " (it builds with " + backend->kind() + "; see build_presets)" : std::string(" (see build_presets)"));
            }
            else if (model == nullptr)
            {
                error = "no CMake model yet for " + build.selectedPreset() + ": build_configure first";
            }
            return model;
        }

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

    mcp::JsonReply McpController::cmakeTarget(const json5::value& args)
    {
        std::string missing;
        const std::shared_ptr<const cmakemodel::Model> model = cmakeModel(build_, missing);
        if (model == nullptr)
        {
            return mcp::errorResult(missing);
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
        std::string error;
        const std::shared_ptr<const cmakemodel::Model> model = cmakeModel(build_, error);
        CMakeEditRequest request;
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
        std::string missing;
        const std::shared_ptr<const cmakemodel::Model> model = cmakeModel(build_, missing);
        if (model == nullptr)
        {
            return mcp::errorResult(missing);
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
        if (outcome.applied && editObserver_)
        {
            std::wstring after = outcome.before;
            if (cmakemodel::applyEdits(after, outcome.edits))
            {
                editObserver_(currentPid_, outcome.file.wstring(), outcome.before, after);
            }
        }
        if (outcome.applied)
        {
            const bool open = tabIndexOf(outcome.file.u8string()) != static_cast<std::size_t>(-1);
            b.boolean("openInEditor", open);
            if (open)
            {
                context_->documents->tabs().refreshTitles();
            }
            showStatus("" + name + " " + request.target + " " + request.item);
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
