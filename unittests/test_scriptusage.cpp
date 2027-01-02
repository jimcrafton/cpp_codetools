// codetools.usage_report() (src/scripting/scriptusage.cpp) against a host that is made up.

#include <scripting/idehosts.h>
#include "script_test_console.h"

#include <gtest/gtest.h>

namespace {

class FakeUsage : public scripting::UsageHost {
public:
    std::string usageReport(std::size_t points) override {
        return R"({"ok":true,"state":"running","series":[{"from":0}],"points":)" + std::to_string(points) + "}";
    }
};

}  // namespace

TEST(ScriptUsage, TheReportIsADict) {
    FakeUsage usage;
    console().run("import codetools");
    EXPECT_FALSE(console().run("codetools.usage_report()").ok) << "no IDE";
    scripting::IdeHosts hosts;
    hosts.usage = &usage;
    scripting::setIdeHosts(hosts);
    const scripting::ScriptResult result = console().run("r = codetools.usage_report()\nprint(r, codetools.usage_report(points=5)['points'])");
    scripting::setIdeHosts({});
    EXPECT_TRUE(result.ok) << result.error;
    EXPECT_EQ(result.output, "{'state': 'running', 'series': [{'from': 0}], 'points': 60} 5\n");
}
