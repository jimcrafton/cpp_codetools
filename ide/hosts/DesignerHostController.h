#pragma once

#include "../IdeContext.h"

#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <filesystem>
#include <string>

namespace CodeToolsVsix
{
    class DesignerEditor;
}

namespace codetools
{
    // The controller header beside the design `document`. One that is not on this computer throws HostError and is never touched.
    // Any thread.
    std::filesystem::path localHeader(const std::string& document, const std::string& header);
    // A file's text as the IDE holds it (an open editor's, else the disk's); empty when it can't be read.
    std::wstring currentText(const std::filesystem::path& path);

    // The design in a Designer tab for MCP and Python, over the Designer's own script functions (DesignerScript.cpp).
    class DesignerHostController : public newui::Controller, public scripting::DesignerHost
    {
    public:
        static constexpr std::size_t kMinStateChars = 2000;
        static constexpr std::size_t kMaxStateChars = 400000;

        void bind(IdeContext& context) { context_ = &context; }

        std::string designState(const scripting::DesignQuery& query) override;
        std::string designClasses(const std::string& path, const std::string& className) override;
        scripting::DesignEditResult editDesign(const std::string& path, const std::string& operations, const std::string& description,
                                               const std::string& who) override;
        scripting::DesignWireResult wireDesign(const scripting::DesignWiring& wiring) override;
        scripting::DesignControllerResult createDesignController(const std::string& path, const std::string& className,
                                                                 const std::string& header) override;
        scripting::DesignFiles designFiles(const std::string& path, const std::string& header) override;

    private:
        // The Designer tab of `path`, which gets the file when it was empty. Throws HostError when there is none.
        CodeToolsVsix::DesignerEditor& designerFor(std::string& path) const;
        // The file as it is before an edit.
        scripting::FileEdit before(const std::string& path) const;

        IdeContext* context_ = nullptr;
    };
}
