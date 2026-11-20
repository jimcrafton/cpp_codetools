#include "cpptools_analysis/templateanalysis.h"

#include <clang/AST/ASTConsumer.h>
#include <clang/AST/ASTContext.h>
#include <clang/AST/DeclTemplate.h>
#include <clang/AST/GlobalDecl.h>
#include <clang/AST/Mangle.h>
#include <clang/AST/RecursiveASTVisitor.h>
#include <clang/Frontend/CompilerInstance.h>
#include <clang/Frontend/FrontendAction.h>
#include <clang/Lex/Lexer.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <map>

#include "analysistool.h"
#include "cpptools_analysis/coffobj.h"

using namespace clang;

namespace cpptools_analysis {

namespace {

// Forward slashes, with "." and ".." segments collapsed: clang spells an include as written ("proj/../external/x.h"),
// which would otherwise count as under "proj".
std::string normalized(std::string path) {
    std::replace(path.begin(), path.end(), '\\', '/');
    if (path.find("/.") == std::string::npos) return path;   // nothing to collapse
    std::string clean = std::filesystem::path(path).lexically_normal().generic_string();
    while (clean.size() > 1 && clean.back() == '/') clean.pop_back();
    return clean;
}

std::string lowered(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool isUnder(const std::string& path, const std::string& folderLower) {
    if (folderLower.empty()) return true;
    const std::string lowerPath = lowered(normalized(path));
    return lowerPath.size() > folderLower.size() && lowerPath.compare(0, folderLower.size(), folderLower) == 0 &&
           (folderLower.back() == '/' || lowerPath[folderLower.size()] == '/');
}

TemplateInstantiationInfo::Kind kindOf(TemplateSpecializationKind kind) {
    switch (kind) {
        case TSK_ExplicitSpecialization: return TemplateInstantiationInfo::Kind::ExplicitSpecialization;
        case TSK_ExplicitInstantiationDeclaration:
        case TSK_ExplicitInstantiationDefinition: return TemplateInstantiationInfo::Kind::ExplicitInstantiation;
        default: return TemplateInstantiationInfo::Kind::Implicit;
    }
}

class Visitor : public RecursiveASTVisitor<Visitor> {
public:
    Visitor(ASTContext& context, const std::string& declaredUnder, const CodeComdats* comdats, TemplateAnalysis& out)
        : context_(context), sm_(context.getSourceManager()), under_(lowered(normalized(declaredUnder))), comdats_(comdats), out_(out) {
        while (!under_.empty() && under_.back() == '/') under_.pop_back();
        policy_ = context.getPrintingPolicy();
        policy_.SuppressTagKeyword = true;
    }

    bool shouldVisitTemplateInstantiations() const { return true; }

    bool VisitClassTemplateSpecializationDecl(ClassTemplateSpecializationDecl* decl) {
        if (isa<ClassTemplatePartialSpecializationDecl>(decl)) return true;
        const ClassTemplateDecl* tmpl = decl->getSpecializedTemplate();
        if (tmpl == nullptr || !ours(tmpl->getLocation())) return true;
        TemplateInstantiationInfo info;
        info.type = QualType(context_.getCanonicalTagType(decl)).getAsString(policy_);
        info.kind = kindOf(decl->getSpecializationKind());
        info.complete = decl->isCompleteDefinition();
        info.depth = depthOf(decl->getTemplateArgs().asArray());
        const QualType whole = context_.getCanonicalTagType(decl);
        if (info.complete && !decl->isInvalidDecl() && !whole->isDependentType()) {
            info.sizeBytes = static_cast<std::size_t>(context_.getTypeSizeInChars(whole).getQuantity());
            info.alignBytes = static_cast<std::size_t>(context_.getTypeAlignInChars(whole).getQuantity());
            info.fieldCount = static_cast<std::size_t>(std::distance(decl->field_begin(), decl->field_end()));
            for (const CXXMethodDecl* method : decl->methods()) {
                if (!method->isImplicit()) ++info.methodCount;
            }
            info.codeBytes = codeOfMembers(decl);
        }
        record(tmpl->getQualifiedNameAsString(), TemplateInfo::Kind::Class, tmpl->getLocation(), tmpl->getSourceRange(),
               decl->getPointOfInstantiation().isValid() ? decl->getPointOfInstantiation() : decl->getLocation(), std::move(info));
        // `template <> struct Box<bool>`: the declaration is where it is written, and the visitor below does not reach it.
        if (decl->getSpecializationKind() == TSK_ExplicitSpecialization) {
            if (const ASTTemplateArgumentListInfo* args = decl->getTemplateArgsAsWritten()) {   // from the name to the `>`
                noteUse("c:" + tmpl->getQualifiedNameAsString() + "\n" + QualType(context_.getCanonicalTagType(decl)).getAsString(policy_),
                        SourceRange(decl->getLocation(), args->getRAngleLoc()));
            }
        }
        return true;
    }

    // The uses, for the exact text each instantiation is needed at: `demo::Box<int>` as written...
    bool VisitTemplateSpecializationTypeLoc(TemplateSpecializationTypeLoc loc) {
        const auto* spec = dyn_cast_or_null<ClassTemplateSpecializationDecl>(loc.getTypePtr()->getAsCXXRecordDecl());
        if (spec == nullptr || isa<ClassTemplatePartialSpecializationDecl>(spec) || spec->getSpecializedTemplate() == nullptr) return true;
        if (!ours(spec->getSpecializedTemplate()->getLocation())) return true;
        noteUse("c:" + spec->getSpecializedTemplate()->getQualifiedNameAsString() + "\n" +
                    QualType(context_.getCanonicalTagType(spec)).getAsString(policy_),
                loc.getSourceRange());
        return true;
    }

    // ...and `demo::twice` (with any explicit arguments) at a call.
    bool VisitDeclRefExpr(DeclRefExpr* expr) {
        const auto* decl = dyn_cast<FunctionDecl>(expr->getDecl());
        if (decl == nullptr || decl->getPrimaryTemplate() == nullptr || decl->getTemplateSpecializationArgs() == nullptr) return true;
        if (!ours(decl->getPrimaryTemplate()->getLocation())) return true;
        noteUse("f:" + decl->getPrimaryTemplate()->getQualifiedNameAsString() + "\n" + argumentText(decl), expr->getSourceRange());
        return true;
    }

    // Gives each instantiation the first use in its own file (on its line when it has one there); run once the
    // whole translation unit has been visited.
    void attachUses() {
        for (TemplateInfo& entry : out_.templates) {
            const std::string prefix = (entry.kind == TemplateInfo::Kind::Class ? "c:" : "f:") + entry.name + "\n";
            for (TemplateInstantiationInfo& info : entry.instantiations) {
                auto found = uses_.find(prefix + info.type);
                if (found == uses_.end()) continue;
                const Use* pick = nullptr;
                for (const Use& use : found->second) {
                    if (use.file != info.file) continue;
                    if (pick == nullptr || (pick->line != info.line && use.line == info.line)) pick = &use;
                }
                // A name-only use (a pointer, say) has no point of instantiation, so info.file is the template's own
                // file; the written use is the only place it is needed.
                if (pick == nullptr && !found->second.empty()) pick = &found->second.front();
                if (pick == nullptr) continue;
                info.file = pick->file;
                info.line = pick->line;
                info.column = pick->column;
                info.endLine = pick->endLine;
                info.endColumn = pick->endColumn;
                info.includeLine = pick->includeLine;
            }
        }
    }

    bool VisitFunctionDecl(FunctionDecl* decl) {
        const FunctionTemplateDecl* tmpl = decl->getPrimaryTemplate();
        const TemplateArgumentList* args = decl->getTemplateSpecializationArgs();
        if (tmpl == nullptr || args == nullptr || !ours(tmpl->getLocation())) return true;
        TemplateInstantiationInfo info;
        info.type = argumentText(decl);
        info.kind = kindOf(decl->getTemplateSpecializationKind());
        info.complete = decl->isDefined();
        info.depth = depthOf(args->asArray());
        info.codeBytes = codeOfFunction(decl);
        record(tmpl->getQualifiedNameAsString(), TemplateInfo::Kind::Function, tmpl->getLocation(), tmpl->getSourceRange(),
               decl->getPointOfInstantiation().isValid() ? decl->getPointOfInstantiation() : decl->getLocation(), std::move(info));
        return true;
    }

private:
    // Whether a template declared at `declared` is one of the project's: asked first, so nothing is worked out for
    // the standard library's thousands of specializations. The answer is kept per file.
    bool ours(SourceLocation declared) {
        const FileID file = sm_.getFileID(sm_.getExpansionLoc(declared));
        const auto cached = ours_.find(file);
        if (cached != ours_.end()) {
            return cached->second;
        }
        const bool under = isUnder(normalized(sm_.getFilename(sm_.getExpansionLoc(declared)).str()), under_);
        ours_.emplace(file, under);
        return under;
    }

    // The bytes of the COMDAT the object file holds for `decl`'s symbol; 0 when there is none.
    std::size_t codeOf(GlobalDecl decl) {
        if (comdats_ == nullptr) {
            return 0;
        }
        if (mangler_ == nullptr) {
            mangler_.reset(context_.createMangleContext());
        }
        std::string name;
        llvm::raw_string_ostream stream(name);
        mangler_->mangleName(decl, stream);
        stream.flush();
        const auto found = comdats_->find(name);
        return found == comdats_->end() ? 0 : found->second;
    }

    // Every member function of an instantiated class, constructors and destructors in the forms MSVC emits
    // (the base-object destructor `??1` and the deleting one `??_G`, each its own COMDAT).
    std::size_t codeOfMembers(const CXXRecordDecl* decl) {
        if (comdats_ == nullptr) {
            return 0;
        }
        std::size_t total = 0;
        for (const CXXMethodDecl* method : decl->methods()) {
            if (method->isDeleted() || method->isPureVirtual()) {
                continue;
            }
            total += codeOfFunction(method);
        }
        return total;
    }

    // One function's code. A constructor or destructor has no single symbol and clang refuses a plain GlobalDecl for
    // one, so each is asked for in the forms MSVC emits (the base-object destructor `??1` and the deleting one
    // `??_G`; Dtor_Complete is the vbase form `??_D`). Nothing is built without an object file to look in.
    std::size_t codeOfFunction(const FunctionDecl* fn) {
        if (comdats_ == nullptr) {
            return 0;
        }
        if (const auto* ctor = dyn_cast<CXXConstructorDecl>(fn)) {
            return codeOf(GlobalDecl(ctor, Ctor_Complete));
        }
        if (const auto* dtor = dyn_cast<CXXDestructorDecl>(fn)) {
            return codeOf(GlobalDecl(dtor, Dtor_Base)) + codeOf(GlobalDecl(dtor, Dtor_Deleting));
        }
        return codeOf(GlobalDecl(fn));
    }

    struct Use {
        std::string file;
        std::size_t line = 0, column = 0, endLine = 0, endColumn = 0, includeLine = 0;
    };

    // The line of the main file whose #include (directly or through other headers) brought `at`'s file in; 0 for the main file.
    std::size_t includeLineOf(SourceLocation at) const {
        const FileID main = sm_.getMainFileID();
        FileID file = sm_.getFileID(at);
        for (int guard = 0; guard < 256 && file.isValid() && file != main; ++guard) {
            const SourceLocation includedAt = sm_.getIncludeLoc(file);
            if (includedAt.isInvalid()) return 0;
            if (sm_.getFileID(includedAt) == main) return sm_.getSpellingLineNumber(includedAt);
            file = sm_.getFileID(includedAt);
        }
        return 0;
    }

    // Nesting of the type arguments that are themselves template specializations; packs are looked into.
    std::size_t depthOf(llvm::ArrayRef<TemplateArgument> args, int guard = 0) const {
        std::size_t deepest = 0;
        if (guard > 64) {
            return 0;
        }
        for (const TemplateArgument& arg : args) {
            if (arg.getKind() == TemplateArgument::Pack) {
                deepest = std::max(deepest, depthOf(arg.pack_elements(), guard + 1));
            } else if (arg.getKind() == TemplateArgument::Type) {
                const auto* spec = dyn_cast_or_null<ClassTemplateSpecializationDecl>(arg.getAsType()->getAsCXXRecordDecl());
                const std::size_t inner = spec != nullptr ? depthOf(spec->getTemplateArgs().asArray(), guard + 1) : 0;
                deepest = std::max(deepest, (spec != nullptr ? std::size_t(1) : std::size_t(0)) + inner);
            }
        }
        return deepest + (guard == 0 ? 1 : 0);
    }

    // "<int>" for a function specialization's arguments, as the instantiation lists them.
    std::string argumentText(const FunctionDecl* decl) {
        std::string text;
        llvm::raw_string_ostream stream(text);
        printTemplateArgumentList(stream, decl->getTemplateSpecializationArgs()->asArray(), policy_);
        stream.flush();
        return text;
    }

    void noteUse(const std::string& key, SourceRange range) {
        if (range.isInvalid()) return;
        const CharSourceRange written = sm_.getExpansionRange(range);
        const SourceLocation begin = written.getBegin();
        const SourceLocation end = written.isTokenRange()
            ? Lexer::getLocForEndOfToken(written.getEnd(), 0, sm_, context_.getLangOpts()) : written.getEnd();
        if (begin.isInvalid() || end.isInvalid() || sm_.getFileID(begin) != sm_.getFileID(end)) return;
        Use use;
        use.file = normalized(sm_.getFilename(begin).str());
        use.line = sm_.getExpansionLineNumber(begin);
        use.column = sm_.getExpansionColumnNumber(begin);
        use.endLine = sm_.getExpansionLineNumber(end);
        use.endColumn = sm_.getExpansionColumnNumber(end);
        use.includeLine = includeLineOf(begin);
        uses_[key].push_back(std::move(use));
    }

    void record(const std::string& name, TemplateInfo::Kind kind, SourceLocation declared, SourceRange declaredRange,
                SourceLocation needed, TemplateInstantiationInfo info) {
        const SourceLocation declaredBegin = declaredRange.getBegin();
        const SourceLocation declaredEnd = declaredRange.getEnd();
        const SourceLocation declaredAt = sm_.getExpansionLoc(declared);
        const std::string declaredFile = normalized(sm_.getFilename(declaredAt).str());
        if (!isUnder(declaredFile, under_)) return;

        const SourceLocation neededAt = sm_.getExpansionLoc(needed);
        info.file = neededAt.isValid() ? normalized(sm_.getFilename(neededAt).str()) : declaredFile;
        info.line = neededAt.isValid() ? sm_.getSpellingLineNumber(neededAt) : 0;
        info.includeLine = neededAt.isValid() ? includeLineOf(neededAt) : 0;

        const std::string key = (kind == TemplateInfo::Kind::Class ? "c:" : "f:") + name;
        auto found = index_.find(key);
        if (found == index_.end()) {
            TemplateInfo entry;
            entry.name = name;
            entry.kind = kind;
            entry.file = declaredFile;
            // The declaration's first line (its `template <...>`), not the line the name is on.
            const SourceLocation beginAt = sm_.getExpansionLoc(declaredBegin);
            entry.line = sm_.getSpellingLineNumber(
                beginAt.isValid() && sm_.getFileID(beginAt) == sm_.getFileID(declaredAt) ? beginAt : declaredAt);
            // Only when the end is in the same file (a macro-expanded template can end elsewhere).
            const SourceLocation endAt = sm_.getExpansionLoc(declaredEnd);
            entry.endLine = endAt.isValid() && sm_.getFileID(endAt) == sm_.getFileID(declaredAt)
                                ? sm_.getSpellingLineNumber(endAt) : entry.line;
            if (entry.endLine < entry.line) entry.endLine = entry.line;
            found = index_.emplace(key, out_.templates.size()).first;
            out_.templates.push_back(std::move(entry));
        }
        TemplateInfo& entry = out_.templates[found->second];
        auto same = std::find_if(entry.instantiations.begin(), entry.instantiations.end(),
                                 [&](const TemplateInstantiationInfo& other) { return other.type == info.type; });
        if (same == entry.instantiations.end()) entry.instantiations.push_back(std::move(info));
        else if (info.complete && !same->complete) {
            same->complete = true;
            same->sizeBytes = info.sizeBytes;
            same->alignBytes = info.alignBytes;
            same->fieldCount = info.fieldCount;
            same->methodCount = info.methodCount;
            same->codeBytes = info.codeBytes;
        }
    }

    ASTContext& context_;
    SourceManager& sm_;
    std::string under_;
    const CodeComdats* comdats_;
    TemplateAnalysis& out_;
    std::unique_ptr<MangleContext> mangler_;
    PrintingPolicy policy_{ LangOptions() };
    std::map<FileID, bool> ours_;   // file -> under the project folder
    std::map<std::string, std::size_t> index_;
    std::map<std::string, std::vector<Use>> uses_;  // "c:name\ntype" / "f:name\n<args>" -> where written
};

class Consumer : public ASTConsumer {
public:
    Consumer(const std::string& declaredUnder, const CodeComdats* comdats, TemplateAnalysis& out)
        : declaredUnder_(declaredUnder), comdats_(comdats), out_(out) {}

    void HandleTranslationUnit(ASTContext& context) override {
        Visitor visitor(context, declaredUnder_, comdats_, out_);
        visitor.TraverseDecl(context.getTranslationUnitDecl());
        visitor.attachUses();
    }

private:
    std::string declaredUnder_;
    const CodeComdats* comdats_;
    TemplateAnalysis& out_;
};

class TemplateAction : public ASTFrontendAction {
public:
    TemplateAction(const std::string& declaredUnder, const CodeComdats* comdats, TemplateAnalysis& out)
        : declaredUnder_(declaredUnder), comdats_(comdats), out_(out) {}

protected:
    std::unique_ptr<ASTConsumer> CreateASTConsumer(CompilerInstance&, StringRef) override {
        return std::make_unique<Consumer>(declaredUnder_, comdats_, out_);
    }

private:
    std::string declaredUnder_;
    const CodeComdats* comdats_;
    TemplateAnalysis& out_;
};

}  // namespace

TemplateAnalysis analyzeTemplates(const std::string& content, const std::string& path, const std::vector<std::string>& args,
                                  const std::string& declaredUnder, const std::string& objectFile) {
    TemplateAnalysis result;
    CodeComdats comdats;
    result.codeSizesKnown = !objectFile.empty() && readCodeComdats(objectFile, comdats);
    result.ok = runAnalysisTool(std::make_unique<TemplateAction>(declaredUnder, result.codeSizesKnown ? &comdats : nullptr, result),
                                content, path, args);
    return result;
}

}  // namespace cpptools_analysis
