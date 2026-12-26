#pragma once

// bob in the class view (docs/class-view-plan.md section 7, CL-6): bob's `classes` answers as class model types, and the
// text edits behind the class view's edits of a bob class. Free functions on plain data: no server, no views.

#include <ClassEdits.h>

#include <build/bobanalysis.h>
#include <classmodel/classmodel.h>

#include <functional>
#include <string>
#include <vector>

namespace codetools::bobclasses
{
    // Ids. A type's is its module, namespace and name, so an importer's use of it gives the same one.
    std::string typeId(const std::string& module, const std::string& space, const std::string& name);
    std::string typeId(const build::BobType& type);
    std::string fieldId(const build::BobType& type, const build::BobField& field);
    std::string messageId(const build::BobType& type, const build::BobMessage& message);
    // The message is written in an `extends` block (its id says so).
    bool isExtensionId(const std::string& memberId);

    // A file's unit name and the modules it imports, read from its header lines ("module shapes, 1.0;", "import tiles, 1.0;").
    struct Unit
    {
        std::string name;
        std::vector<std::string> imports;
    };
    Unit unitOf(const std::string& text);

    // "draw: (at: Where) -> bool", as bob writes it after `msg`.
    std::string signatureOf(const build::BobMessage& message);

    // One file's types. `ours` says whether a type id is one the project declares: only those are relation targets.
    std::vector<classmodel::Type> toModel(const std::string& file, const std::vector<build::BobType>& types,
                                          const std::function<bool(const std::string& id)>& ours);

    // What an edit is planned on: the file's text, and bob's answers for exactly that text.
    struct Source
    {
        std::string text;
        std::vector<build::BobType> types;
        std::vector<build::BobOutlineItem> outline;
    };

    // Each fills `edits` (into source.text), or says why not in `error`. A comment directly above a member goes with it, and a
    // section left empty goes too. New members go last in a section of their access, made when there is none.
    bool planAccess(const Source& source, const std::string& classId, const std::string& memberId, classmodel::Access access,
                    std::vector<CodeToolsVsix::ByteEdit>& edits, std::string& error);
    bool planDelete(const Source& source, const std::string& classId, const std::string& memberId,
                    std::vector<CodeToolsVsix::ByteEdit>& edits, std::string& error);
    // `declaration` as typed: "count: int32 := 0"; "area -> int64", with or without `msg` and a body.
    bool planAddField(const Source& source, const std::string& classId, classmodel::Access access, const std::string& declaration,
                      std::vector<CodeToolsVsix::ByteEdit>& edits, std::string& error);
    bool planAddMessage(const Source& source, const std::string& classId, classmodel::Access access, const std::string& declaration,
                        std::vector<CodeToolsVsix::ByteEdit>& edits, std::string& error);
}
