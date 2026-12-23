// json5::setValue: one value changed in place, everything else kept as written.

#include <lex/json5_edit.h>

#include <gtest/gtest.h>

using lex::json5::quote;
using lex::json5::setValue;

namespace {

const std::vector<std::wstring> kPath{L"claude", L"alwaysAllow"};

std::wstring set(std::wstring_view source, std::wstring_view value = L"\"build\"") {
    const std::optional<std::wstring> out = setValue(source, kPath, value);
    return out ? *out : L"<nullopt>";
}

}  // namespace

TEST(Json5Edit, AnExistingValueIsReplacedWhereItIs) {
    EXPECT_EQ(set(L"{\n  // mine\n  claude: { alwaysAllow: \"debug\" }, // kept\n  mcp: { policy: 'full' }\n}\n"),
              L"{\n  // mine\n  claude: { alwaysAllow: \"build\" }, // kept\n  mcp: { policy: 'full' }\n}\n");
    EXPECT_EQ(set(L"{claude:{alwaysAllow:null}}", L"\"\""), L"{claude:{alwaysAllow:\"\"}}");
}

TEST(Json5Edit, AMissingKeyIsAddedAfterTheLastMemberWithItsIndent) {
    EXPECT_EQ(set(L"{\n  mcp: { policy: \"standard\" }\n}\n"),
              L"{\n  mcp: { policy: \"standard\" },\n  claude: { alwaysAllow: \"build\" }\n}\n");
    EXPECT_EQ(set(L"{\n    a: 1,\n}\n"), L"{\n    a: 1,\n    claude: { alwaysAllow: \"build\" },\n}\n") << "a trailing comma stays the style";
    EXPECT_EQ(set(L"{\n  claude: {\n    model: \"x\"\n  }\n}\n"),
              L"{\n  claude: {\n    model: \"x\",\n    alwaysAllow: \"build\"\n  }\n}\n");
}

TEST(Json5Edit, EmptyDocumentsAndObjects) {
    EXPECT_EQ(set(L""), L"{\n  claude: { alwaysAllow: \"build\" }\n}\n");
    EXPECT_EQ(set(L"  \n"), L"{\n  claude: { alwaysAllow: \"build\" }\n}\n");
    EXPECT_EQ(set(L"{}"), L"{\n  claude: { alwaysAllow: \"build\" }\n}");
    EXPECT_EQ(set(L"{ claude: {} }"), L"{ claude: {\n  alwaysAllow: \"build\"\n} }");
    EXPECT_EQ(set(L"{\n  // only a comment\n}"), L"{\n  claude: { alwaysAllow: \"build\" },\n  // only a comment\n}");
}

TEST(Json5Edit, ABrokenOrUnexpectedDocumentIsLeftAlone) {
    EXPECT_EQ(set(L"{ a: }"), L"<nullopt>");
    EXPECT_EQ(set(L"[1, 2]"), L"<nullopt>");
    EXPECT_EQ(set(L"{ claude: \"not an object\" }"), L"<nullopt>");
    EXPECT_FALSE(setValue(L"{}", {}, L"1"));
}

TEST(Json5Edit, KeysAndStringsAreQuotedWhenTheyMustBe) {
    EXPECT_EQ(*setValue(L"{}", {L"a-b"}, quote(L"say \"hi\"\\\n")), L"{\n  \"a-b\": \"say \\\"hi\\\"\\\\\\n\"\n}");
    EXPECT_EQ(quote(std::wstring(1, L'\x01')), L"\"\\u0001\"");
}

// json5::appendValue: one element added at an array's end, everything else kept as written.
TEST(Json5Edit, AnElementIsAppendedAsTheLastOneIsLaidOut) {
    const auto appended = [](std::wstring_view source) {
        return lex::json5::appendValue(source, {L"a"}, L"9").value_or(L"<nullopt>");
    };
    EXPECT_EQ(appended(L"{\n  a: [\n    1, // one\n    2 // two\n  ],\n}"), L"{\n  a: [\n    1, // one\n    2, // two\n    9\n  ],\n}");
    EXPECT_EQ(appended(L"{\n  a: [\n    1, // one\n  ],\n}"), L"{\n  a: [\n    1, // one\n    9,\n  ],\n}");
    EXPECT_EQ(appended(L"{ a: [1, 2] }"), L"{ a: [1, 2, 9] }");
    EXPECT_EQ(appended(L"{ a: [] }"), L"{ a: [\n  9,\n] }");
    EXPECT_EQ(appended(L"{\n  b: 1\n}"), L"{\n  b: 1,\n  a: [9]\n}");
    EXPECT_EQ(appended(L"{ a: 3 }"), L"<nullopt>");
    EXPECT_EQ(appended(L"{ a: [ }"), L"<nullopt>");
}

