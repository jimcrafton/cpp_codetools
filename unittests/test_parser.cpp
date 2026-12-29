#include "cpptools/parser.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

namespace fs = std::filesystem;
using cpptools::Parser;
using cpptools::Severity;
using cpptools::Symbol;
using cpptools::SymbolKind;

const Symbol* findChild(const std::vector<Symbol>& symbols, const std::string& name) {
    for (const Symbol& symbol : symbols) {
        if (symbol.name == name) {
            return &symbol;
        }
    }
    return nullptr;
}

} // namespace

TEST(ParserTest, DetectsNamespace) {
    Parser parser;
    auto result = parser.parseBuffer("test.cpp", "namespace outer { }\n");

    const Symbol* outer = findChild(result.symbols, "outer");
    ASSERT_NE(outer, nullptr);
    EXPECT_EQ(outer->kind, SymbolKind::Namespace);
    EXPECT_EQ(outer->location.line, 1u);
}

TEST(ParserTest, DetectsClassAndStruct) {
    Parser parser;
    auto result = parser.parseBuffer("test.cpp", "class MyClass {};\nstruct MyStruct {};\n");

    const Symbol* cls = findChild(result.symbols, "MyClass");
    ASSERT_NE(cls, nullptr);
    EXPECT_EQ(cls->kind, SymbolKind::Class);

    const Symbol* strct = findChild(result.symbols, "MyStruct");
    ASSERT_NE(strct, nullptr);
    EXPECT_EQ(strct->kind, SymbolKind::Struct);
}

TEST(ParserTest, DetectsEnum) {
    Parser parser;
    auto result = parser.parseBuffer("test.cpp", "enum Color { Red, Green, Blue };\n");

    const Symbol* color = findChild(result.symbols, "Color");
    ASSERT_NE(color, nullptr);
    EXPECT_EQ(color->kind, SymbolKind::Enum);
}

TEST(ParserTest, DetectsFreeFunction) {
    Parser parser;
    auto result = parser.parseBuffer("test.cpp", "int add(int a, int b) { return a + b; }\n");

    const Symbol* fn = findChild(result.symbols, "add");
    ASSERT_NE(fn, nullptr);
    EXPECT_EQ(fn->kind, SymbolKind::Function);
}

TEST(ParserTest, DetectsTypedef) {
    Parser parser;
    auto result = parser.parseBuffer("test.cpp", "typedef int MyInt;\n");

    const Symbol* alias = findChild(result.symbols, "MyInt");
    ASSERT_NE(alias, nullptr);
    EXPECT_EQ(alias->kind, SymbolKind::Typedef);
}

TEST(ParserTest, NestingProducesTree) {
    Parser parser;
    auto result = parser.parseBuffer("test.cpp",
        "namespace outer {\n"
        "class Widget {\n"
        "public:\n"
        "    void draw();\n"
        "    int width;\n"
        "};\n"
        "}\n");

    const Symbol* outer = findChild(result.symbols, "outer");
    ASSERT_NE(outer, nullptr);
    EXPECT_EQ(outer->kind, SymbolKind::Namespace);

    const Symbol* widget = findChild(outer->children, "Widget");
    ASSERT_NE(widget, nullptr);
    EXPECT_EQ(widget->kind, SymbolKind::Class);

    const Symbol* draw = findChild(widget->children, "draw");
    ASSERT_NE(draw, nullptr);
    EXPECT_EQ(draw->kind, SymbolKind::Method);

    const Symbol* width = findChild(widget->children, "width");
    ASSERT_NE(width, nullptr);
    EXPECT_EQ(width->kind, SymbolKind::Field);
}

TEST(ParserTest, SymbolsFromIncludeAreExcluded) {
    std::filesystem::path tempDir = std::filesystem::temp_directory_path();
    std::filesystem::path headerPath = tempDir / "cpptools_test_include.h";

    {
        std::ofstream header(headerPath);
        header << "struct FromInclude { int value; };\n";
    }

    std::string headerPathForInclude = headerPath.string();
    // #include wants forward slashes even on Windows.
    for (char& c : headerPathForInclude) {
        if (c == '\\') {
            c = '/';
        }
    }

    std::string content = "#include \"" + headerPathForInclude + "\"\n"
                           "struct FromMain { int value; };\n";

    Parser parser;
    auto result = parser.parseBuffer("test.cpp", content);

    std::filesystem::remove(headerPath);

    EXPECT_EQ(findChild(result.symbols, "FromInclude"), nullptr);
    EXPECT_NE(findChild(result.symbols, "FromMain"), nullptr);
}

TEST(ParserTest, InvalidCodeProducesErrorDiagnostic) {
    Parser parser;
    auto result = parser.parseBuffer("test.cpp", "this is not valid c++ +++ ;;;\n");

    bool hasError = false;
    for (const cpptools::Diagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.severity == Severity::Error || diagnostic.severity == Severity::Fatal) {
            hasError = true;
            break;
        }
    }
    EXPECT_TRUE(hasError);
}

TEST(ParserTest, ParseFileReadsFromDisk) {
    std::filesystem::path tempDir = std::filesystem::temp_directory_path();
    std::filesystem::path filePath = tempDir / "cpptools_test_parsefile.cpp";

    {
        std::ofstream file(filePath);
        file << "void fromDisk() {}\n";
    }

    Parser parser;
    auto result = parser.parseFile(filePath.string());

    std::filesystem::remove(filePath);

    EXPECT_NE(findChild(result.symbols, "fromDisk"), nullptr);
}

