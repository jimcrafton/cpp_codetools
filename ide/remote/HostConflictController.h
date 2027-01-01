#pragma once

#include "../IdeContext.h"
#include "../git/MergeView.h"

#include <newui/controllers.h>
#include <newui/delegate.h>

#include <map>
#include <memory>
#include <string>
#include <thread>

namespace codetools
{
    class HostFolderController;

    // A file of a host's folder that was changed on both sides: opens it in the merge editor, writes the result through the file's own editor and has it
    // sent. One that can't be merged by line is a question. Base: newui::Controller. Owner: the root view (createOwned).
    class HostConflictController : public newui::Controller
    {
    public:
        void bind(IdeContext& context, HostFolderController& folders);
        void shutdown();

        newui::Delegate<HostConflictController, bool> onLayoutChosen;   // the result in the middle

    protected:
        void beforeDestruction() override;

    private:
        std::wstring tabPath(const std::string& relative) const;
        MergeView* viewOf(const std::string& relative) const;
        void openNext();
        void open(const std::string& relative);
        void show(const std::string& relative, const std::string& sum, const std::shared_ptr<MergeData>& data);
        void ask(const std::string& relative, const std::string& why);
        bool save(MergeView& view);
        void say(const std::string& text);

        IdeContext* context_ = nullptr;
        HostFolderController* folders_ = nullptr;
        std::map<std::string, std::string> shown_;   // file -> the sum of the host's version in its tab
        std::string reading_;                        // the file the worker reads the versions of
        std::thread worker_;
    };
}