// json5::removeValue: one member taken out, everything else kept as written.

namespace {

std::wstring removed(std::wstring_view source, std::vector<std::wstring> path = kPath) {
    const std::optional<std::wstring> out = lex::json5::removeValue(source, path);
    return out ? *out : L"<nullopt>";
}

}  // namespace

TEST(Json5Edit, ARemovedMemberTakesItsLineAndComma) {
    EXPECT_EQ(removed(L"{\n  // mine\n  claude: {\n    model: \"x\",\n    alwaysAllow: \"build\",\n  },\n}\n"),
              L"{\n  // mine\n  claude: {\n    model: \"x\",\n  },\n}\n");
    EXPECT_EQ(removed(L"{\n  claude: {\n    alwaysAllow: \"build\",\n    model: \"x\"\n  }\n}\n"),
              L"{\n  claude: {\n    model: \"x\"\n  }\n}\n");
    EXPECT_EQ(removed(L"{\n  claude: {\n    model: \"x\",\n    alwaysAllow: \"build\"\n  }\n}\n"),
              L"{\n  claude: {\n    model: \"x\"\n  }\n}\n") << "the last member takes the comma before it";
    EXPECT_EQ(removed(L"{ claude: { model: 1, alwaysAllow: 2 } }"), L"{ claude: { model: 1 } }");
}

TEST(Json5Edit, AnObjectLeftEmptyGoesToo) {
    EXPECT_EQ(removed(L"{\n  mcp: { policy: \"full\" },\n  claude: { alwaysAllow: \"build\" }\n}\n"),
              L"{\n  mcp: { policy: \"full\" }\n}\n");
    EXPECT_EQ(removed(L"{\n  claude: {\n    // why\n    alwaysAllow: \"build\"\n  }\n}\n"),
              L"{\n  claude: {\n    // why\n  }\n}\n") << "a comment keeps its object";
    EXPECT_EQ(removed(L"{\n  claude: { alwaysAllow: 1 }\n}\n"), L"{\n}\n") << "never the root";
}

TEST(Json5Edit, RemovingAMissingKeyChangesNothing) {
    EXPECT_EQ(removed(L"{ mcp: { policy: 1 } }"), L"{ mcp: { policy: 1 } }");
    EXPECT_EQ(removed(L"{ claude: 3 }"), L"{ claude: 3 }");
    EXPECT_EQ(removed(L""), L"");
    EXPECT_EQ(removed(L"{ a: }"), L"<nullopt>");
    EXPECT_EQ(removed(L"[1]"), L"<nullopt>");
}

// json5::rewriteAs: a document written again from scratch (a Designer save) keeps the old text's comments and layout
// wherever the two agree.
namespace {

std::wstring rewritten(std::wstring_view source, std::wstring_view target) {
    const std::optional<std::wstring> out = lex::json5::rewriteAs(source, target);
    return out ? *out : L"<nullopt>";
}

}  // namespace

TEST(Json5RewriteAs, TheSameContentKeepsTheSourceExactly) {
    const std::wstring source =
        L"// file comment\n{\n  title: 'T', // the title\n  /* sizes */ size: [1, 2.0],\n}\n";
    EXPECT_EQ(rewritten(source, L"{\n    \"title\": \"T\",\n    \"size\": [\n        1,\n        2\n    ]\n}"), source);
}

TEST(Json5RewriteAs, AChangedValueIsReplacedWhereItIsAndTheCommentsStay) {
    const std::wstring source = L"{\n  // the title\n  title: 'T', // shown in the caption\n  width: 10,\n}\n";
    EXPECT_EQ(rewritten(source, L"{ title: \"New\", width: 10 }"),
              L"{\n  // the title\n  title: \"New\", // shown in the caption\n  width: 10,\n}\n");
}

