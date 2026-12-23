#pragma once

// Plans edits to CMake files: add/remove a target's source or link. Edits are minimal text patches (one argument in or
// out, the file's own layout kept, comments untouched); nothing here evaluates CMake. What can't be edited safely
// (sources from file(GLOB), targets made in a foreach or function) is refused with a reason, never guessed.
// Std library + lex only. Offsets are UTF-16 code units, like lex::cmake::parse and the editors.

#include <cmakemodel/model.h>

#include <lex/cmake_parser.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cmakemodel
{
    struct TextEdit
    {
        std::size_t offset = 0;
        std::size_t length = 0;   // 0 = insert
        std::wstring text;
    };

    enum class EditStatus
    {
        Changed,     // edits holds the change
        Unchanged,   // nothing to do (already listed / not listed); reason says which
        Refused,     // can't be done safely; reason says why
    };

    struct EditPlan
    {
        EditStatus status = EditStatus::Refused;
        std::vector<TextEdit> edits;   // Changed only: in offset order, not overlapping
        std::wstring reason;
        std::uint32_t line = 0;        // 1-based line the reason is about; 0 = none
    };

    enum class LinkScope
    {
        Private,
        Public,
        Interface,
    };

    // False (text untouched) if an edit is out of range or overlaps another.
    bool applyEdits(std::wstring& text, const std::vector<TextEdit>& edits);

    // Edits one CMake file's text. `declaredAt` is the 1-based line of the target's add_executable/add_library when
    // known (cmakemodel::Location): it picks one when the file declares the target more than once (if/else branches).
    class CMakeFileEditor
    {
    public:
        explicit CMakeFileEditor(std::wstring text);

        // `source` as it should be written: relative to this file's folder, '/' separators.
        EditPlan addSource(std::wstring_view target, std::wstring_view source, std::uint32_t declaredAt = 0) const;
        EditPlan removeSource(std::wstring_view target, std::wstring_view source, std::uint32_t declaredAt = 0) const;

        // A target or library name, as target_link_libraries takes it.
        EditPlan addLink(std::wstring_view target, std::wstring_view item, LinkScope scope = LinkScope::Private,
                         std::uint32_t declaredAt = 0) const;
        EditPlan removeLink(std::wstring_view target, std::wstring_view item, std::uint32_t declaredAt = 0) const;

        // `command` on its own line after the target's declaration and the target_* calls that follow it.
        EditPlan addCommandFor(std::wstring_view target, const std::wstring& command, std::uint32_t declaredAt = 0) const;
        // add_subdirectory(folder) after the file's last target and add_subdirectory; after the block when those are in an
        // if(). `folder` relative to this file's, '/' separators.
        EditPlan addSubdirectory(std::wstring_view folder) const;
        // The folders of its literal add_subdirectory calls, as written.
        std::vector<std::wstring> subdirectories() const;

        const std::wstring& text() const { return text_; }

    private:
        struct Group;
        struct Declaration;

        std::optional<Declaration> findDeclaration(std::wstring_view target, std::uint32_t declaredAt, EditPlan& refusal) const;
        std::vector<std::size_t> callsFor(std::wstring_view command, std::wstring_view target) const;
        // The last command about the target at its declaration's level: the declaration, or a target_* call after it.
        std::size_t lastCommandAbout(std::wstring_view target, std::size_t from, int level) const;
        std::vector<Group> groupsOf(std::size_t command, bool keywordGroups) const;

        TextEdit insertInto(const Group& group, std::wstring_view value) const;
        TextEdit insertCommandAfter(std::size_t after, const std::wstring& command) const;
        EditPlan removeItems(const std::vector<Group>& groups, std::wstring_view value, bool isPath) const;

        std::size_t lineStart(std::size_t offset) const;
        std::size_t lineEnd(std::size_t offset) const;      // before the line break
        std::size_t nextLineStart(std::size_t offset) const;
        std::wstring indentAt(std::size_t offset) const;
        bool onlySpaceBetween(std::size_t from, std::size_t to) const;
        std::size_t endOfLineAfter(std::size_t offset) const;   // past a trailing comment on offset's line, if any

        std::wstring text_;
        lex::cmake::ParseResult parsed_;
        std::wstring newline_ = L"\n";
    };

    // Project level: finds the file from the model, reads it through `read`, and plans the edit there.
    // `read` returns a file's current text (an open editor's, else disk); empty = can't be read.
    using ReadText = std::function<std::optional<std::wstring>(const std::filesystem::path&)>;

    struct FileEditPlan
    {
        EditPlan plan;
        std::filesystem::path file;   // the CMake file the edits are for
    };

    // The file on disk as UTF-16 (a UTF-8 BOM is dropped). The default ReadText.
    std::optional<std::wstring> readCMakeFile(const std::filesystem::path& path);

    // `source`: absolute, or relative to the model's source dir. Written relative to the declaring file's folder.
    FileEditPlan planAddSource(const Model& model, const std::string& target, const std::filesystem::path& source,
                               const ReadText& read = readCMakeFile);
    FileEditPlan planRemoveSource(const Model& model, const std::string& target, const std::filesystem::path& source,
                                  const ReadText& read = readCMakeFile);
    FileEditPlan planAddLink(const Model& model, const std::string& target, const std::string& item,
                             LinkScope scope = LinkScope::Private, const ReadText& read = readCMakeFile);
    FileEditPlan planRemoveLink(const Model& model, const std::string& target, const std::string& item,
                                const ReadText& read = readCMakeFile);
}
