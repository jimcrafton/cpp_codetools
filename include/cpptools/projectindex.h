#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "cpptools/symbol.h"

#include <classmodel/codeindex.h>

namespace cpptools {

// A class member's access; None for anything not in a class.
enum class Access { None, Public, Protected, Private };

// A type as a declaration uses it, as a tree: `std::vector<std::unique_ptr<Shape>>` is a Named std::vector whose first
// argument is a Named std::unique_ptr whose first argument is a Named Shape. Typedefs are looked through; an alias
// template (gsl::owner<T*>) is kept as Named, since its name is what the class view's rules match.
struct IndexedType {
    enum class Kind : std::uint8_t { Named, Pointer, LReference, RReference, Array, TemplateParameter, Builtin, Other };
    Kind kind = Kind::Other;
    std::string spelling;              // this part, canonical where a typedef was looked through
    std::string name;                  // Named: the class, enum or template, qualified ("std::vector")
    std::string usr;                   // Named: its declaration (the template's, for a specialization). A project
                                       // class's bases are read from its own record when needed, never copied here
    bool project = false;              // Named: declared inside the project roots
    bool isConst = false;
    // Named, a class outside the project and not std::: every base, transitively, qualified. Such a class can't change
    // while the project is edited, so this is recorded once, from libclang (newui::Button -> ... newui::Component).
    std::vector<std::string> bases;
    std::vector<IndexedType> arguments;   // template arguments (a non-type one is Other), or the pointee / element
};

// Where a member came from (docs/class-view-plan.md §5.1).
enum class MemberOrigin : std::uint8_t { Source, Macro, Conditional };

// IndexedSymbol::flags, for methods (Static also for a static data member).
enum MemberFlag : std::uint32_t {
    MemberStatic = 1u << 0,
    MemberVirtual = 1u << 1,
    MemberPure = 1u << 2,
    MemberOverride = 1u << 3,   // overrides a base class method
    MemberConst = 1u << 4,
};

// What a class's own code (its methods, constructors and destructor) does with one of its fields.
enum MemberFactKind : std::uint32_t {
    FieldDeleted = 1u << 0,        // `delete field_` (or delete[])
    FieldCreatedOwned = 1u << 1,   // `field_ = createOwned<T>(...)`, `addComponent(field_)`, `addChild(field_)` on itself
};

struct MemberFact {
    std::string fieldUsr;
    MemberFactKind kind = FieldDeleted;
};

// A class outside the project roots (a framework's) that a file's code names, as that file's parse saw it. A project
// header often only forward-declares one (`namespace newui { class Button; }`); a file that includes its definition
// records its chain here, so the class model can classify the header's fields. It can't change while the project is
// edited, so recording it once is enough.
struct OutsideClass {
    std::string name;                  // qualified
    std::vector<std::string> bases;    // every base, transitively, qualified
};

// A declaration found by the index: a class, a function, a field, ... Identified across files by its
// USR (libclang's Unified Symbol Resolution string), so a method declared in a header and defined in a
// .cpp is one symbol seen from two files.
struct IndexedSymbol {
    std::string usr;
    std::string name;            // "Session"
    std::string qualifiedName;   // "cpptools::Session"; anonymous namespaces are left out
    SymbolKind kind = SymbolKind::Other;
    SourceLocation location;     // where this declaration is written (file is normalized, see below)
    // Where the whole declaration starts and ends (end: just past its last character): a definition's body included,
    // a doc comment not. Where a macro made it, the macro's use. File is location's.
    SourceLocation extentStart;
    SourceLocation extentEnd;
    bool isDefinition = false;   // a class body, a function body; false for a forward declaration or prototype
    std::string parentUsr;       // the enclosing class or namespace; empty at the top level
    std::string templateArgs;    // "<bool>" for an explicit specialization (`template <> struct Box<bool>`); else empty
    std::vector<std::string> bases;   // for a class: its base classes as written, qualified ("shapes::Shape")
    Access access = Access::None;     // for a class member
    std::string signature;            // for a function or method: "bool close(int code) const"; else empty
    std::vector<std::string> baseUsrs;   // for a class: parallel to bases; empty where a base is not a plain class
    std::vector<std::string> templateParams;   // for a class or function template: its parameters' names
    // For a class: every class reached through its bases outside the project, transitively, qualified (Form : newui::View
    // gives newui::View, newui::Component). Bases inside the project are left to their own records.
    std::vector<std::string> outsideBases;
    // For a field or variable: its type; for a function or method: its return type.
    IndexedType type;
    std::string typeSpelling;         // as written
    std::string canonicalType;
    bool hasInitializer = false;      // a field's default member initializer...
    std::string initializer;          // ...as written, introducer included: "= nullptr", "{1, 2}"
    std::uint32_t flags = 0;          // MemberFlag bits
    MemberOrigin origin = MemberOrigin::Source;   // for a class member
};

// What a reference does with what it names.
enum class ReferenceKind : std::uint8_t {
    Read,    // a variable's or field's value is used
    Write,   // assigned (=, +=, ...), incremented, or set in a constructor's member initializer list
    Call,    // a function or method called
    Type,    // a type or template named
    Other,   // anything else: a function's address, a namespace, an overload set
};
const char* referenceKindName(ReferenceKind kind);   // "read", "write", "call", "type", "other"

// One place a file's own code refers to a declaration: the name as written (`obj.area()`: just `area`).
struct ReferenceSite {
    std::size_t line = 0;        // 1-based, of the name's start
    std::size_t column = 0;      // 1-based, in bytes
    std::size_t offset = 0;      // bytes into the file's text as parsed
    std::size_t endOffset = 0;   // just past the name
    ReferenceKind kind = ReferenceKind::Other;
    bool inMacro = false;        // written inside a macro's definition: renaming it here means editing the macro
};

// A place in one file that names a symbol (Session::usesOf): a reference, or its declaration there.
struct SymbolUse {
    ReferenceSite site;
    bool declaration = false;
    bool definition = false;   // a declaration that is one: a body, a class's braces
};

// A reference, as referencesTo() lists it.
struct Reference {
    std::string file;   // normalized
    ReferenceSite site;
};

// One #include written directly in a file.
struct IncludeEdge {
    std::string includer;        // normalized path
    std::string included;        // the file it resolved to, normalized
    std::size_t line = 0;        // 1-based line of the directive
    bool external = false;       // outside the project roots (a system or third-party header)
};

// Everything the index knows about one file: what it declares, what it includes, and what its own code
// refers to. Plain data, so it can be saved and compared.
// One diagnostic kept as an example of why a file has the errors, warnings or unresolved includes it has.
struct IndexedDiagnostic {
    std::string file;            // where libclang placed it (a header, for a "file not found" inside one)
    std::uint32_t line = 0;      // 1-based
    std::string message;
};

struct IndexedFile {
    std::string path;            // normalized: absolute, forward slashes
    std::int64_t modified = 0;   // last write time when it was parsed
    std::uint64_t size = 0;
    std::uint64_t flagsHash = 0; // of the compile flags it was parsed with
    std::uint64_t contentHash = 0;   // of the file's bytes when it was parsed; 0: unknown (a buffer, not the file)
    std::uint64_t textHash = 0;      // of the text parsed, file or buffer (not saved: after a cache load, contentHash)
    bool parsed = false;         // false: libclang produced nothing (see `error`)
    std::string error;
    // Diagnostics libclang reported in this file itself (not in a header it includes): errors include fatal ones,
    // but not "file not found", which says more about the compile flags than about the code: those are counted apart.
    std::uint32_t errors = 0;
    std::uint32_t warnings = 0;
    std::uint32_t unresolvedIncludes = 0;
    std::vector<IndexedDiagnostic> samples;   // the first few of those, in the order libclang reported them
    std::vector<IndexedSymbol> symbols;
    std::vector<IncludeEdge> includes;
    // USR -> how often this file's own code refers to it. Only declarations inside the project roots.
    std::map<std::string, std::uint32_t> references;
    // USR -> where (the same references, each place once, in file order).
    std::map<std::string, std::vector<ReferenceSite>> referenceSites;
    // What the methods defined in this file do with their own class's fields.
    std::vector<MemberFact> memberFacts;
    // USR -> the classes outside the project (not std::) that this file's own code names, with their definitions visible.
    std::map<std::string, OutsideClass> outsideClasses;
};

struct IndexProgress {
    std::size_t total = 0;
    std::size_t done = 0;        // parsed + skipped + failed
    std::size_t parsed = 0;
    std::size_t skipped = 0;     // already up to date, or too large (setMaxFileSize())
    std::size_t failed = 0;
    std::string current;         // the file that finished last
    std::vector<std::string> reread;   // the files parsed (or tried) this run: what was not up to date
};

// The index at one moment, read-only: what edit checks read on a worker while the index goes on changing. Cheap to
// take (it shares the files; the index never changes one in place) and never changes after.
// It is the C++ classmodel::CodeIndex that edit checks read (ids are USRs).
class IndexSnapshot : public classmodel::CodeIndex {
public:
    std::vector<std::string> files() const override;
    const IndexedFile* file(const std::string& path) const;   // null: not indexed
    std::vector<IndexedSymbol> symbolsIn(const std::string& path) const;
    std::vector<IndexedSymbol> symbolsOf(const std::string& usr) const;          // its declarations
    std::vector<IndexedSymbol> memberSymbolsOf(const std::string& parentUsr) const;
    std::vector<Reference> referenceSitesTo(const std::string& usr) const;
    // Whether both saw the same index (the same version of every file).
    bool sameAs(const IndexSnapshot& other) const { return files_ == other.files_; }

