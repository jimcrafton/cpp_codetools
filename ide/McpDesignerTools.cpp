// designer_* tools (docs/ide-claude-panel-plan.md, C-6): the .newui open in a Designer tab, read as plain data and
// changed through the Designer's own undoable steps (DesignerScript.cpp).

#include "McpController.h"

#include "DocumentsController.h"
#include "McpArgs.h"

#include <DesignerEditor.h>
#include <DesignerView.h>
#include <DocumentEditService.h>
#include <DocumentTabs.h>

#include <newui/utils.h>

#include <filesystem>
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

        // The lines that differ between before and after (one range), as "changes": {startLine, removed[], added[]}.
        void addChanges(mcp::ResultBuilder& b, const char* key, const std::string& before, const std::string& after)
        {
            const std::vector<std::string> a = linesOf(before);
            const std::vector<std::string> z = linesOf(after);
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

        // A file's text as the IDE holds it (an open editor's, else the disk's); empty when it can't be read.
        std::wstring currentText(const std::filesystem::path& path)
        {
            auto text = std::make_shared<std::wstring>();
            documentEditService().getText(path, [text](EditStatus status, DocumentSnapshot snapshot) {
                if (status == EditStatus::Ok)
                {
                    *text = std::move(snapshot.text);
                }
            });
            return *text;
        }

        std::filesystem::path besideDocument(const std::string& document, const std::string& relative)
        {
            return (std::filesystem::u8path(document).parent_path() / std::filesystem::u8path(relative)).lexically_normal();
        }

        // The JSON text a script function made, copied into the result.
        bool copyJson(mcp::ResultBuilder& b, const std::string& json, std::string& error)
        {
            mcp::JsonReply parsed;
            if (json5::from_string(json, parsed.doc()) || !parsed.doc().is_object())
            {
                error = "the Designer's answer did not parse";
                return false;
            }
            for (auto [key, value] : json5::object_view(parsed.doc()))
            {
                b.value(key, value);
            }
            return true;
        }

        const char* wireError(WireStatus status)
        {
            switch (status)
            {
            case WireStatus::Ok: return "";
            case WireStatus::UnknownDelegate: return "the component's class has no such delegate (designer_classes lists them)";
            case WireStatus::HeaderUnreadable: return "the controller's header can't be read";
            case WireStatus::ControllerClassMissing: return "the controller's header doesn't define the controller class";
            case WireStatus::HandlerExists: return "the controller already has a handler of that name: pass reuse: true to connect to it";
            case WireStatus::HandlerNotFound: return "the controller has no handler of that name to reuse";
            case WireStatus::NoDocument: return "the design is not a saved Frame document";
            case WireStatus::NoController: return "the design has no controller: designer_create_controller first";
            case WireStatus::EditFailed: return "the edit to the controller's header could not be applied";
            }
            return "wiring failed";
        }
    }

    DesignerEditor* McpController::designerFor(const json5::value& args, std::string& path, std::string& error)
    {
        DocumentTabs& tabs = context_->documents->tabs();
        path = argString(args, "path");
        if (path.empty())
        {
            // The active tab, else the one Designer tab (reading a header activates its tab).
            path = newui::wideToUtf8(tabs.activePath());
            if (dynamic_cast<DesignerEditor*>(tabs.editorAt(tabIndexOf(path))) == nullptr)
            {
                std::vector<std::string> designs;
                for (std::size_t i = 0; i < tabs.count(); ++i)
                {
                    if (dynamic_cast<DesignerEditor*>(tabs.editorAt(i)) != nullptr)
                    {
                        designs.push_back(newui::wideToUtf8(tabs.pathAt(i)));
                    }
                }
                if (designs.size() == 1)
                {
                    path = designs.front();
                }
                else if (designs.size() > 1)
                {
                    error = "more than one .newui is open: pass path (";
                    for (std::size_t i = 0; i < designs.size(); ++i)
                    {
                        error += (i == 0 ? "" : ", ") + designs[i];
                    }
                    error += ")";
                    return nullptr;
                }
            }
        }
        const std::size_t index = path.empty() ? static_cast<std::size_t>(-1) : tabIndexOf(path);
        if (index == static_cast<std::size_t>(-1))
        {
            error = path.empty() ? std::string("no document is open: open the .newui with open_document")
                                 : path + " is not open: open it with open_document";
            return nullptr;
        }
        auto* editor = dynamic_cast<DesignerEditor*>(tabs.editorAt(index));
        if (editor == nullptr || editor->designer() == nullptr)
        {
            error = path + " is not open in the Designer (a .newui file is)";
            return nullptr;
        }
        return editor;
    }

    std::string McpController::designerFileToChange(const std::string& name, const json5::value& args)
    {
        std::string path;
        std::string error;
        DesignerEditor* editor = designerFor(args, path, error);
        if (editor == nullptr)
        {
            return std::string();   // the tool reports why
        }
        std::string header;
        if (name == "designer_wire")
        {
            if (const ControllerRef* controller = editor->designer()->controllerRef())
            {
                header = besideDocument(path, controller->header).u8string();
            }
        }
        else if (name == "designer_create_controller" && !argString(args, "header").empty())
        {
            header = besideDocument(path, argString(args, "header")).u8string();
        }
        return !header.empty() && !fileApproved(header) ? header : path;
    }

    mcp::JsonReply McpController::designerState(const json5::value& args)
    {
        std::string path;
        std::string error;
        DesignerEditor* editor = designerFor(args, path, error);
        if (editor == nullptr)
        {
            return mcp::errorResult(error);
        }
        DesignerView::ScriptOptions options;
        options.component = argString(args, "component");
        options.allProperties = argString(args, "properties") == "all";
        const long long maxChars = argInt(args, "maxChars", static_cast<long long>(options.maxChars));
        options.maxChars = static_cast<std::size_t>(maxChars < 2000 ? 2000 : (maxChars > 400000 ? 400000 : maxChars));
        std::string json;
        if (!editor->designer()->scriptState(options, json, error))
        {
            return mcp::errorResult(error);
        }
        mcp::ResultBuilder b;
        b.str("path", path).boolean("dirty", editor->isDirty());
        if (!copyJson(b, json, error))
        {
            return mcp::errorResult(error);
        }
        return b.finish();
    }

    mcp::JsonReply McpController::designerClasses(const json5::value& args)
    {
        std::string path;
        std::string error;
        DesignerEditor* editor = designerFor(args, path, error);
        if (editor == nullptr)
        {
            return mcp::errorResult(error);
        }
        std::string json;
        if (!editor->designer()->scriptClasses(argString(args, "class"), json, error))
        {
            return mcp::errorResult(error);
        }
        mcp::ResultBuilder b;
        if (!copyJson(b, json, error))
        {
            return mcp::errorResult(error);
        }
        return b.finish();
    }

    mcp::JsonReply McpController::designerEdit(const json5::value& args)
    {
        std::string path;
        std::string error;
        DesignerEditor* editor = designerFor(args, path, error);
        if (editor == nullptr)
        {
            return mcp::errorResult(error);
        }
        const std::string description = argString(args, "description");
        if (description.empty())
        {
            return mcp::errorResult("description is required (it names the undo step)");
        }
        std::wstring textBefore;
        editor->documentText(textBefore);
        const bool onlyMcpBefore = !editor->isDirty() || editedOnlyByMcp(path, textBefore);
        const DesignerView::ScriptEditResult result = editor->designer()->scriptEdit(mcp::jget(args, "operations"), description);
        if (!result.ok)
        {
            return mcp::errorResult(result.error);
        }
        noteMcpEdit(path, newui::utf8ToWide(result.before), newui::utf8ToWide(result.after), onlyMcpBefore);
        context_->documents->openAt(newui::utf8ToWide(path), 1, 1);   // shows the tab
        context_->documents->tabs().refreshTitles();
        showStatus("Claude: " + description);
        mcp::ResultBuilder b;
        b.str("path", path).str("undo", "Claude: " + description);
        b.beginArray("added");
        for (const std::string& name : result.added)
        {
            b.str("", name);
        }
        b.end();
        addChanges(b, "changes", result.before, result.after);
        return b.finish();
    }

    mcp::JsonReply McpController::designerWire(const json5::value& args)
    {
        std::string path;
        std::string error;
        DesignerEditor* editor = designerFor(args, path, error);
        if (editor == nullptr)
        {
            return mcp::errorResult(error);
        }
        DesignerView& designer = *editor->designer();
        const std::string address = argString(args, "component");
        const std::string delegate = argString(args, "delegate");
        if (address.empty() || delegate.empty())
        {
            return mcp::errorResult("component and delegate are required");
        }
        newui::Component* component = designer.scriptComponent(address, error);
        if (component == nullptr)
        {
            return mcp::errorResult(error);
        }
        const ControllerRef* controller = designer.controllerRef();
        if (controller == nullptr)
        {
            return mcp::errorResult(wireError(WireStatus::NoController));
        }
        const std::filesystem::path header = besideDocument(path, controller->header);
        const std::wstring headerBefore = currentText(header);
        std::wstring documentBefore;
        editor->documentText(documentBefore);
        const bool onlyMcpBefore = !editor->isDirty() || editedOnlyByMcp(path, documentBefore);

        // The editor and disk routes answer before wireDelegate returns.
        auto answer = std::make_shared<std::optional<WireResult>>();
        designer.wireDelegate(*component, delegate, argString(args, "handler"),
                              [answer](WireResult wired) { *answer = std::move(wired); }, argBool(args, "reuse", false));
        if (!answer->has_value())
        {
            return mcp::errorResult("the controller's header is being edited elsewhere; try again");
        }
        const WireResult& wired = **answer;
        if (wired.status != WireStatus::Ok)
        {
            return mcp::errorResult(std::string(wireError(wired.status)) + " (" + address + "." + delegate + ")");
        }
        const std::wstring headerAfter = currentText(header);
        std::wstring documentAfter;
        editor->documentText(documentAfter);
        if (headerAfter != headerBefore)
        {
            noteMcpEdit(header.u8string(), headerBefore, headerAfter, true);
        }
        if (documentAfter != documentBefore)
        {
            noteMcpEdit(path, documentBefore, documentAfter, onlyMcpBefore);
        }
        showStatus("Claude: wired " + address + "." + delegate + " to " + wired.handlerName);
        mcp::ResultBuilder b;
        b.str("path", path).str("wired", address + "." + delegate).str("handler", wired.handlerName);
        b.str("descriptor", wired.descriptor).str("header", header.u8string());
        addChanges(b, "headerChanges", newui::wideToUtf8(headerBefore), newui::wideToUtf8(headerAfter));
        return b.finish();
    }

    mcp::JsonReply McpController::designerCreateController(const json5::value& args)
    {
        std::string path;
        std::string error;
        DesignerEditor* editor = designerFor(args, path, error);
        if (editor == nullptr)
        {
            return mcp::errorResult(error);
        }
        const std::string className = argString(args, "className");
        std::string headerName = argString(args, "header");
        if (headerName.empty() && !className.empty())
        {
            headerName = className + ".h";
        }
        const std::filesystem::path header = besideDocument(path, headerName);
        const std::wstring headerBefore = currentText(header);
        std::wstring documentBefore;
        editor->documentText(documentBefore);
        const bool onlyMcpBefore = !editor->isDirty() || editedOnlyByMcp(path, documentBefore);
        const CreateControllerStatus status = editor->designer()->createController(className, headerName);
        switch (status)
        {
        case CreateControllerStatus::Created:
        case CreateControllerStatus::Adopted:
            break;
        case CreateControllerStatus::ExistsWithout:
            return mcp::errorResult(header.u8string() + " exists and doesn't define " + className + "; it was not touched");
        case CreateControllerStatus::WriteFailed:
            return mcp::errorResult("could not write " + header.u8string());
        case CreateControllerStatus::InvalidName:
            return mcp::errorResult("className must be a C++ identifier and header a file name");
        case CreateControllerStatus::NoDocument:
            return mcp::errorResult("the design must be a saved Frame document");
        }
        std::wstring documentAfter;
        editor->documentText(documentAfter);
        if (status == CreateControllerStatus::Created)
        {
            noteMcpEdit(header.u8string(), headerBefore, currentText(header), true);
        }
        if (documentAfter != documentBefore)
        {
            noteMcpEdit(path, documentBefore, documentAfter, onlyMcpBefore);
        }
        showStatus("Claude: controller " + className);
        mcp::ResultBuilder b;
        b.str("path", path).str("className", className).str("header", header.u8string());
        b.boolean("created", status == CreateControllerStatus::Created);
        return b.finish();
    }
}
