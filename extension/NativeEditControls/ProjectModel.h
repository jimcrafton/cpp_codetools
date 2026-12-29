#pragma once

// The project as the explorer's Products view shows it, in no build system's terms (docs/ide-plan.md, "Add Target"): headings,
// targets, and each target's lists. A build system is a subclass that fills it in and, in the IDE, plans what the view's "+"
// adds. The view knows only this.

#include <cmakemodel/editor.h>
#include <cmakemodel/model.h>
#include <cmakemodel/newtarget.h>

#include <newui/models.h>

#include <cstddef>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // Something in a target's list, or a line about it.
    struct ProjectItem
    {
        enum class Kind { File, Link, Note };

        Kind kind = Kind::Note;
        std::string text;
        std::string detail;
        std::string path;       // what a double-click opens; "" for nothing
        std::size_t line = 0;   // 1-based; 0: just the file
    };

    // A target's sources, links or modules.
    struct ProjectList
    {
        std::string id;
        std::string title;
        bool canAdd = false;
        std::vector<ProjectItem> items;
    };

    // What a product is to someone who wants to start it.
    enum class ProductRole { Other, Program, Library };

    struct ProjectTarget
    {
        std::string name;
        std::string detail;     // "static library"
        std::string iconHint;   // ExplorerNode::iconHint
        ProductRole role = ProductRole::Other;
        std::string path;       // where it is declared
        std::size_t line = 0;
        std::vector<ProjectList> lists;
        std::vector<ProjectItem> runtime;   // what it builds, and what that needs to run
    };

    struct ProjectHeading
    {
        std::string id;
        std::string title;
        bool canAdd = false;
        std::vector<ProjectTarget> targets;
    };

    struct ProjectDescription
    {
        std::vector<ProjectHeading> headings;
    };

    // A project CMake described: Applications, Libraries, Tests and Tools, the project's own targets only.
    // `canAdd`: with "+" on what planNewTarget and the CMake editor can add to.
    ProjectDescription describeCMakeProject(const cmakemodel::Model& model, bool canAdd = false);

    // Where a "+" adds: a heading (a new target, of one of its kinds), or a target's list.
    struct ProjectAdd
    {
        std::string heading;
        std::string kind;     // a ProjectKind's id
        std::string target;   // with `list`, instead of a heading
        std::string list;
        // For a new target that is more than its kind and name (scripting::NewTargetSpec says what they mean).
        std::filesystem::path folder;       // absolute; "": the model's choice
        std::vector<std::string> sources;
        std::vector<std::string> links;

        bool operator==(const ProjectAdd& o) const { return heading == o.heading && target == o.target && list == o.list; }
    };

    // A kind of target a heading's "+" makes.
    struct ProjectKind
    {
        std::string id;
        std::string label;           // in the menu, when there are several
        std::string suggestedName;
    };

    // An addition as planned; nothing is written yet.
    struct ProjectAddPlan : cmakemodel::ProjectPlan
    {
        std::string row;        // the new row's text
        std::string question;   // to ask first ("" for nothing)
    };

    // What was just added, shown until the build system's own description has it.
    struct ProjectPending
    {
        ProjectAdd where;
        std::string row;
        std::string note;   // "configuring..."
    };

    // Base: newui::Model. Owner: the explorer's view (its own one), or the controller that made a build system's.
    class ProjectModel : public newui::Model
    {
    public:
        // Null until the project has been read.
        const std::shared_ptr<const ProjectDescription>& description() const { return description_; }
        // Fires onChanged. What is pending goes when the description has it, or its run is over.
        void setDescription(std::shared_ptr<const ProjectDescription> description);
        void clear() override;

        const std::optional<ProjectPending>& pending() const { return pending_; }
        void setPending(ProjectPending pending);
        void clearPending();
        // The configure that should bring the pending row is done: the next description is the answer, with it or without.
        void pendingRunDone() { pendingRunDone_ = true; }

        // Why there is nothing to show; "" when the explorer knows better.
        virtual std::string message() const { return {}; }
        // The explorer read CMake's description of the folder.
        virtual void cmakeRead(const std::shared_ptr<const cmakemodel::Model>& cmake);
        // Files of the project changed on disk.
        virtual void filesChanged() {}

        // For the "+". The base plans nothing.
        virtual std::vector<ProjectKind> kinds(const std::string& /*heading*/) const { return {}; }
        // What a list's name field offers for the text typed so far.
        virtual std::vector<std::string> suggestions(const ProjectAdd& /*where*/, const std::string& /*typed*/) const { return {}; }
        virtual ProjectAddPlan plan(const ProjectAdd& where, const std::string& name, const cmakemodel::ReadText& read) const;
        // An addition shows only once the build system has configured again.
        virtual bool configures() const { return false; }

    private:
        bool describes(const ProjectPending& pending) const;

        std::shared_ptr<const ProjectDescription> description_;
        std::optional<ProjectPending> pending_;
        bool pendingRunDone_ = false;
    };
}
