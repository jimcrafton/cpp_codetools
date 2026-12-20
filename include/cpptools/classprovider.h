#pragma once

// The C++ provider of the class model (docs/class-view-plan.md §2): classmodel::Type built from the project index,
// open editors parsed from their unsaved text.

#include <functional>
#include <string>
#include <vector>

#include "classmodel/classmodel.h"
#include "cpptools/projectindex.h"

namespace cpptools {

class CppClassProvider : public classmodel::Provider {
public:
    // An open editor's text for `path` when it differs from the file; false when there is none. Called from types().
    using UnsavedText = std::function<bool(const std::string& path, std::string& text)>;

    explicit CppClassProvider(ProjectIndex& index, UnsavedText unsaved = {});

    std::string language() const override { return "c++"; }
    // Re-reads the files (a buffer from its unsaved text, a file only when it changed on disk), then builds every class
    // they define, define members of, or whose fields their code deletes or creates.
    std::vector<classmodel::Type> types(const std::vector<std::string>& files) override;
    // The same from what the index holds now, parsing nothing: for a caller that brought the index up to date itself.
    std::vector<classmodel::Type> typesOfIndexed(const std::vector<std::string>& files) const;
    // Off: types() parses nothing either (the explorer re-parses changed files on its own worker first).
    void setParses(bool parses) { parses_ = parses; }
    std::string fileKey(const std::string& path) const override;
    // From the class's definition in the index.
    bool basesOf(const std::string& id, Bases& out) override;

private:
    ProjectIndex& index_;   // the explorer's index; it outlives the provider
    UnsavedText unsaved_;
    bool parses_ = true;
};

} // namespace cpptools
