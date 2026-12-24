#pragma once

// Plans what adds a target to a CMake project, or a library to a target's links (docs/ide-plan.md, "Add Target"): the new
// files and the edits to existing CMake files. Nothing is written here; what can't be done safely is refused with a
// reason. Std library + lex only.

#include <cmakemodel/editor.h>
#include <cmakemodel/model.h>

#include <filesystem>
#include <string>
#include <vector>

namespace cmakemodel
{
    enum class NewTargetKind { Executable, StaticLibrary, SharedLibrary, GoogleTest };

    struct NewFile
    {
        std::filesystem::path path;
        std::string text;   // UTF-8
    };

    struct NewTarget
    {
        NewTargetKind kind = NewTargetKind::Executable;
        std::string name;
        std::filesystem::path folder;   // absolute, and not there yet: it gets the CMakeLists.txt and the starter files
        // Instead of the starter files: absolute, in the project. One that isn't there is made, with this text or, when it is
        // named as a starter file, with that one's.
        std::vector<NewFile> sources;
        std::vector<std::string> links;   // PRIVATE, as planNewLink's items
    };

    struct FileEdits
    {
        std::filesystem::path path;
        std::vector<TextEdit> edits;
    };

    struct ProjectPlan
    {
        std::string refused;              // why it can't be done; "" when it can. UTF-8
        std::vector<NewFile> files;       // written to folders made as needed
        std::vector<FileEdits> edits;
        std::filesystem::path open;       // the file to show after
    };

    // Not the project's own: a dependency under 3rdparty/ or fetched into the build folder, or something a package defined.
    bool isExternal(const Model& model, const Target& target);

    // The project has GoogleTest (its own target, or one a test of it links). Without it, planNewTarget's test downloads it.
    bool hasGoogleTest(const Model& model);

    // Where a new target of a kind goes: a folder named after it, beside the project's others of that kind.
    std::filesystem::path folderForNewTarget(const Model& model, NewTargetKind kind, const std::string& name);

    // Why CMake or the project can't have a target of this name; "" when they can.
    std::string checkTargetName(const Model& model, const std::string& name);

    ProjectPlan planNewTarget(const Model& model, const NewTarget& target, const ReadText& read = readCMakeFile);

    // The project's libraries `target` could link: not itself, not one it links already, not one that needs it. By name.
    std::vector<std::string> linkableLibraries(const Model& model, const std::string& target);

    // Links `item` (PRIVATE): a library of the project, or any other name as a system library. A program that links a shared
    // library of the project also gets a post-build copy of the DLL, when the two are built into different folders.
    ProjectPlan planNewLink(const Model& model, const std::string& target, const std::string& item, const ReadText& read = readCMakeFile);
}