const cpptools::Diagnostic* findDiagnostic(const cpptools::ParseResult& result, const std::string& messagePart) {
    for (const cpptools::Diagnostic& diagnostic : result.diagnostics) {
        if (diagnostic.message.find(messagePart) != std::string::npos) {
            return &diagnostic;
        }
    }
    return nullptr;
}

TEST(ParserTest, DiagnosticsCarryByteOffsetCategoryAndWhetherTheyAreInTheMainFile) {
    Parser parser;
    const std::string code = "int ok = 1;\nint x = ;\n";
    auto result = parser.parseBuffer("test.cpp", code);

    const cpptools::Diagnostic* expression = findDiagnostic(result, "expected expression");
    ASSERT_NE(expression, nullptr);
    EXPECT_EQ(expression->category, "Parse Issue");
    EXPECT_TRUE(expression->fromMainFile);
    EXPECT_EQ(expression->location.offset, code.find(';', 12));   // the ';' where an expression was wanted
    EXPECT_EQ(expression->location.line, 2u);
    EXPECT_EQ(expression->location.column, 9u);
}

TEST(ParserTest, SemanticAndPreprocessorProblemsHaveTheirOwnCategories) {
    Parser parser;
    auto result = parser.parseBuffer("test.cpp", "#include <nope_missing_header.h>\nint main() { foo(); }\n");

    const cpptools::Diagnostic* include = findDiagnostic(result, "file not found");
    ASSERT_NE(include, nullptr);
    EXPECT_EQ(include->category, "Lexical or Preprocessor Issue");
    EXPECT_GT(include->rangeEndOffset, include->location.offset) << "the diagnostic covers the header name";
    const cpptools::Diagnostic* undeclared = findDiagnostic(result, "undeclared identifier 'foo'");
    ASSERT_NE(undeclared, nullptr);
    EXPECT_EQ(undeclared->category, "Semantic Issue");
}

TEST(ParserTest, AMissingIncludeDoesNotHideTheSyntaxErrorsAfterIt) {
    // Without KeepGoing a missing header is fatal and everything after it goes unreported.
    Parser parser;
    auto result = parser.parseBuffer("test.cpp", "#include <nope_missing_header.h>\nint x = ;\n");
    const cpptools::Diagnostic* expression = findDiagnostic(result, "expected expression");
    ASSERT_NE(expression, nullptr);
    EXPECT_EQ(expression->category, "Parse Issue");
}

TEST(ParserTest, SymbolsCarryTheirByteOffset) {
    Parser parser;
    const std::string code = "int a;\nvoid f();\n";
    auto result = parser.parseBuffer("test.cpp", code);
    const Symbol* f = findChild(result.symbols, "f");
    ASSERT_NE(f, nullptr);
    EXPECT_EQ(f->location.offset, code.find("f()"));
}

TEST(ParserTest, ExtraTokensAfterAnIncludeAreAPreprocessorWarning) {
    Parser parser;
    const std::string code = "#include <nope.h> zsd;klfjsl;dl\nint a;\n";
    auto result = parser.parseBuffer("test.cpp", code);
    const cpptools::Diagnostic* extra = findDiagnostic(result, "extra tokens at end of #include");
    ASSERT_NE(extra, nullptr);
    EXPECT_EQ(extra->severity, Severity::Warning);
    EXPECT_EQ(extra->category, "Lexical or Preprocessor Issue");
    EXPECT_EQ(extra->location.offset, code.find("zsd"));   // reported at the first extra token
}

// ---- Session: a kept translation unit, reparsed ------------------------------------------------

namespace {
long errorCount(const cpptools::ParseResult& result) {
    return std::count_if(result.diagnostics.begin(), result.diagnostics.end(), [](const cpptools::Diagnostic& d) {
        return d.severity == Severity::Error || d.severity == Severity::Fatal;
    });
}
} // namespace

TEST(SessionTest, TheFirstUpdateParsesAndTheNextOnesReparseWithTheNewContent) {
    cpptools::Session session;
    auto first = session.update("session.cpp", "int x = ;\n");
    EXPECT_GT(errorCount(first), 0);
    EXPECT_EQ(session.parseCount(), 1u);
    EXPECT_EQ(session.reparseCount(), 0u);

    auto second = session.update("session.cpp", "int x = 1;\nvoid later();\n");
    EXPECT_EQ(errorCount(second), 0) << "the new content, not the old";
    EXPECT_NE(findChild(second.symbols, "later"), nullptr);
    EXPECT_EQ(session.parseCount(), 1u);
    EXPECT_EQ(session.reparseCount(), 1u);

    auto third = session.update("session.cpp", "void changed();\n");
    EXPECT_EQ(findChild(third.symbols, "later"), nullptr);
    EXPECT_NE(findChild(third.symbols, "changed"), nullptr);
    EXPECT_EQ(session.reparseCount(), 2u);
}

