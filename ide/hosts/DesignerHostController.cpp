#include "DesignerHostController.h"

#include "../DocumentsController.h"
#include "DocumentLookup.h"

#include <DesignerEditor.h>
#include <DesignerView.h>
#include <DocumentEditService.h>
#include <DocumentTabs.h>

#include <mcp/json.h>
#include <mcp/path_arguments.h>
#include <newui/utils.h>

#include <memory>
#include <optional>
#include <utility>
#include <vector>

using namespace CodeToolsVsix;
using scripting::HostError;

namespace codetools
{
    namespace
    {
        const char* wireError(WireStatus status)
        {
            switch (status)
            {
            case WireStatus::Ok: return "";
            case WireStatus::UnknownDelegate: return "the component's class has no such delegate (designer_classes lists them)";
            case WireStatus::HeaderUnreadable: return "the controller's header can't be read";
            case WireStatus::HeaderNotLocal: return "the controller header is not on this computer; it was not touched";
            case WireStatus::ControllerClassMissing: return "the controller's header doesn't define the controller class";
            case WireStatus::HandlerExists: return "the controller already has a handler of that name: pass reuse to connect to it";
            case WireStatus::HandlerNotFound: return "the controller has no handler of that name to reuse";
            case WireStatus::NoDocument: return "the design is not a saved Frame document";
            case WireStatus::NoController: return "the design has no controller: designer_create_controller first";
            case WireStatus::EditFailed: return "the edit to the controller's header could not be applied";
            }
            return "wiring failed";
        }
    }

    std::filesystem::path localHeader(const std::string& document, const std::string& header)
    {
        const paths::CheckedPath checked = controllerHeaderPath(std::filesystem::u8path(document), header);
        if (!checked.isLocal())
        {
            const std::string reason = mcp::pathRefusal(checked.kind());
            throw HostError("the controller header '" + std::filesystem::path(checked.str()).u8string() + "' " +
                            (reason.empty() ? std::string("is not on this computer") : reason) + "; it was not read or changed");
        }
        return std::filesystem::path(checked.str()).lexically_normal();
    }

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

    DesignerEditor& DesignerHostController::designerFor(std::string& path) const
    {
        DocumentTabs& tabs = context_->documents->tabs();
        if (path.empty())
        {
            // The active tab, else the one Designer tab (reading a header activates its tab).
            path = newui::wideToUtf8(tabs.activePath());
            if (dynamic_cast<DesignerEditor*>(tabs.editorAt(tabIndexOf(tabs, path))) == nullptr)
            {
                std::vector<std::string> designs;
                for (std::size_t i = 0; i < tabs.count(); ++i)
                {
                    if (dynamic_cast<DesignerEditor*>(tabs.editorAt(i)) != nullptr)
                    {
                        designs.push_back(newui::wideToUtf8(tabs.pathAt(i)));
                    }
                }
                if (designs.size() > 1)
                {
                    std::string all;
                    for (const std::string& design : designs)
                    {
                        all += (all.empty() ? "" : ", ") + design;
                    }
                    throw HostError("more than one .newui is open: pass path (" + all + ")");
                }
                if (designs.size() == 1)
                {
                    path = designs.front();
                }
            }
            if (path.empty())
            {
                throw HostError("no document is open: open the .newui first");
            }
        }
        const std::size_t index = tabIndexOf(tabs, path);
        if (index == static_cast<std::size_t>(-1))
        {
            throw HostError(path + " is not open: open it first");
        }
        auto* editor = dynamic_cast<DesignerEditor*>(tabs.editorAt(index));
        if (editor == nullptr || editor->designer() == nullptr)
        {
            throw HostError(path + " is not open in the Designer (a .newui file is)");
        }
        return *editor;
    }

    scripting::FileEdit DesignerHostController::before(const std::string& path) const
    {
        DocumentTabs& tabs = context_->documents->tabs();
        scripting::FileEdit edit;
        edit.path = path;
        NativeEditor* editor = tabs.editorAt(tabIndexOf(tabs, path));
        edit.wasDirty = editor != nullptr && editor->isDirty();
        if (editor == nullptr || !editor->documentText(edit.before))
        {
            edit.before = currentText(std::filesystem::u8path(path));
        }
        edit.after = edit.before;
        return edit;
    }

    std::string DesignerHostController::designState(const scripting::DesignQuery& query)
    {
        std::string path = query.path;
        DesignerEditor& editor = designerFor(path);
        DesignerView::ScriptOptions options;
        options.component = query.component;
        options.allProperties = query.allProperties;
        options.maxChars = query.maxChars < kMinStateChars ? kMinStateChars : (query.maxChars > kMaxStateChars ? kMaxStateChars : query.maxChars);
        std::string json;
        std::string error;
        if (!editor.designer()->scriptState(options, json, error))
        {
            throw HostError(error);
        }
        mcp::JsonReply state;
        if (json5::from_string(json, state.doc()) || !state.doc().is_object())
        {
            throw HostError("the Designer's answer did not parse");
        }
        mcp::ResultBuilder b;
        b.str("path", path).boolean("dirty", editor.isDirty());
        for (auto [key, value] : json5::object_view(state.doc()))
        {
            b.value(key, value);
        }
        return mcp::toJsonText(b.finish());
    }