    // classmodel::CodeIndex
    std::vector<classmodel::CodeReference> referencesTo(const std::string& id) const override;
    std::vector<classmodel::CodeDeclaration> declarationsOf(const std::string& id) const override;
    std::vector<classmodel::CodeDeclaration> membersOf(const std::string& classId) const override;
    std::vector<classmodel::CodeDeclaration> declarationsIn(const std::string& file) const override;
    bool sameAs(const classmodel::CodeIndex& other) const override;
    bool readText(const std::string& file, const std::string& text) const override;
    bool reaches(const std::string& file, const std::string& header) const override;
    static classmodel::CodeDeclaration declarationOf(const IndexedSymbol& symbol);

private:
    friend class ProjectIndex;
    std::map<std::string, std::shared_ptr<const IndexedFile>> files_;   // as the index keys them
};

class ProjectIndex {
public:
    // The flags to parse one file with; the default is compileFlagsFor(file).args.
    using FlagsProvider = std::function<std::vector<std::string>(const std::string& file)>;
    // Called after each file, from a worker thread (one at a time). Return false to stop.
    using ProgressCallback = std::function<bool(const IndexProgress&)>;

    ProjectIndex();
    ~ProjectIndex();
    ProjectIndex(const ProjectIndex&) = delete;
    ProjectIndex& operator=(const ProjectIndex&) = delete;

