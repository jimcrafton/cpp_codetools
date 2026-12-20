#include "cpptools/classapi.h"

#include <clang-c/Index.h>

#include "clangutil.h"

#include <algorithm>
#include <deque>
#include <memory>
#include <set>

namespace cpptools {

namespace {

bool callable(Access access) {
    return access == Access::Public || access == Access::Protected;
}

// "::a::B" and "a::B" name the same class.
std::string withoutLeadingColons(const std::string& name) {
    return name.compare(0, 2, "::") == 0 ? name.substr(2) : name;
}

// The indexed class definition named `name` (qualified, or unqualified when that is unique).
bool findIndexedClass(const ProjectIndex& index, const std::string& name, IndexedSymbol& out) {
    const std::string wanted = withoutLeadingColons(name);
    const std::size_t colons = wanted.rfind("::");
    const std::string shortName = colons == std::string::npos ? wanted : wanted.substr(colons + 2);
    std::size_t found = 0;
    for (const IndexedSymbol& c : index.findClasses(shortName)) {
        if (c.name != shortName || !c.templateArgs.empty()) {
            continue;
        }
        if (c.qualifiedName == wanted) {
            out = c;
            return true;
        }
        if (colons == std::string::npos) {
            out = c;
            ++found;
        }
    }
    return found == 1;
}

// The class's definition (findClasses() may answer with a declaration).
bool definitionOf(const ProjectIndex& index, const IndexedSymbol& c, IndexedSymbol& out) {
    for (const IndexedSymbol& d : index.declarationsOf(c.usr)) {
        if (d.isDefinition) {
            out = d;
            return true;
        }
    }
    return false;
}

struct IndexHolder {
    CXIndex index = clang_createIndex(0, 0);
    IndexHolder() = default;
    IndexHolder(const IndexHolder&) = delete;
    IndexHolder& operator=(const IndexHolder&) = delete;
    ~IndexHolder() { clang_disposeIndex(index); }
};

struct TranslationUnitDeleter {
    void operator()(CXTranslationUnit tu) const { clang_disposeTranslationUnit(tu); }
};
using UniqueTu = std::unique_ptr<CXTranslationUnitImpl, TranslationUnitDeleter>;

std::vector<CXCursor> childrenOf(CXCursor cursor) {
    std::vector<CXCursor> children;
    clang_visitChildren(cursor, [](CXCursor child, CXCursor, CXClientData data) {
        static_cast<std::vector<CXCursor>*>(data)->push_back(child);
        return CXChildVisit_Continue;
    }, &children);
    return children;
}

bool isClassLike(CXCursorKind kind) {
    return kind == CXCursor_ClassDecl || kind == CXCursor_StructDecl;
}

std::string qualifiedNameOf(CXCursor cursor) {
    std::string name = detail::toStdString(clang_getCursorSpelling(cursor));
    for (CXCursor parent = clang_getCursorSemanticParent(cursor); !clang_Cursor_isNull(parent);
         parent = clang_getCursorSemanticParent(parent)) {
        const CXCursorKind kind = clang_getCursorKind(parent);
        if (kind != CXCursor_Namespace && !isClassLike(kind)) {
            break;
        }
        const std::string scope = detail::toStdString(clang_getCursorSpelling(parent));
        if (!scope.empty()) {
            name = scope + "::" + name;
        }
    }
    return name;
}

// The class `name` defined in the main file, searched through namespaces and classes.
bool findMainFileClass(CXCursor scope, const std::string& name, CXCursor& out) {
    for (CXCursor child : childrenOf(scope)) {
        if (clang_Location_isFromMainFile(clang_getCursorLocation(child)) == 0) {
            continue;
        }
        const CXCursorKind kind = clang_getCursorKind(child);
        if (isClassLike(kind) && clang_isCursorDefinition(child) != 0 &&
            detail::toStdString(clang_getCursorSpelling(child)) == name) {
            out = child;
            return true;
        }
        if ((kind == CXCursor_Namespace || kind == CXCursor_LinkageSpec || isClassLike(kind)) &&
            findMainFileClass(child, name, out)) {
            return true;
        }
    }
    return false;
}

Access accessOf(CXCursor cursor) {
    switch (clang_getCXXAccessSpecifier(cursor)) {
    case CX_CXXPublic: return Access::Public;
    case CX_CXXProtected: return Access::Protected;
    case CX_CXXPrivate: return Access::Private;
    default: return Access::None;
    }
}

} // namespace

bool baseClassApi(const ProjectIndex& index, const std::string& className, std::vector<ClassApi>& out,
                  const ClassApiLimits& limits) {
    out.clear();
    IndexedSymbol start;
    if (!findIndexedClass(index, className, start) || !definitionOf(index, start, start)) {
        return false;
    }
    std::deque<std::string> pending(start.bases.begin(), start.bases.end());
    std::set<std::string> seen;
    while (!pending.empty() && out.size() < limits.maxClasses) {
        const std::string baseName = withoutLeadingColons(pending.front());
        pending.pop_front();
        if (!seen.insert(baseName).second) {
            continue;
        }
        IndexedSymbol base;
        if (baseName.find('<') != std::string::npos || !findIndexedClass(index, baseName, base) ||
            !definitionOf(index, base, base)) {
            out.clear();
            return false;
        }
        ClassApi api;
        api.name = base.qualifiedName;
        for (const IndexedSymbol& member : index.symbolsIn(base.location.file)) {
            if (member.parentUsr != base.usr || member.kind != SymbolKind::Method || !callable(member.access) ||
                member.signature.empty()) {
                continue;
            }
            if (api.methods.size() == limits.maxMethods) {
                api.cut = true;
                break;
            }
            api.methods.push_back(ApiMethod{member.name, member.signature, member.access});
        }
        out.push_back(std::move(api));
        pending.insert(pending.end(), base.bases.begin(), base.bases.end());
    }
    return true;
}

std::vector<ClassApi> baseClassApi(const std::string& path, const std::string& text, const std::string& className,
                                   const std::vector<std::string>& args, const ClassApiLimits& limits) {
    std::vector<ClassApi> out;
    IndexHolder holder;
    CXUnsavedFile unsaved;
    unsaved.Filename = path.c_str();
    unsaved.Contents = text.c_str();
    unsaved.Length = static_cast<unsigned long>(text.size());
    std::vector<const char*> argv;
    for (const std::string& arg : args) {
        argv.push_back(arg.c_str());
    }
    CXTranslationUnit raw = nullptr;
    const unsigned options = CXTranslationUnit_KeepGoing | CXTranslationUnit_SkipFunctionBodies;
    if (clang_parseTranslationUnit2(holder.index, path.c_str(), argv.data(), static_cast<int>(argv.size()), &unsaved, 1,
                                    options, &raw) != CXError_Success) {
        return out;
    }
    UniqueTu tu(raw);
    CXCursor start;
    if (!findMainFileClass(clang_getTranslationUnitCursor(tu.get()), className, start)) {
        return out;
    }
    std::deque<CXCursor> pending{start};
    std::set<std::string> seen;
    bool first = true;
    while (!pending.empty() && out.size() < limits.maxClasses) {
        const CXCursor cls = pending.front();
        pending.pop_front();
        if (!first) {
            const std::string name = qualifiedNameOf(cls);
            if (!seen.insert(name).second) {
                continue;
            }
            ClassApi api;
            api.name = name;
            for (CXCursor member : childrenOf(cls)) {
                const CXCursorKind kind = clang_getCursorKind(member);
                const Access access = accessOf(member);
                if ((kind != CXCursor_CXXMethod && kind != CXCursor_FunctionTemplate) || !callable(access)) {
                    continue;
                }
                if (api.methods.size() == limits.maxMethods) {
                    api.cut = true;
                    break;
                }
                api.methods.push_back(ApiMethod{detail::toStdString(clang_getCursorSpelling(member)),
                                                detail::functionSignature(member), access});
            }
            out.push_back(std::move(api));
        }
        first = false;
        for (CXCursor child : childrenOf(cls)) {
            if (clang_getCursorKind(child) != CXCursor_CXXBaseSpecifier) {
                continue;
            }
            const CXCursor definition = clang_getCursorDefinition(clang_getCursorReferenced(child));
            if (!clang_Cursor_isNull(definition) && isClassLike(clang_getCursorKind(definition))) {
                pending.push_back(definition);
            }
        }
    }
    return out;
}

namespace {

std::string lowered(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return text;
}

std::string definitionFileOf(const ProjectIndex& index, const IndexedSymbol& cls) {
    for (const IndexedSymbol& declaration : index.declarationsOf(cls.usr)) {
        if (declaration.isDefinition && !declaration.location.file.empty()) {
            return declaration.location.file;
        }
    }
    return std::string();
}

} // namespace

std::string classDefinitionFile(const ProjectIndex& index, const std::string& className, const std::string& documentPath) {
    if (className.empty()) {
        return std::string();
    }
    std::vector<std::string> shortMatches;
    for (const IndexedSymbol& cls : index.findClasses(className)) {
        if (!cls.templateArgs.empty()) {
            continue;   // an explicit specialization (Box<bool>) is not another class of that name
        }
        if (cls.qualifiedName == className) {
            const std::string file = definitionFileOf(index, cls);
            if (!file.empty()) {
                return file;
            }
        }
        if (cls.name == className) {
            const std::string file = definitionFileOf(index, cls);
            if (!file.empty() && std::find(shortMatches.begin(), shortMatches.end(), file) == shortMatches.end()) {
                shortMatches.push_back(file);   // a file once, however many matches it defines
            }
        }
    }
    if (shortMatches.size() == 1) {
        return shortMatches.front();
    }
    if (shortMatches.empty() || documentPath.empty()) {
        return std::string();
    }
    // Several: the one under the document's folder with the fewest folders between (paths compare without case).
    std::string folder = lowered(ProjectIndex::normalizePath(documentPath));
    const std::size_t slash = folder.rfind('/');
    folder = slash == std::string::npos ? std::string() : folder.substr(0, slash + 1);
    std::string best;
    std::size_t bestDepth = 0;
    bool tied = false;
    for (const std::string& file : shortMatches) {
        const std::string key = lowered(ProjectIndex::normalizePath(file));
        if (folder.empty() || key.compare(0, folder.size(), folder) != 0) {
            continue;
        }
        std::size_t depth = 0;
        for (std::size_t i = folder.size(); i < key.size(); ++i) {
            if (key[i] == '/') {
                ++depth;
            }
        }
        if (best.empty() || depth < bestDepth) {
            best = file;
            bestDepth = depth;
            tied = false;
        } else if (depth == bestDepth) {
            tied = true;
        }
    }
    return tied ? std::string() : best;
}

} // namespace cpptools
