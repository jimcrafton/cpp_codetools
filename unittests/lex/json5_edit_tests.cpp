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