    // Directories whose declarations count as "the project": references to a declaration elsewhere are
    // not recorded, and an include of a file elsewhere is marked external. With none set, only system
    // headers are left out. `excluded` (lower-case folder name -> true) marks folders under a root that are not the
    // project though they sit in it: vendored code, build output (3rdparty/newui is a library, not our classes).
    using FolderTest = std::function<bool(const std::string& folderName)>;
    void setRoots(std::vector<std::string> roots, FolderTest excluded = nullptr);
    void setFlagsProvider(FlagsProvider provider);
    // Files larger than this (bytes; 0: no limit) are not parsed: one indexed before stays while it is up to date and is
    // dropped once it changes. Applies from the next indexFiles() or updateFile().
    void setMaxFileSize(std::uint64_t bytes);

    // Parses the files that are new or changed since they were last indexed (modification time, size or
    // compile flags), on `threads` workers (0: all but one core). Blocks until done or stopped; call it
    // from a background thread. Files given twice are indexed once.
    IndexProgress indexFiles(const std::vector<std::string>& files, const ProgressCallback& progress = {},
                             unsigned threads = 0);

    // Parses one file now, whatever its freshness - on save, or with `content` for an editor buffer that
    // is not saved (then the file's modification time is not recorded, so the next indexFiles() parses it
    // again). False if libclang produced nothing.
    bool updateFile(const std::string& path, const std::string* content = nullptr);
    void removeFile(const std::string& path);