TEST(SessionTest, ADifferentFileOrDifferentFlagsStartOver) {
    cpptools::Session session;
    session.update("a.cpp", "int a;\n");
    session.update("a.cpp", "int a2;\n");
    EXPECT_EQ(session.parseCount(), 1u);

    session.update("b.cpp", "int b;\n");
    EXPECT_EQ(session.parseCount(), 2u) << "another file";

    session.update("b.cpp", "int b;\n", { "-std=c++20", "-xc++" });
    EXPECT_EQ(session.parseCount(), 3u) << "other flags";
    session.update("b.cpp", "int b2;\n", { "-std=c++20", "-xc++" });
    EXPECT_EQ(session.parseCount(), 3u);
    EXPECT_EQ(session.reparseCount(), 2u);
}

TEST(SessionTest, AnEditInThePreambleIsStillReflected) {
    cpptools::Session session;
    session.update("preamble.cpp", "#include <vector>\nstd::vector<int> v;\n");
    // The includes are the part libclang caches - change them and the answer must change too.
    auto broken = session.update("preamble.cpp", "#include <no_such_header_at_all.h>\nint x;\n");
    EXPECT_NE(findDiagnostic(broken, "file not found"), nullptr);
    auto fixed = session.update("preamble.cpp", "#include <vector>\nstd::vector<int> v;\n");
    EXPECT_EQ(findDiagnostic(fixed, "file not found"), nullptr);
    EXPECT_EQ(errorCount(fixed), 0);
}

TEST(SessionTest, ReparsingAFileWithHeavyIncludesIsMuchFasterThanTheFirstParse) {
    using clock = std::chrono::steady_clock;
    const std::string includes =
        "#include <vector>\n#include <string>\n#include <map>\n#include <unordered_map>\n#include <algorithm>\n"
        "#include <functional>\n#include <memory>\n#include <sstream>\n#include <regex>\n#include <filesystem>\n";
    // libclang reuses a preamble only for a main file that exists on disk (it validates it against the file).
    const fs::path file = fs::temp_directory_path() / "cpptools_session_heavy.cpp";
    {
        std::ofstream out(file);
        out << includes;
    }
    cpptools::Session session;
    auto milliseconds = [](clock::time_point from) {
        return std::chrono::duration<double, std::milli>(clock::now() - from).count();
    };

    auto start = clock::now();
    auto first = session.update(file.string(), includes + "int f() { return 1; }\n");
    const double firstMs = milliseconds(start);
    if (errorCount(first) > 0 || firstMs < 40.0) {
        std::error_code ignored;
        fs::remove(file, ignored);
        GTEST_SKIP() << "the standard headers weren't found or parsed too fast to compare (" << firstMs << " ms)";
    }

    double bestReparse = 1e9;
    std::string sequence;
    for (int i = 0; i < 4; ++i) {
        start = clock::now();
        auto again = session.update(file.string(), includes + "int f() { return " + std::to_string(i) + "; }\nint g" + std::to_string(i) + ";\n");
        const double ms = milliseconds(start);
        bestReparse = std::min(bestReparse, ms);
        sequence += " " + std::to_string(static_cast<int>(ms));
        EXPECT_EQ(errorCount(again), 0);
    }
    std::error_code ignored;
    fs::remove(file, ignored);
    std::printf("heavy includes: first parse %.0f ms, reparses (ms):%s\n", firstMs, sequence.c_str());
    EXPECT_LT(bestReparse, firstMs * 0.5) << "the preamble (the includes) should be reused";
}

// ---- Session::findOccurrences: what a rename would replace -------------------------------------

TEST(SessionOccurrencesTest, FindsAVariableDeclarationAndEveryUseOfIt) {
    cpptools::Session session;
    const std::string code = "int count = 0;\nvoid f() { count = count + 1; }\n";
    session.update("occ.cpp", code);

    auto occurrences = session.findOccurrences(code.find("count"));   // the declaration
    ASSERT_EQ(occurrences.size(), 3u);
    std::size_t at = 0;
    for (const cpptools::Occurrence& occurrence : occurrences) {
        at = code.find("count", at);
        ASSERT_NE(at, std::string::npos);
        EXPECT_EQ(occurrence.offset, at);
        EXPECT_EQ(occurrence.length, 5u);
        at += 5;
    }
}

TEST(SessionOccurrencesTest, StartingFromAUseFindsTheDeclarationAndEveryOtherUse) {
    cpptools::Session session;
    const std::string code = "int count = 0;\nvoid f() { count = count + 1; }\n";
    session.update("occ.cpp", code);

    const std::size_t secondUse = code.find("count", code.find("count = ") + 1);
    auto occurrences = session.findOccurrences(secondUse);
    EXPECT_EQ(occurrences.size(), 3u);
}

TEST(SessionOccurrencesTest, FindsAFunctionsDeclarationDefinitionAndCallSite) {
    cpptools::Session session;
    const std::string code = "void greet();\nvoid greet() { }\nint main() { greet(); return 0; }\n";
    session.update("occ.cpp", code);

    auto occurrences = session.findOccurrences(code.find("greet"));
    ASSERT_EQ(occurrences.size(), 3u);
    for (const cpptools::Occurrence& occurrence : occurrences) {
        EXPECT_EQ(code.substr(occurrence.offset, occurrence.length), "greet");
    }
}

TEST(SessionOccurrencesTest, FindsAFieldFromItsMemberAccessUse) {
    cpptools::Session session;
    const std::string code = "struct Widget { int width; };\nvoid f(Widget& w) { w.width = w.width + 1; }\n";
    session.update("occ.cpp", code);

    auto occurrences = session.findOccurrences(code.find("width", code.find("w.") + 2));
    ASSERT_EQ(occurrences.size(), 3u);   // the field itself and both member accesses
}