TEST(Json5RewriteAs, AddedMembersTakeTheirNeighboursIndentationAndRemovedOnesTakeTheirCommentsWithThem) {
    const std::wstring source = L"{\r\n  a: 1,\r\n  b: 2, // about b\r\n  c: 3\r\n}";
    EXPECT_EQ(rewritten(source, L"{\n  a: 1,\n  c: 3,\n  d: {\n    x: 1\n  }\n}"),
              L"{\r\n  a: 1,\r\n  c: 3,\r\n  d: {\r\n    x: 1\r\n  }\r\n}");
}

TEST(Json5RewriteAs, NamedArrayElementsAreFollowedThroughInsertsDeletesAndEdits) {
    const std::wstring source =
        L"{ childViews: [\n"
        L"    // the OK button\n"
        L"    { type: \"Button\", name: \"ok\", text: \"OK\" },\n"
        L"    { type: \"Button\", name: \"gone\" },\n"
        L"    { type: \"Label\", name: \"hint\" }, // a hint\n"
        L"] }";
    const std::wstring target =
        L"{ childViews: [ { type: \"Button\", name: \"ok\", text: \"Fine\" },"
        L" { type: \"Label\", name: \"hint\" }, { type: \"Edit\", name: \"added\" } ] }";
    EXPECT_EQ(rewritten(source, target),
              L"{ childViews: [\n"
              L"    // the OK button\n"
              L"    { type: \"Button\", name: \"ok\", text: \"Fine\" },\n"
              L"    { type: \"Label\", name: \"hint\" }, // a hint\n"
              L"    { type: \"Edit\", name: \"added\" },\n"
              L"] }");
}

TEST(Json5RewriteAs, UnnamedElementsMatchByContentAndAnUnnamedObjectIsEditedInPlace) {
    EXPECT_EQ(rewritten(L"[ 'Left', 'Top' ]", L"[\"Left\", \"Right\"]"), L"[ 'Left', \"Right\" ]");
    // A comment after the comma on the same line belongs to the element before it.
    EXPECT_EQ(rewritten(L"[ 'Left', /* x */ 'Top' ]", L"[\"Left\", \"Right\"]"), L"[ 'Left', /* x */ \"Right\" ]");
    EXPECT_EQ(rewritten(L"[\n  { a: 1, // keep\n    b: 2 },\n]", L"[{ a: 1, b: 3 }]"), L"[\n  { a: 1, // keep\n    b: 3 },\n]");
}

TEST(Json5RewriteAs, ADocumentWithErrorsIsNotRewritten) {
    EXPECT_EQ(rewritten(L"{ a: }", L"{}"), L"<nullopt>");
    EXPECT_EQ(rewritten(L"{}", L"{ a: }"), L"<nullopt>");
    EXPECT_EQ(rewritten(L"{ a: 1 }", L"{}"), L"{}");
}

// lex::utf8ToWide / wideToUtf8: the std-only conversion the libraries without newui share.
#include <lex/utf8.h>

TEST(Utf8, RoundTripsAndReplacesWhatIsNotUtf8) {
    const std::string text = "a\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80";   // a, e-acute, euro, an emoji (a surrogate pair)
    const std::wstring wide = lex::utf8ToWide(text);
    EXPECT_EQ(wide, (std::wstring{ L'a', wchar_t(0xE9), wchar_t(0x20AC), wchar_t(0xD83D), wchar_t(0xDE00) }));
    EXPECT_EQ(lex::wideToUtf8(wide), text);
    EXPECT_EQ(lex::utf8ToWide("x\xFFy\xC0\xAFz"), (std::wstring{ L'x', wchar_t(0xFFFD), L'y', wchar_t(0xFFFD),
                                                                 wchar_t(0xFFFD), L'z' })) << "a bad byte, an overlong form";
    EXPECT_EQ(lex::wideToUtf8(std::wstring(1, wchar_t(0xD800))), "\xEF\xBF\xBD") << "an unpaired surrogate";
}
