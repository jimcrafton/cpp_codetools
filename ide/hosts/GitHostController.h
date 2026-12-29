#pragma once

#include "../IdeContext.h"

#include <git/client.h>
#include <scripting/idehosts.h>

#include <newui/controllers.h>

#include <cstddef>
#include <map>
#include <memory>
#include <string>

namespace codetools
{
    class ExplorerController;
    class GitController;

    // git for MCP and Python: what changed, a diff, the log, who wrote a line, and a commit. Files in the open folder only, which
    // may be a part of the repository. Base: newui::Controller. Owner: the root view (createOwned).
    class GitHostController : public newui::Controller, public scripting::GitHost
    {
    public:
        static constexpr std::size_t kMaxAnswers = 20;     // kept until asked for
        static constexpr std::size_t kMaxEntries = 500;    // files in a status
        static constexpr std::size_t kMaxLog = 200;

        GitHostController(GitController& git, ExplorerController& explorer) : git_(git), explorer_(explorer) {}
        void bind(IdeContext& context) { context_ = &context; }

        unsigned long long startGit(const scripting::GitQuery& query) override;
        bool gitReady(unsigned long long id) override;
        std::string gitAnswer(unsigned long long id) override;
        scripting::GitCommitPlan commitPlan(const std::string& message, bool all) override;

    protected:
        void beforeDestruction() override;

    private:
        // The path as git names it; throws HostError for one that isn't in the open folder and the repository.
        std::string relativePath(const std::string& path) const;
        // The open folder as git names it; "" when it is the whole work tree.
        std::string folderPath() const;
        void needRepository() const;
        void answer(unsigned long long id, const std::string& text);
        void startCommit(unsigned long long id, const scripting::GitQuery& query);

        IdeContext* context_ = nullptr;
        GitController& git_;
        ExplorerController& explorer_;
        struct Question
        {
            std::string answer;                    // "": not there yet
            std::shared_ptr<git::Client> client;   // whom it was asked: no answer comes once the folder is another
        };
        std::map<unsigned long long, Question> questions_;
        unsigned long long lastId_ = 0;
    };
}