TEST(SessionOccurrencesTest, EmptyWhenTheOffsetIsNotOnARenamableSymbol) {
    cpptools::Session session;
    const std::string code = "int count = 0;\n";
    session.update("occ.cpp", code);

    EXPECT_TRUE(session.findOccurrences(code.find('=')).empty());
    EXPECT_TRUE(session.findOccurrences(code.find(';')).empty());
}

TEST(SessionOccurrencesTest, DoesNotMatchAnUnrelatedIdentifierWithTheSameSpelling) {
    cpptools::Session session;
    const std::string code = "int count = 0;\nint recount = count;\n";
    session.update("occ.cpp", code);

    auto occurrences = session.findOccurrences(code.find("count"));
    for (const cpptools::Occurrence& occurrence : occurrences) {
        EXPECT_EQ(code.substr(occurrence.offset, occurrence.length), "count");
        EXPECT_NE(code.substr(occurrence.offset > 0 ? occurrence.offset - 2 : 0, 2), "re");
    }
    EXPECT_EQ(occurrences.size(), 2u);   // the declaration and the read in "= count", not "recount"
}

// ---- Session::renameConflict: a rename onto a name already taken -------------------------------

TEST(SessionRenameConflictTest, RenamingAMethodOntoAnotherMembersNameIsAClash) {
    cpptools::Session session;
    const std::string code = "struct C { int onA() { return 0; } int onB() { return 1; } int f; };\n";
    session.update("rc.cpp", code);
    const std::size_t onB = code.find("onB");
    EXPECT_NE(session.renameConflict(onB, "f").find("already exists"), std::string::npos) << "a field with that name";
    EXPECT_EQ(session.renameConflict(onB, "onC"), "");
    EXPECT_EQ(session.renameConflict(onB, "onB"), "") << "renaming to its own name is no clash";
}

TEST(SessionRenameConflictTest, MethodsMayShareANameAsOverloads) {
    cpptools::Session session;
    const std::string code = "struct C { int a(int); int b(); };\n";
    session.update("rc.cpp", code);
    EXPECT_EQ(session.renameConflict(code.find("b()"), "a"), "");
}

TEST(SessionRenameConflictTest, AFunctionTakingAFieldsNameIsAClashAndTheMessageNamesTheClass) {
    cpptools::Session session;
    const std::string code = "struct Widget { int width; int g(); };\n";
    session.update("rc.cpp", code);
    const std::string message = session.renameConflict(code.find("g()"), "width");
    EXPECT_NE(message.find("Widget"), std::string::npos) << message;
}

TEST(SessionRenameConflictTest, GlobalsClashWithOtherGlobals) {
    cpptools::Session session;
    const std::string code = "int count = 0;\nint total = 0;\n";
    session.update("rc.cpp", code);
    EXPECT_NE(session.renameConflict(code.find("total"), "count"), "");
    EXPECT_EQ(session.renameConflict(code.find("total"), "sum"), "");
}

TEST(SessionRenameConflictTest, ANameThatIsNotAnIdentifierIsRefused) {
    cpptools::Session session;
    const std::string code = "int count = 0;\n";
    session.update("rc.cpp", code);
    EXPECT_NE(session.renameConflict(code.find("count"), ""), "");
    EXPECT_NE(session.renameConflict(code.find("count"), "a b"), "");
    EXPECT_NE(session.renameConflict(code.find("count"), "9lives"), "");
    EXPECT_EQ(session.renameConflict(code.find("count"), "_ok9"), "");
}

TEST(SessionRenameConflictTest, KeywordsAreRefused) {
    cpptools::Session session;
    const std::string code = "int count = 0;\n";
    session.update("rc.cpp", code);
    EXPECT_NE(session.renameConflict(code.find("count"), "class").find("keyword"), std::string::npos);
    EXPECT_NE(session.renameConflict(code.find("count"), "and"), "") << "alternative tokens are keywords too";
    EXPECT_EQ(session.renameConflict(code.find("count"), "override"), "") << "contextual keywords are fine";
}

TEST(SessionRenameConflictTest, AnOverloadWithTheSameParametersIsAClash) {
    cpptools::Session session;
    const std::string code = "struct C { void a(int); void b(int); void c(double); void d(int) const; };\n";
    session.update("rc.cpp", code);
    EXPECT_NE(session.renameConflict(code.find("b(int)"), "a").find("same parameters"), std::string::npos);
    EXPECT_EQ(session.renameConflict(code.find("c(double)"), "a"), "");
    EXPECT_EQ(session.renameConflict(code.find("d(int)"), "a"), "") << "const differs";
}

TEST(SessionRenameConflictTest, AMemberCantTakeTheClassName) {
    cpptools::Session session;
    const std::string code = "struct Widget { int size; };\n";
    session.update("rc.cpp", code);
    EXPECT_NE(session.renameConflict(code.find("size"), "Widget"), "");
}

TEST(SessionRenameConflictTest, ALocalClashesWithAnotherLocalInTheSameBlock) {
    cpptools::Session session;
    const std::string code = "int f() { int a = 1; int b = 2; return a + b; }\n";
    session.update("rc.cpp", code);
    EXPECT_NE(session.renameConflict(code.find("b ="), "a").find("already declared"), std::string::npos);
    EXPECT_EQ(session.renameConflict(code.find("b ="), "c"), "");
}