    // --- queries; thread-safe, and answered from what is indexed at that moment ---------------------

    std::size_t fileCount() const;
    std::vector<std::string> files() const;
    bool hasFile(const std::string& path) const;
    std::vector<IndexedSymbol> symbolsIn(const std::string& path) const;
    std::vector<IncludeEdge> includesOf(const std::string& path) const;
    // USR -> how often `path`'s own code refers to it (IndexedFile::references); empty for a file not indexed.
    std::map<std::string, std::uint32_t> referencesOf(const std::string& path) const;
    // USR -> the files that declare it, once each (normalized paths); the whole index in one pass.
    std::map<std::string, std::vector<std::string>> declaringFiles() const;   // namespaces left out: many files open one

    // How many errors and warnings the last parse of `path` reported in that file; zeros for a file not indexed.
    struct Problems {
        std::uint32_t errors = 0;
        std::uint32_t warnings = 0;
        std::uint32_t unresolvedIncludes = 0;
        std::vector<IndexedDiagnostic> samples;
    };
    Problems problemsIn(const std::string& path) const;

    // Classes, structs and class templates that have a definition somewhere, once per USR, whose
    // qualified name contains `filter` (any case); names that start with it first, then alphabetical.
    // An empty filter lists them all.
    std::vector<IndexedSymbol> findClasses(const std::string& filter = std::string()) const;

    // Declarations of any kind but namespaces whose name contains `filter` (any case), once per USR (its
    // definition when there is one), names that start with it first, then shorter qualified names; at most
    // `limit`. An empty filter finds nothing.
    std::vector<IndexedSymbol> findSymbols(const std::string& filter, std::size_t limit) const;

    // Every indexed declaration of one symbol (its prototype and its definition, for example).
    std::vector<IndexedSymbol> declarationsOf(const std::string& usr) const;

    // Field USR -> what its class's code does with it (MemberFactKind bits), from every file.
    std::map<std::string, std::uint32_t> memberFacts() const;
    std::vector<MemberFact> memberFactsIn(const std::string& path) const;
    // Every file's outsideClasses, merged (USR -> the class).
    std::map<std::string, OutsideClass> outsideClasses() const;

    // Targeted lookups (the class model's updates): each reads only the files that hold what it asks for.
    // The members of a class, as every file declares or defines them.
    std::vector<IndexedSymbol> membersOf(const std::string& parentUsr) const;
    // What methods anywhere do with a field (MemberFactKind bits).
    std::uint32_t memberFactsFor(const std::string& fieldUsr) const;
    // A class outside the project, as some file's parse saw it; false when none did.
    bool outsideClass(const std::string& usr, OutsideClass& out) const;

    // The files that include `path`, directly, or through other files too when `transitive`.
    std::vector<std::string> includers(const std::string& path, bool transitive = false) const;

    // How often code in the project refers to a symbol, and from how many files. References from the
    // file a symbol is declared in count: a class used only by its own implementation is not zero.
    std::size_t referenceCount(const std::string& usr) const;
    std::size_t referencingFileCount(const std::string& usr) const;
    // Every place the project's code refers to a symbol, by file then offset. An unsaved buffer given to updateFile()
    // counts as its file. A declaration and a definition are not references; a use of a template counts for it.
    std::vector<Reference> referencesTo(const std::string& usr) const;
    // What is indexed now, as a view that doesn't change (see IndexSnapshot).
    std::shared_ptr<const IndexSnapshot> snapshot() const;

    // --- persistence ---------------------------------------------------------------------------------
    // Safe to call while indexing runs: it writes what is in at that moment.
    bool save(const std::string& cachePath) const;
    // Replaces what is indexed. False (and nothing changes) if the file is missing or not in this format.
    bool load(const std::string& cachePath);

    // The path as the index keys it: absolute, forward slashes, no "." or "..".
    static std::string normalizePath(const std::string& path);

private:
    bool write(const std::string& path) const;
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace cpptools
