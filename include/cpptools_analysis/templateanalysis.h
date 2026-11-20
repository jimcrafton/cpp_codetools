#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace cpptools_analysis {

struct TemplateInstantiationInfo {
    std::string type;                      // "Box<int>" for a class, "<int>" for a function's arguments
    enum class Kind { Implicit, ExplicitInstantiation, ExplicitSpecialization } kind = Kind::Implicit;
    // A class instantiated only as a name (Box<int>* p) is not complete; one whose members are used is.
    bool complete = false;
    std::string file;                      // where it is first needed (normalized, forward slashes); the template's own when unknown
    std::size_t line = 0;
    // The exact text of the first use there (`demo::Box<int>`, `demo::twice`): from line:column to
    // endLine:endColumn, 1-based, the end just past the last character. All 0 when no use was found in `file`.
    std::size_t column = 0;
    std::size_t endLine = 0;
    std::size_t endColumn = 0;
    std::size_t includeLine = 0;           // when `file` is a header: the line of the analyzed file whose #include brought it in; else 0
    // How deeply the arguments nest: Box<int> is 1, Box<Box<int>> is 2, Box<vector<Box<int>>> is 3. 0 when there are no type arguments.
    std::size_t depth = 0;
    // Classes only, and only when the class is complete (not a bare name): its layout and what it declares.
    // sizeBytes and alignBytes are 0 when unknown (a name-only use, or an argument that is still dependent).
    std::size_t sizeBytes = 0;
    std::size_t alignBytes = 0;
    std::size_t fieldCount = 0;            // non-static data members
    std::size_t methodCount = 0;           // methods the class declares, the implicit ones the compiler adds not counted
    // Machine code the object file holds for it: the COMDAT sections of its members (a class) or of the function itself.
    // 0 when no object file was given, or it holds none (inlined away, not instantiated in that file, extern template).
    // Nested classes and static data members are not counted.
    std::size_t codeBytes = 0;
};

struct TemplateInfo {
    std::string name;                      // qualified: "shapes::Box"
    enum class Kind { Class, Function } kind = Kind::Class;
    std::string file;                      // where the template is declared
    std::size_t line = 0;
    std::size_t endLine = 0;               // the last line of the declaration (the same as line when unknown)
    std::vector<TemplateInstantiationInfo> instantiations;   // each distinct one once, in the order met
};

struct TemplateAnalysis {
    bool ok = false;
    bool codeSizesKnown = false;           // an object file was given and read, so a 0 codeBytes means "no code"
    std::vector<TemplateInfo> templates;   // in the order first instantiated
};

// Parses `content` as the file `path` with the compile arguments `args` and lists the class and function
// templates instantiated in it. Only templates declared under `declaredUnder` are kept (a folder; empty: all, which
// includes everything in the standard library). As analyzeMacros, `content` stands in for the file on disk.
// `objectFile`, when not empty, is the COFF .obj MSVC built from this file: each instantiation's members are mangled
// (MSVC ABI) and matched to its COMDAT sections for codeBytes.
TemplateAnalysis analyzeTemplates(const std::string& content, const std::string& path, const std::vector<std::string>& args = {},
                                  const std::string& declaredUnder = std::string(), const std::string& objectFile = std::string());

}  // namespace cpptools_analysis