TEST(SessionRenameConflictTest, ALocalInTheFunctionBodyClashesWithAParameter) {
    cpptools::Session session;
    const std::string code = "int f(int n) { int k = n; return k; }\n";
    session.update("rc.cpp", code);
    EXPECT_NE(session.renameConflict(code.find("k ="), "n"), "");
    EXPECT_NE(session.renameConflict(code.find("n)"), "k"), "");
}

TEST(SessionRenameConflictTest, LocalsInSiblingBlocksMayShareAName) {
    cpptools::Session session;
    const std::string code = "void f(bool c) { if (c) { int a = 1; (void)a; } else { int b = 2; (void)b; } }\n";
    session.update("rc.cpp", code);
    EXPECT_EQ(session.renameConflict(code.find("b ="), "a"), "");
}

TEST(SessionRenameConflictTest, ARenameThatWouldHideAnOuterNameItsScopeUsesIsAClash) {
    cpptools::Session session;
    const std::string code = "int total = 0;\nint f() { int x = 1; return x + total; }\n";
    session.update("rc.cpp", code);
    EXPECT_NE(session.renameConflict(code.find("x ="), "total").find("hidden"), std::string::npos);
}

TEST(SessionRenameConflictTest, AQualifiedUseIsNotHidden) {
    cpptools::Session session;
    const std::string code = "struct P { int total; };\nint f(P p) { int x = 1; return x + p.total; }\n";
    session.update("rc.cpp", code);
    EXPECT_EQ(session.renameConflict(code.find("x ="), "total"), "");
}

TEST(SessionRenameConflictTest, ANestedDeclarationThatWouldHideTheRenamedLocalIsAClash) {
    cpptools::Session session;
    const std::string code = "int f() { int x = 1; { int y = 2; x += y; } return x; }\n";
    session.update("rc.cpp", code);
    EXPECT_NE(session.renameConflict(code.find("x ="), "y").find("would hide"), std::string::npos);
}

TEST(SessionRenameConflictTest, AnUnusedOuterNameMayBeShadowed) {
    cpptools::Session session;
    const std::string code = "int f() { int y = 0; { int x = 1; return x; } }\n";
    session.update("rc.cpp", code);
    EXPECT_EQ(session.renameConflict(code.find("x ="), "y"), "");
}

TEST(SessionRenameConflictTest, NothingToSayWhenTheOffsetIsNotOnASymbol) {
    cpptools::Session session;
    const std::string code = "int count = 0;\n";
    session.update("rc.cpp", code);
    EXPECT_EQ(session.renameConflict(code.find('='), "count2"), "");
}

TEST(SessionOutlineTest, ListsWhatTheFileDeclaresByItsScope) {
    cpptools::Session session;
    const std::string code =
        "namespace geometry {\n"
        "class Shape { public: Shape(); int area() const; int size_ = 0; };\n"
        "enum class Color { Red };\n"
        "template <typename T> T twice(T v) { T local = v; return local + v; }\n"
        "using Alias = int;\n"
        "}\n"
        "int geometry::Shape::area() const { int unused = 1; return size_; }\n"
        "namespace { int hidden = 0; }\n"
        "extern \"C\" { void plain(); }\n";
    session.update("outline.cpp", code);
    std::string got;
    for (const cpptools::OutlineSymbol& s : session.outline()) {
        got += s.kind + " " + (s.container.empty() ? "" : s.container + "::") + s.name + " " + std::to_string(s.line) + ":" + std::to_string(s.column) + "\n";
    }
    EXPECT_EQ(got,
              "namespace geometry 1:11\n"
              "class geometry::Shape 2:7\n"
              "constructor geometry::Shape::Shape 2:23\n"
              "method geometry::Shape::area 2:36\n"
              "field geometry::Shape::size_ 2:54\n"
              "enum geometry::Color 3:12\n"
              "member geometry::Color::Red 3:20\n"
              "function geometry::twice 4:25\n"
              "type geometry::Alias 5:7\n"
              "method geometry::Shape::area 7:22\n"
              "variable hidden 8:17\n"
              "function plain 9:19\n");
}

// ---- Session::functionDefinitions / isLocalAt -------------------------------------------------

TEST(SessionFunctionsTest, DefinitionsComeWithTheirWholeExtentInFileOrder) {
    cpptools::Session session;
    const std::string code =
        "int helper(int a);\n"
        "namespace ns { struct W { void paint() { int x = 0; (void)x; } void decl(); }; }\n"
        "void ns::W::decl() { auto f = [] { return 1; }; f(); }\n"
        "int helper(int a) { return a * 2; }\n";
    session.update("fn.cpp", code);
    const auto functions = session.functionDefinitions();
    ASSERT_EQ(functions.size(), 3u) << "a declaration without a body and the lambda are not separate entries";
    EXPECT_EQ(functions[0].name, "W::paint");
    EXPECT_EQ(functions[1].name, "W::decl");
    EXPECT_EQ(functions[2].name, "helper");
    EXPECT_EQ(code.substr(functions[2].start, functions[2].end - functions[2].start), "int helper(int a) { return a * 2; }");
    EXPECT_EQ(code[functions[0].end - 1], '}');
}