    std::string DesignerHostController::designClasses(const std::string& path, const std::string& className)
    {
        std::string file = path;
        std::string json;
        std::string error;
        if (!designerFor(file).designer()->scriptClasses(className, json, error))
        {
            throw HostError(error);
        }
        return json;
    }

    scripting::DesignEditResult DesignerHostController::editDesign(const std::string& path, const std::string& operations,
                                                                   const std::string& description, const std::string& who)
    {
        scripting::DesignEditResult result;
        result.path = path;
        DesignerEditor& editor = designerFor(result.path);
        if (description.empty())
        {
            throw HostError("description is required (it names the undo step)");
        }
        mcp::JsonReply asked;
        json5::from_string(operations, asked.doc());   // not JSON: null, which scriptEdit refuses
        result.edit = before(result.path);
        const DesignerView::ScriptEditResult done = editor.designer()->scriptEdit(asked.doc(), description, who);
        if (!done.ok)
        {
            throw HostError(done.error);
        }
        result.undo = who + ": " + description;
        result.added = done.added;
        result.edit.before = newui::utf8ToWide(done.before);
        result.edit.after = newui::utf8ToWide(done.after);
        context_->documents->openAt(newui::utf8ToWide(result.path), 1, 1);   // shows the tab
        context_->documents->tabs().refreshTitles();
        return result;
    }

    scripting::DesignWireResult DesignerHostController::wireDesign(const scripting::DesignWiring& wiring)
    {
        scripting::DesignWireResult result;
        result.path = wiring.path;
        DesignerEditor& editor = designerFor(result.path);
        DesignerView& designer = *editor.designer();
        if (wiring.component.empty() || wiring.delegate.empty())
        {
            throw HostError("component and delegate are required");
        }
        std::string error;
        newui::Component* component = designer.scriptComponent(wiring.component, error);
        if (component == nullptr)
        {
            throw HostError(error);
        }
        const std::optional<ControllerRef> controller = designer.controllerRef();
        if (!controller)
        {
            throw HostError(wireError(WireStatus::NoController));
        }
        const std::filesystem::path header = localHeader(result.path, controller->header);
        result.header = before(header.u8string());
        result.design = before(result.path);

        // The editor and disk routes answer before wireDelegate returns.
        auto answer = std::make_shared<std::optional<WireResult>>();
        designer.wireDelegate(*component, wiring.delegate, wiring.handler,
                              [answer](WireResult wired) { *answer = std::move(wired); }, wiring.reuse);
        if (!answer->has_value())
        {
            throw HostError("the controller's header is being edited elsewhere; try again");
        }
        const WireResult& wired = **answer;
        if (wired.status != WireStatus::Ok)
        {
            throw HostError(std::string(wireError(wired.status)) + " (" + wiring.component + "." + wiring.delegate + ")");
        }
        result.handler = wired.handlerName;
        result.descriptor = wired.descriptor;
        result.header.after = currentText(header);
        editor.documentText(result.design.after);
        context_->documents->tabs().refreshTitles();
        return result;
    }

    scripting::DesignControllerResult DesignerHostController::createDesignController(const std::string& path, const std::string& className,
                                                                                     const std::string& header)
    {
        scripting::DesignControllerResult result;
        result.path = path;
        DesignerEditor& editor = designerFor(result.path);
        const std::string name = header.empty() && !className.empty() ? className + ".h" : header;
        const std::filesystem::path file = localHeader(result.path, name);
        result.header = before(file.u8string());
        result.design = before(result.path);
        switch (editor.designer()->createController(className, name))
        {
        case CreateControllerStatus::Created:
            result.created = true;
            break;
        case CreateControllerStatus::Adopted:
            break;
        case CreateControllerStatus::ExistsWithout:
            throw HostError(file.u8string() + " exists and doesn't define " + className + "; it was not touched");
        case CreateControllerStatus::WriteFailed:
            throw HostError("could not write " + file.u8string());
        case CreateControllerStatus::InvalidName:
            throw HostError("className must be a C++ identifier and header a file name");
        case CreateControllerStatus::NoDocument:
            throw HostError("the design must be a saved Frame document");
        case CreateControllerStatus::NotLocal:
            throw HostError("the controller header is not on this computer; it was not touched");
        }
        if (result.created)
        {
            result.header.created = true;
            result.header.after = currentText(file);
        }
        editor.documentText(result.design.after);
        if (const std::optional<ControllerRef> controller = editor.designer()->controllerRef())
        {
            result.component = controller->name;
        }
        context_->documents->tabs().refreshTitles();
        return result;
    }

    scripting::DesignFiles DesignerHostController::designFiles(const std::string& path, const std::string& header)
    {
        scripting::DesignFiles files;
        files.design = path;
        const std::optional<ControllerRef> controller = designerFor(files.design).designer()->controllerRef();
        if (!header.empty() || controller)
        {
            try
            {
                files.header = localHeader(files.design, header.empty() ? controller->header : header).u8string();
            }
            catch (const HostError&)
            {
                // Not local: the edit refuses it.
            }
        }
        return files;
    }
}
