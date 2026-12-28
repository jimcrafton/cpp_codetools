#pragma once

// libclang -> cpptools conversions shared by the parser and the delegate-binding checker. Internal:
// pulls in clang-c, which no public cpptools header does.

#include <clang-c/Index.h>

#include <string>
#include <vector>

#include "cpptools/diagnostic.h"
#include "cpptools/symbol.h"

namespace cpptools::detail {

inline std::string toStdString(CXString clangString) {
    const char* text = clang_getCString(clangString);
    std::string result = text ? text : "";
    clang_disposeString(clangString);
    return result;
}

inline SourceLocation toSourceLocation(CXSourceLocation location) {
    CXFile file = nullptr;
    unsigned line = 0;
    unsigned column = 0;
    unsigned offset = 0;
    clang_getSpellingLocation(location, &file, &line, &column, &offset);

    SourceLocation result;
    result.file = file ? toStdString(clang_getFileName(file)) : std::string();
    result.line = line;
    result.column = column;
    result.offset = offset;
    return result;
}

inline Severity toSeverity(CXDiagnosticSeverity severity) {
    switch (severity) {
        case CXDiagnostic_Note: return Severity::Note;
        case CXDiagnostic_Warning: return Severity::Warning;
        case CXDiagnostic_Error: return Severity::Error;
        case CXDiagnostic_Fatal: return Severity::Fatal;
        default: return Severity::Note;
    }
}

// The diagnostic's hints, when it has some and all are in the main file.
inline void addFix(CXDiagnostic diagnostic, std::vector<std::vector<FixItHint>>& fixes) {
    std::vector<FixItHint> hints;
    for (unsigned i = 0; i < clang_getDiagnosticNumFixIts(diagnostic); ++i) {
        CXSourceRange range = clang_getNullRange();
        FixItHint hint;
        hint.text = toStdString(clang_getDiagnosticFixIt(diagnostic, i, &range));
        if (clang_Location_isFromMainFile(clang_getRangeStart(range)) == 0) {
            return;
        }
        hint.offset = toSourceLocation(clang_getRangeStart(range)).offset;
        hint.endOffset = toSourceLocation(clang_getRangeEnd(range)).offset;
        if (hint.endOffset < hint.offset) {
            return;
        }
        hints.push_back(std::move(hint));
    }
    if (!hints.empty()) {
        fixes.push_back(std::move(hints));
    }
}

inline std::vector<Diagnostic> collectDiagnostics(CXTranslationUnit tu) {
    std::vector<Diagnostic> diagnostics;
    unsigned count = clang_getNumDiagnostics(tu);
    diagnostics.reserve(count);

    for (unsigned i = 0; i < count; ++i) {
        CXDiagnostic diagnostic = clang_getDiagnostic(tu, i);

        Diagnostic entry;
        entry.severity = toSeverity(clang_getDiagnosticSeverity(diagnostic));
        entry.message = toStdString(clang_getDiagnosticSpelling(diagnostic));
        entry.location = toSourceLocation(clang_getDiagnosticLocation(diagnostic));
        entry.category = toStdString(clang_getDiagnosticCategoryText(diagnostic));
        entry.fromMainFile = clang_Location_isFromMainFile(clang_getDiagnosticLocation(diagnostic)) != 0;
        entry.option = toStdString(clang_getDiagnosticOption(diagnostic, nullptr));
        addFix(diagnostic, entry.fixes);
        CXDiagnosticSet notes = clang_getChildDiagnostics(diagnostic);   // not ours to dispose of
        for (unsigned n = 0; n < clang_getNumDiagnosticsInSet(notes); ++n) {
            addFix(clang_getDiagnosticInSet(notes, n), entry.fixes);
        }
        if (clang_getDiagnosticNumRanges(diagnostic) > 0) {
            entry.rangeEndOffset = toSourceLocation(clang_getRangeEnd(clang_getDiagnosticRange(diagnostic, 0))).offset;
        }
        diagnostics.push_back(std::move(entry));

        clang_disposeDiagnostic(diagnostic);
    }

    return diagnostics;
}

// A function or method as a caller sees it: "static bool close(int code) const".
inline std::string functionSignature(CXCursor cursor) {
    const CXCursorKind kind = clang_getCursorKind(cursor);
    std::string signature;
    if (kind == CXCursor_CXXMethod && clang_CXXMethod_isStatic(cursor) != 0) {
        signature += "static ";
    }
    if (kind != CXCursor_Constructor && kind != CXCursor_Destructor && kind != CXCursor_ConversionFunction) {
        signature += toStdString(clang_getTypeSpelling(clang_getCursorResultType(cursor))) + " ";
    }
    signature += toStdString(clang_getCursorDisplayName(cursor));
    if (kind == CXCursor_CXXMethod && clang_CXXMethod_isConst(cursor) != 0) {
        signature += " const";
    }
    return signature;
}

} // namespace cpptools::detail