TEST(SessionFunctionsTest, LocalsAndParametersAreLocalAndOthersAreNot) {
    cpptools::Session session;
    const std::string code = "int g = 0;\nstruct S { int m; };\nint f(int p) { int k = p + g; return k; }\n";
    session.update("loc.cpp", code);
    EXPECT_TRUE(session.isLocalAt(code.find("k =")));
    EXPECT_TRUE(session.isLocalAt(code.find("p)")));
    EXPECT_TRUE(session.isLocalAt(code.rfind("k;"))) << "a use of a local, not only its declaration";
    EXPECT_FALSE(session.isLocalAt(code.find("g = 0")));
    EXPECT_FALSE(session.isLocalAt(code.find("m;")));
    EXPECT_FALSE(session.isLocalAt(code.find("f(")));
}

TEST(SessionOccurrencesTest, FindsUsesInsideHeaderMacrosAndSkipsTheHeadersOwn) {
    const fs::path dir = fs::temp_directory_path() / "cpptools_occ_header";
    fs::create_directories(dir);
    {
        std::ofstream header(dir / "occ_header.h");
        header << "#define BUMP(v) ((v) += 1)\n#define READ_COUNT (count + 0)\n"
               << "struct Box { int count; };\ninline int twice(int count) { return count * 2; }\n";
    }
    const std::string code =
        "#include \"occ_header.h\"\nint count = 0;\nvoid f(Box& b) { BUMP(count); b.count = count; int r = READ_COUNT; }\n";
    const fs::path file = dir / "occ_main.cpp";
    cpptools::Session session;
    session.update(file.string(), code, { "-I" + dir.string() });

    const std::size_t decl = code.find("int count") + 4;
    const auto occurrences = session.findOccurrences(decl);
    std::vector<std::size_t> offsets;
    for (const auto& occurrence : occurrences) {
        offsets.push_back(occurrence.offset);
    }
    const std::size_t inMacro = code.find("BUMP(count)") + 5;
    const std::size_t assigned = code.rfind("count;");
    EXPECT_EQ(offsets, (std::vector<std::size_t>{ decl, inMacro, assigned }))
        << "the global's own three: not Box::count, twice()'s parameter, or READ_COUNT's body (it's in the header)";
    std::error_code ignored;
    fs::remove_all(dir, ignored);
}

TEST(SessionOccurrencesTest, FindsAUseInAMacroBodyWrittenInTheSameFile) {
    cpptools::Session session;
    const std::string code = "int count = 0;\n#define USE (count + 1)\n#define USE2 \\\r\n    (count * 2)\n"
                             "int f() { return USE + USE + USE2; }\n";
    session.update("occ_macro.cpp", code);
    std::vector<std::size_t> offsets;
    for (const auto& occurrence : session.findOccurrences(code.find("count"))) {
        offsets.push_back(occurrence.offset);
    }
    EXPECT_EQ(offsets, (std::vector<std::size_t>{ code.find("count"), code.find("(count") + 1, code.rfind("(count") + 1 }))
        << "each body once, however often it's expanded; a continued directive too";
}

TEST(SessionOccurrencesTest, EmptyBeforeAnyUpdate) {
    cpptools::Session session;
    EXPECT_TRUE(session.findOccurrences(0).empty());
}

TEST(SessionOccurrencesTest, UpdatingTheContentMovesTheOccurrencesToTheNewOffsets) {
    cpptools::Session session;
    session.update("occ.cpp", "int count = 0;\n");
    const std::string code = "\nint count = 0;\nint total = count;\n";
    session.update("occ.cpp", code);

    auto occurrences = session.findOccurrences(code.find("count"));
    EXPECT_EQ(occurrences.size(), 2u);
}

