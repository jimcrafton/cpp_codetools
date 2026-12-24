#pragma once

#include <cmakemodel/model.h>

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace codetools
{
    // What New File makes (docs/ide-plan.md, "New File"): the kinds and their starting text, the checks, the target a new
    // source is offered to. No UI. Text is UTF-8.

    enum class NewFileKind { SourcePair, Header, Source, Newui, Json5, Markdown, Plain };

    struct NewFileKindInfo
    {
        NewFileKind kind;
        const char* id;          // for MCP and Python
        const char* label;       // the dialog's list
        const char* extension;   // added when the typed name has none of the kind's; "" for Plain
    };
    const std::vector<NewFileKindInfo>& newFileKinds();
    // The kind with this id; for "" the one a file of this name is (Plain when no kind has its extension). Nothing for no kind.
    std::optional<NewFileKind> newFileKindOf(const std::string& id, const std::string& name);

    struct NewFileRequest
    {
        NewFileKind kind = NewFileKind::SourcePair;
        std::string name;               // as typed, with or without its extension
        std::filesystem::path folder;
        std::string target;             // the CMake target that gets the .cpp; "" for none
    };

    struct NewFileText
    {
        std::filesystem::path path;
        std::string text;
    };

    // The files the request makes, in the order to open them (a pair: the header, then the source).
    std::vector<NewFileText> newFiles(const NewFileRequest& request);
    // Of those, the one a target lists; empty when the kind has none.
    std::filesystem::path sourceOf(const NewFileRequest& request);

    // Why Windows can't have a file or folder of this name; "" when it can.
    std::string checkFileName(const std::string& name);
    // Why the request can't be made; "" when it can. A folder that is neither on this computer nor in `project` (the opened
    // folder) is refused before anything looks at it.
    std::string checkNewFile(const NewFileRequest& request, const std::filesystem::path& project);

    // Writes them all, or none: a file already there is never touched, and what was written before a failure is removed, with
    // the folders made for them.
    bool writeNewFiles(const std::vector<NewFileText>& files, std::string& error, std::vector<std::filesystem::path>* made = nullptr);
    // Takes back what writeNewFiles listed in `made` (files and folders, in the order they were made).
    void removeNewFiles(const std::vector<std::filesystem::path>& made);

    struct TargetChoice
    {
        std::vector<std::string> targets;       // nearest first: the folder's own, by how many files it has there, ...
        std::optional<std::size_t> suggested;   // ... the first, when it has files in exactly this folder
    };
    TargetChoice targetsFor(const cmakemodel::Model& model, const std::filesystem::path& folder);
}
