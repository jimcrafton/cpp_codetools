#pragma once

// Find References and Rename for C++: the symbol comes from the file's libclang session, its uses from the project index
// brought up to date with the unsaved buffers, or, for a local, from the session alone. For a worker thread: it parses.

#include "SymbolQueries.h"

#include <cpptools/parser.h>
#include <cpptools/projectindex.h>
#include <cpptools_codegen/projectedits.h>

#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace CodeToolsVsix
{
    // Base: none, plain. Owner: the job that asks (one object a question).
    class CppSymbolQueries
    {
    public:
        static constexpr std::size_t kMaxScannedFiles = 2000;    // looked through for uses the index can't see
        static constexpr std::size_t kMaxUnindexedListed = 20;

        struct Context
        {
            std::shared_ptr<cpptools::ProjectIndex> index;   // null: no folder is open
            std::string folder;
            bool indexing = false;                           // the index doesn't have every file yet
            std::map<std::string, std::shared_ptr<const std::string>> buffers;   // the unsaved texts, by path
            // The open editor's session for the file asked about, with the path and flags it is parsed with. Null: a new one.
            cpptools::Session* session = nullptr;
            std::string sessionPath;
            std::vector<std::string> sessionFlags;
            std::function<std::vector<std::string>(const std::string&)> flags;   // empty: cpptools::compileFlagsFor
            std::function<std::vector<std::string>()> unindexed;                 // the folder's C++ files the index doesn't read
            std::shared_ptr<const std::atomic<bool>> cancel;
        };

        explicit CppSymbolQueries(Context context);

        SymbolReferences references(const SymbolPlace& place);
        RenameStart prepareRename(const SymbolPlace& place);
        SymbolRename rename(const SymbolPlace& place, const std::string& newName);
        // What the place's file declares, and every symbol the index has: each once, at its definition when there is one.
        SymbolList outline(const SymbolPlace& place);
        SymbolList everySymbol() const;

    private:
        struct Site
        {
            std::string file;          // as the index spells it
            std::size_t offset = 0;    // into textOf(file)
            UseKind kind = UseKind::Other;
            bool inMacro = false;
        };

        // The session holding exactly this text of the file.
        cpptools::Session& sessionFor(const std::string& path, const std::string& text);
        // The symbol at the place; false: `why` says what is there instead.
        bool find(const SymbolPlace& place, cpptools::SymbolAt& symbol, std::string& why);
        // Why the symbol can't be renamed at all, whatever the name.
        std::optional<RenameRefusal> refusalFor(const SymbolPlace& place, const cpptools::SymbolAt& symbol);
        std::optional<RenameRefusal> collision(const cpptools::SymbolAt& symbol, const std::string& newName);

        const std::string& textOf(const std::string& file);
        bool cancelled() const { return context_.cancel && context_.cancel->load(); }
        // The index with every unsaved buffer read, then again with every file these symbols are in.
        void readBuffers();
        void readFilesOf(const std::set<std::string>& usrs);
        void readNow(const std::string& file);
        // The symbol with what is renamed along with it: a class's constructors and destructor, a virtual method's family.
        std::set<std::string> familyOf(const cpptools::SymbolAt& symbol);
        void addVirtualFamily(const std::string& usr, std::set<std::string>& family);
        void addClassFamily(const std::string& usr, std::set<std::string>& family);
        std::vector<Site> sitesOf(const SymbolPlace& place, const cpptools::SymbolAt& symbol, const std::set<std::string>& usrs);
        void addFileSites(const std::string& file, const std::set<std::string>& usrs, bool references, std::vector<Site>& out);
        SymbolUsePlace useAt(const Site& site, const std::string& name);

        Context context_;
        std::map<std::string, std::unique_ptr<cpptools::Session>> sessions_;   // by path: files the open session isn't for
        std::map<std::string, std::string> texts_;                             // by path, as the index spells it
        std::map<std::string, std::size_t> marks_;                             // the bytes of a byte order mark the index counts
        std::shared_ptr<const cpptools::IndexSnapshot> snapshot_;              // null without an index
        std::vector<std::string> notSearched_;
    };
}
