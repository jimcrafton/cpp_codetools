// designer_* tools (docs/ide-claude-panel-plan.md, C-6): the .newui open in a Designer tab, read as plain data and
// changed through the Designer's own undoable steps (hosts/DesignerHostController.cpp).

#include "McpController.h"

#include "ExplorerController.h"
#include "McpArgs.h"
#include "hosts/FileChanges.h"
#include "hosts/DesignerHostController.h"

#include <WorkspaceInfo.h>

#include <newui/utils.h>

#include <filesystem>
#include <functional>
#include <memory>

using namespace CodeToolsVsix;

namespace codetools
{
    namespace
    {
        std::vector<std::string> linesOf(const std::string& text)
        {
            std::vector<std::string> lines;
            std::size_t start = 0;
            while (start < text.size())
            {
                std::size_t end = text.find('\n', start);
                if (end == std::string::npos)
                {
                    end = text.size();
                }
                std::string line = text.substr(start, end - start);
                if (!line.empty() && line.back() == '\r')
                {
                    line.pop_back();
                }
                lines.push_back(std::move(line));
                start = end + 1;
            }
            return lines;
        }

        // The lines that the edit changed (one range), as "changes": {startLine, removed[], added[]}.
        void addChanges(mcp::ResultBuilder& b, const char* key, const scripting::FileEdit& edit)
        {
            const std::vector<std::string> a = linesOf(newui::wideToUtf8(edit.before));
            const std::vector<std::string> z = linesOf(newui::wideToUtf8(edit.after));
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
            b.beginObject(key).num("startLine", static_cast<double>(head + 1)).num("lineCount", static_cast<double>(z.size()));
            std::size_t shown = 0;
            b.beginArray("removed");
            for (std::size_t i = head; i < a.size() - tail && shown < McpController::kMaxDesignerChangedLines; ++i, ++shown)
            {
                b.str("", a[i]);
            }
            b.end().beginArray("added");
            for (std::size_t i = head; i < z.size() - tail && shown < McpController::kMaxDesignerChangedLines; ++i, ++shown)
            {
                b.str("", z[i]);
            }
            b.end();
            const std::size_t changed = (a.size() - tail - head) + (z.size() - tail - head);
            if (changed > shown)
            {
                b.num("linesNotShown", static_cast<double>(changed - shown));
            }
            b.end();
        }

    }

    std::string McpController::designerFileToChange(const std::string& name, const json5::value& args)
    {
        const std::string asked = name == "designer_create_controller" ? argString(args, "header") : std::string();
        try
        {
            const scripting::DesignFiles files = context_->hosts.designer->designFiles(argString(args, "path"), asked);
            const bool header = !files.header.empty() && (name == "designer_wire" || !asked.empty()) && !fileApproved(files.header);
            return header ? files.header : files.design;
        }
        catch (const scripting::HostError&)
        {
            return std::string();   // the tool reports why
        }
    }

    namespace
    {
        // designer_state's controllerApi: each base class with its methods, protected ones marked.
        void addControllerApi(mcp::ResultBuilder& b, const std::vector<cpptools::ClassApi>& classes, const char* source)
        {
            b.beginObject("controllerApi").str("source", source).beginArray("classes");
            for (const cpptools::ClassApi& c : classes)
            {
                b.beginObject().str("class", c.name).beginArray("methods");
                for (const cpptools::ApiMethod& method : c.methods)
                {
                    b.str("", (method.access == cpptools::Access::Protected ? "protected: " : "") + method.signature);
                }
                b.end();
                if (c.cut)
                {
                    b.str("cut", "more methods than shown");
                }
                b.end();
            }
            b.end().end();
        }

        void addControllerApiNote(mcp::ResultBuilder& b, const std::string& note)
        {
            b.beginObject("controllerApi").str("note", note).end();
        }
    }

