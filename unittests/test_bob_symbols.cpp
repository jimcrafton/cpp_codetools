// bob's names in the kinds every language's colors share (ide/BobSymbols).
#include <BobSymbols.h>

#include <gtest/gtest.h>

#include <vector>

using cpptools::SemanticKind;

TEST(BobSymbols, NamesInTheKindsTheColorsShare) {
    std::vector<build::BobToken> tokens;
    const auto add = [&tokens](const char* kind) -> build::BobToken& {
        build::BobToken token;
        token.offset = tokens.size() * 10;
        token.endOffset = token.offset + 4;
        token.kind = kind;
        tokens.push_back(token);
        return tokens.back();
    };
    add("field").isReadonly = true;
    add("classMessage").isDeclaration = true;
    add("message").isAbstract = true;
    add("somethingNew");
    add("blockParameter");
    add("module");
    add("message").endOffset = 0;   // nothing to color

    const std::vector<cpptools::SemanticToken> out = codetools::bobsymbols::toSemanticTokens(tokens);
    ASSERT_EQ(out.size(), 5u);
    EXPECT_EQ(out[0].kind, SemanticKind::Field);
    EXPECT_EQ(out[0].modifiers, cpptools::SemanticReadonly);
    EXPECT_EQ(out[0].length, 4u);
    EXPECT_EQ(out[1].kind, SemanticKind::Method);
    EXPECT_EQ(out[1].modifiers, cpptools::SemanticStatic | cpptools::SemanticDeclaration);
    EXPECT_EQ(out[2].modifiers, cpptools::SemanticVirtual);
    EXPECT_EQ(out[3].kind, SemanticKind::Parameter);
    EXPECT_EQ(out[3].offset, 40u) << "a kind it doesn't know is left out";
    EXPECT_EQ(out[4].kind, SemanticKind::Namespace);
}