TEST(SessionOccurrencesTest, UpdatesFromSeveralThreadsAreSerializedNotCorrupting) {
    cpptools::Session session;
    std::atomic<int> withoutErrors{ 0 };
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t]() {
            for (int i = 0; i < 5; ++i) {
                auto result = session.update("threads.cpp", "int v" + std::to_string(t) + "_" + std::to_string(i) + ";\n");
                if (errorCount(result) == 0) {
                    ++withoutErrors;
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(withoutErrors.load(), 20);
    EXPECT_EQ(session.parseCount() + session.reparseCount(), 20u);
}

// ---- Session::describeAt / definitionAt: hover and Go to Definition ----------------------------

namespace {
    const std::string kShopCode =
        "namespace shop {\n"
        "/// One thing for sale.\n"
        "struct Item {\n"
        "    int price = 0;\n"
        "    int cost() const;\n"
        "};\n"
        "int Item::cost() const { return price * 2; }\n"
        "}\n"
        "int total(const shop::Item& item, int count) { int sum = item.cost() * count; return sum; }\n";

    std::size_t nth(const std::string& text, const std::string& word, std::size_t n) {
        std::size_t at = text.find(word);
        for (std::size_t i = 0; i < n && at != std::string::npos; ++i) {
            at = text.find(word, at + 1);
        }
        return at;
    }
}

TEST(SessionHoverTest, SaysWhatEachKindOfNameIs) {
    cpptools::Session session;
    session.update("hover.cpp", kShopCode);
    EXPECT_EQ(session.describeAt(nth(kShopCode, "sum", 1)), "local int sum");
    EXPECT_EQ(session.describeAt(nth(kShopCode, "count", 1)), "parameter int count");
    EXPECT_EQ(session.describeAt(nth(kShopCode, "price", 1)), "field int shop::Item::price\noffset 0 bytes, size 4 bytes");
    EXPECT_EQ(session.describeAt(nth(kShopCode, "cost", 2)), "method int shop::Item::cost() const");
    EXPECT_EQ(session.describeAt(kShopCode.find("Item&")), "struct shop::Item\nsize 4 bytes, alignment 4\nOne thing for sale.");
    EXPECT_EQ(session.describeAt(kShopCode.find("total")), "function int total(const shop::Item &, int)");
    EXPECT_EQ(session.describeAt(kShopCode.find("shop::Item&")), "namespace shop");
    EXPECT_EQ(session.describeAt(kShopCode.find("return price")), "");   // a keyword
    EXPECT_EQ(session.describeAt(kShopCode.find("* 2")), "");
}

TEST(SessionHoverTest, GivesSizesOffsetsAndValues) {
    const std::string code = R"(struct Later;
struct Pair { char tag; double value; unsigned low : 3; unsigned high : 5; int& ref; };
template <class T, int N> struct Box { T item; static constexpr int room = N * 2; static constexpr int four = 4; };
enum Color { Red = -1, Green = 18 };
enum class Mask : unsigned char { All = 0xFF };
using Alias = Pair;
constexpr int kAnswer = 6 * 7;
const long long kBig = -2;
constexpr unsigned kMask = 0xFFFFFFFFu;
constexpr bool kOn = 1 < 2;
constexpr double kHalf = 0.5;
constexpr float kTenth = 0.1f;
const char* const kText = "words";
int roll();
const int kRolled = roll();
int plain = 5;
struct Holder { static constexpr int count = 9; };
constexpr int twice(int n) { return n * 2; }
void use() { const int local = twice(kAnswer); (void)local; }
)";
    cpptools::Session session;
    session.update("facts.cpp", code);
    const auto at = [&](const std::string& word) { return session.describeAt(code.find(word)); };
    EXPECT_EQ(at("Later"), "struct Later") << "incomplete";
    EXPECT_EQ(at("Pair"), "struct Pair\nsize 32 bytes, alignment 8");
    EXPECT_EQ(at("tag"), "field char Pair::tag\noffset 0 bytes, size 1 byte");
    EXPECT_EQ(at("value"), "field double Pair::value\noffset 8 bytes, size 8 bytes");
    EXPECT_EQ(at("low"), "field unsigned int Pair::low\noffset 16 bytes, bit 0, 3 bits wide");
    EXPECT_EQ(at("high"), "field unsigned int Pair::high\noffset 16 bytes, bit 3, 5 bits wide");
    EXPECT_EQ(at("ref;"), "field int & Pair::ref\noffset 24 bytes") << "not the int's size";
    EXPECT_EQ(at("Box"), "class Box") << "depends on its parameters";
    EXPECT_EQ(at("item"), "field T Box::item");
    EXPECT_EQ(at("room"), "variable const int Box::room");
    EXPECT_EQ(at("Color"), "enum Color\nsize 4 bytes, alignment 4");
    EXPECT_EQ(at("Red"), "enumerator Color::Red = -1 (0xFFFFFFFF)");
    EXPECT_EQ(at("Green"), "enumerator Color::Green = 18 (0x12)");
    EXPECT_EQ(at("Mask"), "enum class Mask\nsize 1 byte, alignment 1");
    EXPECT_EQ(at("All"), "enumerator Mask::All = 255 (0xFF)");
    EXPECT_EQ(at("Alias"), "type Alias = Pair\nsize 32 bytes, alignment 8");
    EXPECT_EQ(at("kAnswer"), "variable const int kAnswer\nvalue 42 (0x2A)");
    EXPECT_EQ(at("kBig"), "variable const long long kBig\nvalue -2 (0xFFFFFFFFFFFFFFFE)");
    EXPECT_EQ(at("kMask"), "variable const unsigned int kMask\nvalue 4294967295 (0xFFFFFFFF)");
    EXPECT_EQ(at("kOn"), "variable const bool kOn\nvalue true");
    EXPECT_EQ(at("kHalf"), "variable const double kHalf\nvalue 0.5");
    EXPECT_EQ(at("kTenth"), "variable const float kTenth\nvalue 0.1");
    EXPECT_EQ(at("kText"), "variable const char *const kText");
    EXPECT_EQ(at("kRolled"), "variable const int kRolled") << "known only when it runs";
    EXPECT_EQ(at("plain"), "variable int plain") << "it can change";
    EXPECT_EQ(at("count"), "variable const int Holder::count\nvalue 9 (0x9)");
    EXPECT_EQ(at("local"), "local const int local\nvalue 84 (0x54)");
}

// An unfinished declaration has no layout or value to ask for, and must not stop the hover.
TEST(SessionHoverTest, BrokenCodeHasNoFacts) {
    const std::string code = "struct Bad { Missing m; int after; };\nconstexpr int kBad = missing(3);\nconst int kDiv = 1 / 0;\nstruct Self { Self me; };\n";
    cpptools::Session session;
    session.update("bad.cpp", code);
    for (std::size_t i = 0; i < code.size(); ++i) {
        session.describeAt(i);
    }
    EXPECT_EQ(session.describeAt(code.find("kDiv")), "variable const int kDiv");
}

TEST(SessionDefinitionTest, GoesFromAUseToTheDefinitionAndFromTheDefinitionToTheDeclaration) {
    cpptools::Session session;
    session.update("definition.cpp", kShopCode);
    cpptools::SymbolLocation at;

    ASSERT_TRUE(session.definitionAt(nth(kShopCode, "cost", 2), at));   // the call: its definition (line 7)
    EXPECT_EQ(at.line, 7u);
    EXPECT_EQ(at.offset, nth(kShopCode, "cost", 1));
    EXPECT_EQ(at.column, at.offset - kShopCode.rfind('\n', at.offset));

    ASSERT_TRUE(session.definitionAt(nth(kShopCode, "cost", 1), at));   // on the definition: the declaration (line 5)
    EXPECT_EQ(at.line, 5u);

    ASSERT_TRUE(session.definitionAt(nth(kShopCode, "sum", 1), at));   // a local: where it is declared
    EXPECT_EQ(at.offset, kShopCode.find("sum"));

    EXPECT_FALSE(session.definitionAt(kShopCode.find("return"), at));
}

TEST(SessionDefinitionTest, AnIncludesFileNameGoesToTheFile) {
    const fs::path folder = fs::temp_directory_path() / "cpptools_definition_include";
    fs::create_directories(folder / "sub");
    {
        std::ofstream(folder / "sub" / "a.h") << "#pragma once\n";
        std::ofstream(folder / "b.h") << "#pragma once\n#include \"sub/a.h\"\n";
    }
    const std::string code = "#include \"b.h\"\n#  include \"sub/a.h\"  // again\n#include \"missing.h\"\nint a;\n";
    cpptools::Session session;
    session.update((folder / "main.cpp").string(), code);
    cpptools::SymbolLocation at;
    ASSERT_TRUE(session.definitionAt(code.find("b.h"), at));
    EXPECT_EQ(fs::path(at.path).filename(), "b.h");
    EXPECT_EQ(at.line, 1u);
    ASSERT_TRUE(session.definitionAt(code.find("sub/a.h"), at)) << "brought in by b.h already";
    EXPECT_EQ(fs::path(at.path).filename(), "a.h");
    EXPECT_FALSE(session.definitionAt(code.find("missing"), at));
    EXPECT_FALSE(session.definitionAt(code.find("again"), at));
    EXPECT_FALSE(session.definitionAt(code.find("include"), at));
    std::error_code ignored;
    fs::remove_all(folder, ignored);
}

TEST(SessionDefinitionTest, ADeclarationInAHeaderIsInThatFile) {
    const fs::path folder = fs::temp_directory_path() / "cpptools_definition_header";
    fs::create_directories(folder);
    {
        std::ofstream(folder / "item.h") << "#pragma once\nint twice(int n);\n";
    }
    const std::string code = "#include \"item.h\"\nint main() { return twice(21); }\n";
    cpptools::Session session;
    session.update((folder / "main.cpp").string(), code);
    cpptools::SymbolLocation at;
    ASSERT_TRUE(session.definitionAt(code.find("twice"), at));
    EXPECT_EQ(fs::path(at.path).filename(), "item.h");
    EXPECT_EQ(at.line, 2u);
    EXPECT_EQ(at.column, 5u);
    EXPECT_EQ(session.describeAt(code.find("twice")), "function int twice(int)");
    std::error_code ignored;
    fs::remove_all(folder, ignored);
}

// ---- Session::completeAt: code completion ------------------------------------------------------

TEST(SessionCompleteTest, ListsTheMembersAfterADotInTextNewerThanTheParse) {
    cpptools::Session session;
    session.update("complete.cpp", kShopCode);
    // The text has moved on since the parse: "item." typed in total's body.
    std::string typed = kShopCode;
    const std::string body = "int sum = ";
    typed.insert(typed.find(body), "item.");
    const std::size_t at = typed.find("item.") + 5;
    const std::vector<cpptools::Completion> found = session.completeAt(typed, at);
    std::vector<std::string> names;
    for (const cpptools::Completion& completion : found) {
        names.push_back(completion.name);
    }
    ASSERT_NE(std::find(names.begin(), names.end(), "price"), names.end());
    ASSERT_NE(std::find(names.begin(), names.end(), "cost"), names.end());
    for (const cpptools::Completion& completion : found) {
        if (completion.name == "cost") {
            EXPECT_EQ(completion.kind, "method");
            EXPECT_EQ(completion.detail, "int cost() const");
        }
        if (completion.name == "price") {
            EXPECT_EQ(completion.kind, "field");
            EXPECT_EQ(completion.detail, "int price");
        }
    }
}

TEST(SessionCompleteTest, ListsTheNamesInScopeAtAWordAndNothingBeforeAParse) {
    cpptools::Session none;
    EXPECT_TRUE(none.completeAt(kShopCode, 0).empty());

    cpptools::Session session;
    session.update("complete.cpp", kShopCode);
    const std::size_t at = kShopCode.find("sum = ") + 6;   // the start of the initializer
    std::vector<std::string> names;
    for (const cpptools::Completion& completion : session.completeAt(kShopCode, at)) {
        names.push_back(completion.name);
    }
    for (const char* expected : {"count", "item", "total", "shop"}) {
        EXPECT_NE(std::find(names.begin(), names.end(), expected), names.end()) << expected;
    }
}
