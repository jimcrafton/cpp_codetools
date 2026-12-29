#pragma once

#include "../IdeContext.h"
#include "DiffView.h"

#include <git/changes.h>
#include <git/client.h>
#include <git/repository.h>

#include <newui/controllers.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    class GitController;

    // The diff tabs, kept up to date with the repository, and what stages parts of files. Base: newui::Controller. Owner: the root
    // view (createOwned).
    class GitDiffController : public newui::Controller
    {
    public:
        static constexpr std::uintmax_t kMaxFileBytes = 32u << 20;

        newui::Delegate<GitDiffController, bool> onSideBySideChosen;   // for the diffs opened from now on

        void bind(IdeContext& context, GitController& git);
        void shutdown();

        // Opens the tab, or shows it again. `relative`: as git names the file.
        void show(const std::string& relative, DiffKind kind);
        // The same for a file in two commits. `title`: what they are to the user.
        void showCompared(const git::ComparedFile& file, const std::string& title);

        // Files, all of them: into the staging area, out of it, or back to what is staged (which asks).
        void stage(const std::vector<std::string>& files);
        void unstage(const std::vector<std::string>& files);
        void discard(const std::vector<std::string>& files);
        // The change at these lines of the file as saved, against the last commit (a margin bar's).
        void stageLines(const std::string& relative, const git::LineChange& change);

        // The two sides of a diff, as bytes. For a worker.
        struct Sides
        {
            std::string before;
            std::string after;
            std::string note;   // why they can't be compared
        };
        // `raw`: the stored bytes, for a patch. `live`: the text in the editor, used instead of the file.
        static Sides readCompared(git::Client& client, const std::string& relative, const DiffPair& pair);
        static Sides readSides(git::Client& client, const std::string& relative, const std::string& oldRelative, DiffKind kind, bool raw,
                               const std::optional<std::string>& live);

    protected:
        void beforeDestruction() override;

    private:
        void addCommands();
        void open(const std::wstring& path, const std::function<void(DiffView&)>& set);
        static void checkText(Sides& sides);
        void hook(DiffView& view);
        void reload(DiffView& view);
        void reloadAll();
        // The view, if its tab is still open.
        bool isOpen(const DiffView* view) const;
        DiffView* active() const;
        void stageShown(DiffView& view);
        // In the file's editor, as one undo step; saved when the file was.
        void revertShown(DiffView& view);
        // The changes `pick` picks from those between the sides, made in the staging area.
        void applyChanges(const std::string& relative, DiffKind kind, std::function<std::vector<git::LineChange>(const std::wstring&, const std::wstring&)> pick);
        std::string oldPathOf(const std::string& relative) const;

        IdeContext* context_ = nullptr;
        GitController* git_ = nullptr;
    };
}