    mcp::JsonReply McpController::withControllerApi(mcp::JsonReply state)
    {
        const json5::value controller = mcp::jget(state.doc(), "controller");
        if (!mcp::jget(state.doc(), "ok").get_bool(false) || !controller.is_object())
        {
            return state;
        }
        struct Inputs
        {
            std::string className;
            std::string header;     // local, checked; empty: not
            std::string headerText;
            std::string note;       // why there is no API
            bool fromIndex = false;
            std::vector<cpptools::ClassApi> classes;
        };
        auto in = std::make_shared<Inputs>();
        in->className = mcp::jget(controller, "className").get_c_str("");
        const std::string document = mcp::jget(state.doc(), "path").get_c_str("");
        const std::string headerName = mcp::jget(controller, "header").get_c_str("");
        try
        {
            in->header = localHeader(document, headerName).u8string();
        }
        catch (const scripting::HostError& e)
        {
            in->note = e.what();
        }
        // The index and the header's text (an open editor's, unsaved) live on the UI thread; both are quick.
        if (in->note.empty() && !waitOnUi([this, in]() {
                const cpptools::ProjectIndex* index = explorer_.index();
                in->fromIndex = index != nullptr && cpptools::baseClassApi(*index, in->className, in->classes);
                if (!in->fromIndex)
                {
                    in->headerText = newui::wideToUtf8(currentText(std::filesystem::u8path(in->header)));
                }
            }))
        {
            in->note = "the IDE did not answer in time";
        }
        mcp::ResultBuilder b;
        for (auto [key, value] : json5::object_view(state.doc()))
        {
            if (std::string_view(key) != "ok")
            {
                b.value(key, value);
            }
        }
        if (!in->note.empty())
        {
            addControllerApiNote(b, in->note);
        }
        else if (in->fromIndex)
        {
            addControllerApi(b, in->classes, "index");
        }
        else
        {
            const std::vector<std::string> flags = WorkspaceInfo::instance().compileFlagsFor(in->header).args;
            std::string key = in->header + '\n' + std::to_string(std::hash<std::string>{}(in->headerText));
            for (const std::string& flag : flags)
            {
                key += '\n' + flag;
            }
            std::vector<cpptools::ClassApi> classes;
            bool cached = false;
            {
                std::lock_guard<std::mutex> lock(controllerApiMutex_);
                const auto found = controllerApis_.find(key);
                if (found != controllerApis_.end())
                {
                    classes = found->second;
                    cached = true;
                }
            }
            if (!cached)
            {
                classes = cpptools::baseClassApi(in->header, in->headerText, in->className, flags);   // seconds: this thread
                std::lock_guard<std::mutex> lock(controllerApiMutex_);
                if (controllerApis_.size() >= kMaxControllerApis)
                {
                    controllerApis_.clear();
                }
                controllerApis_[key] = classes;
            }
            if (classes.empty())
            {
                addControllerApiNote(b, "the base classes of " + in->className + " could not be resolved: its header's "
                                        "#includes do not resolve with this folder's compile flags");
            }
            else
            {
                addControllerApi(b, classes, "parsed");
            }
        }
        return b.finish();
    }

    mcp::JsonReply McpController::designerState(const json5::value& args)
    {
        scripting::DesignQuery query;
        query.path = argString(args, "path");
        query.component = argString(args, "component");
        query.allProperties = argString(args, "properties") == "all";
        const long long maxChars = argInt(args, "maxChars", static_cast<long long>(query.maxChars));
        query.maxChars = maxChars > 0 ? static_cast<std::size_t>(maxChars) : 0;
        mcp::JsonReply reply;
        json5::from_string(context_->hosts.designer->designState(query), reply.doc());
        return reply;
    }

    mcp::JsonReply McpController::designerClasses(const json5::value& args)
    {
        mcp::JsonReply classes;
        json5::from_string(context_->hosts.designer->designClasses(argString(args, "path"), argString(args, "class")), classes.doc());
        mcp::ResultBuilder b;
        for (auto [key, value] : json5::object_view(classes.doc()))
        {
            b.value(key, value);
        }
        return b.finish();
    }

    void McpController::noteMcpEdit(const scripting::FileEdit& edit)
    {
        if (edit.created || edit.after != edit.before)
        {
            noteMcpEdit(changeOf(edit), !edit.wasDirty || editedOnlyByMcp(edit.path, edit.before));
        }
    }

    mcp::JsonReply McpController::designerEdit(const json5::value& args)
    {
        const scripting::DesignEditResult done = context_->hosts.designer->editDesign(
            argString(args, "path"), exactJson(mcp::jget(args, "operations")), argString(args, "description"), "Claude");
        noteMcpEdit(done.edit);
        showStatus(done.undo);
        mcp::ResultBuilder b;
        b.str("path", done.path).str("undo", done.undo);
        b.beginArray("added");
        for (const std::string& name : done.added)
        {
            b.str("", name);
        }
        b.end();
        addChanges(b, "changes", done.edit);
        return b.finish();
    }

    mcp::JsonReply McpController::designerWire(const json5::value& args)
    {
        scripting::DesignWiring wiring;
        wiring.path = argString(args, "path");
        wiring.component = argString(args, "component");
        wiring.delegate = argString(args, "delegate");
        wiring.handler = argString(args, "handler");
        wiring.reuse = argBool(args, "reuse", false);
        const scripting::DesignWireResult done = context_->hosts.designer->wireDesign(wiring);
        noteMcpEdit(done.header);
        noteMcpEdit(done.design);
        const std::string wired = wiring.component + "." + wiring.delegate;
        showStatus("Claude: wired " + wired + " to " + done.handler);
        mcp::ResultBuilder b;
        b.str("path", done.path).str("wired", wired).str("handler", done.handler);
        b.str("descriptor", done.descriptor).str("header", done.header.path);
        addChanges(b, "headerChanges", done.header);
        return b.finish();
    }

    mcp::JsonReply McpController::designerCreateController(const json5::value& args)
    {
        const std::string className = argString(args, "className");
        const scripting::DesignControllerResult done =
            context_->hosts.designer->createDesignController(argString(args, "path"), className, argString(args, "header"));
        noteMcpEdit(done.header);
        noteMcpEdit(done.design);
        showStatus("Claude: controller " + className);
        mcp::ResultBuilder b;
        b.str("path", done.path).str("className", className).str("header", done.header.path);
        if (!done.component.empty())
        {
            b.str("component", done.component);
        }
        b.boolean("created", done.created);
        return b.finish();
    }
}
