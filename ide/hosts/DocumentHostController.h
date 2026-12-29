#pragma once

#include "../IdeContext.h"

#include <scripting/idehosts.h>

#include <newui/controllers.h>

namespace CodeToolsVsix
{
    class NativeEditor;
}

namespace codetools
{
    // The open documents for MCP and Python (scripting::DocumentHost), over DocumentsController.
    class DocumentHostController : public newui::Controller, public scripting::DocumentHost
    {
    public:
        void bind(IdeContext& context) { context_ = &context; }

        std::vector<scripting::DocumentInfo> documents() override;
        scripting::DocumentInfo open(const std::string& path, std::size_t line, std::size_t column) override;
        scripting::DocumentLines read(const std::string& path, long long startLine, std::optional<long long> endLine, bool numbered) override;
        scripting::DocumentEditResult edit(const std::string& path, const scripting::DocumentEdit& edit) override;
        scripting::DocumentFormat format(const std::string& path, std::optional<std::pair<std::size_t, std::size_t>> lines) override;
        std::string save(const std::string& path) override;
        void close(const std::string& path, bool discard) override;

    private:
        // The open tab showing `path`, or opens it. Throws HostError.
        CodeToolsVsix::NativeEditor& editorFor(const std::string& path);
        std::size_t openIndex(const std::string& path) const;   // throws HostError when it is not open

        IdeContext* context_ = nullptr;
    };
}
