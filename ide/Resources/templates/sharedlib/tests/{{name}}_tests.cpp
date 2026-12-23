#include <{{name}}/{{name}}.h>

#include <gtest/gtest.h>

TEST(Library, HasAVersion)
{
    EXPECT_EQ({{ident}}_version(), 1);
}
