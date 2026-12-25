// bob classes for the class view (docs/class-view-plan.md section 7, CL-6): bobc's answers as model types, and the text
// edits. The answers come from the real bobc; skipped when bob isn't built.

#include "BobClasses.h"

#include <build/bobserve.h>

#include <gtest/gtest.h>

#include <filesystem>
#include <future>
#include <memory>
#include <set>

namespace fs = std::filesystem;
using namespace codetools::bobclasses;
using classmodel::Access;
using CodeToolsVsix::ByteEdit;

namespace
{
    // One bobc for all the tests here.
    build::BobServer* server()
    {
        static std::unique_ptr<build::BobServer> running;
        static bool tried = false;
        if (!tried)
        {
            tried = true;
            const fs::path bobc = fs::path(BOB_TEST_ROOT) / "out" / "build" / "x64-release" / "bin" / "bobc.exe";
            std::error_code ec;
            std::string error;
            auto fresh = std::make_unique<build::BobServer>();
            if (fs::exists(bobc, ec) && fresh->start(bobc, {}, nullptr, nullptr, error))
            {
                running = std::move(fresh);
            }
        }
        return running.get();
    }

    struct Answer
    {
        Source source;
        bool ok = false;
        std::vector<std::string> errors;
    };

    Answer read(const std::string& text)
    {
        static int count = 0;
        const std::string path = "test" + std::to_string(++count) + ".bob";
        auto types = std::make_shared<std::promise<std::pair<bool, std::vector<build::BobType>>>>();
        auto outline = std::make_shared<std::promise<std::vector<build::BobOutlineItem>>>();
        auto problems = std::make_shared<std::promise<build::BobDiagnostics>>();
        server()->open(path, text, 1);
        server()->classes(path, [types](bool ok, std::int64_t, const std::vector<build::BobType>& t) { types->set_value({ ok, t }); });
        server()->outline(path, [outline](bool, std::int64_t, const std::vector<build::BobOutlineItem>& i) { outline->set_value(i); });
        server()->diagnostics(path, [problems](bool, const build::BobDiagnostics& d) { problems->set_value(d); });
        Answer answer;
        const auto got = types->get_future().get();
        answer.ok = got.first;
        answer.source.text = text;
        answer.source.types = got.second;
        answer.source.outline = outline->get_future().get();
        for (const build::BobProblem& p : problems->get_future().get().problems)
        {
            if (p.severity == "error")
            {
                answer.errors.push_back(p.code + ": " + p.message);
            }
        }
        server()->close(path);
        return answer;
    }

    std::string applied(std::string text, const std::vector<ByteEdit>& edits)
    {
        for (std::size_t i = edits.size(); i-- > 0;)
        {
            text.replace(edits[i].offset, edits[i].length, edits[i].text);
        }
        return text;
    }

    std::string program(const std::string& body)
    {
        return "program t, 1.0.0\n{\n" + body + "    msg main: (args: array) -> int32 { return 0; }\n}\n";
    }

    const std::string kA = typeId("t", "", "A");

    // The edited text: it must still be good bob.
    std::string edited(const std::string& body, const std::function<bool(const Source&, std::vector<ByteEdit>&, std::string&)>& plan)
    {
        const Answer before = read(program(body));
        EXPECT_TRUE(before.errors.empty()) << before.errors.front();
        std::vector<ByteEdit> edits;
        std::string error;
        if (!plan(before.source, edits, error))
        {
            return "refused: " + error;
        }
        const std::string after = applied(before.source.text, edits);
        const Answer result = read(after);
        EXPECT_TRUE(result.errors.empty()) << result.errors.front() << "\n" << after;
        const std::string head = program("");
        const std::size_t start = head.find("    msg main");
        return after.substr(start, after.size() - (head.size() - start) - start);
    }

    std::string access(const std::string& body, const std::string& member, Access to)
    {
        return edited(body, [&](const Source& source, std::vector<ByteEdit>& edits, std::string& error) {
            return planAccess(source, kA, member, to, edits, error);
        });
    }

    std::string removed(const std::string& body, const std::string& member)
    {
        return edited(body, [&](const Source& source, std::vector<ByteEdit>& edits, std::string& error) {
            return planDelete(source, kA, member, edits, error);
        });
    }

    class BobClasses : public testing::Test
    {
    protected:
        void SetUp() override
        {
            if (server() == nullptr)
            {
                GTEST_SKIP() << "no bobc at " << BOB_TEST_ROOT;
            }
        }
    };
}

TEST(BobUnits, NameAndImportsComeFromTheHeaderLines)
{
    const Unit unit = unitOf("# a comment\r\nprogram app, 1.0.0\r\nimport tiles, 1.0;\r\nimport net.http;\r\n{\r\n    import inside;\r\n}\r\n");
    EXPECT_EQ(unit.name, "app");
    EXPECT_EQ(unit.imports, (std::vector<std::string>{ "tiles", "net.http" }));
}

TEST_F(BobClasses, BecomeModelTypes)
{
    const Answer answer = read(program("    @[protocol] class P { msg draw: (at: int32) -> bool; }\n"
                                       "    record R { x: int32; }\n"
                                       "    enum E { one; two; }\n"
                                       "    class A implements P {\n"
                                       "        public { items: array of: A; where: R; count: int32; }\n"
                                       "        private { @[weak] parent: A?; msg secret { } }\n"
                                       "        msg draw: (at: int32) -> bool { return true; }\n"
                                       "    }\n"
                                       "    class B inherits A { }\n"
                                       "    extends A { msg more { } }\n"));
    ASSERT_TRUE(answer.errors.empty()) << answer.errors.front();
    std::set<std::string> ids;
    for (const build::BobType& type : answer.source.types)
    {
        ids.insert(typeId(type));
    }
    std::vector<classmodel::Type> types = toModel("c:/t.bob", answer.source.types, [&ids](const std::string& id) { return ids.count(id) != 0; });
    std::map<std::string, classmodel::Type> named;
    const classmodel::RuleTable rules = classmodel::RuleTable::bobDefaults();
    for (classmodel::Type& type : types)
    {
        for (classmodel::Field& field : type.fields)
        {
            field.classification = rules.classify(field);
        }
        named[type.name] = type;
    }
    ASSERT_EQ(named.size(), 5u);
    EXPECT_EQ(named["P"].kind, classmodel::TypeKind::Interface);
    EXPECT_EQ(named["R"].kind, classmodel::TypeKind::Record);
    EXPECT_EQ(named["E"].kind, classmodel::TypeKind::Enum);
    EXPECT_EQ(named["R"].accessLevels, std::vector<Access>{ Access::Public });
    const classmodel::Type& a = named["A"];
    EXPECT_EQ(a.qualifiedName, "t.A");
    EXPECT_EQ(a.accessLevels, (std::vector<Access>{ Access::Public, Access::Private })) << "two bands";
    EXPECT_EQ(a.implementedIds, std::vector<std::string>{ typeId("t", "", "P") });
    EXPECT_EQ(named["B"].baseIds, std::vector<std::string>{ a.id });
    EXPECT_TRUE(named["B"].implementedIds.empty());
    ASSERT_EQ(a.fields.size(), 4u);
    EXPECT_EQ(a.fields[0].classification.multiplicity, classmodel::Multiplicity::Many);
    EXPECT_EQ(a.fields[0].classification.kind, classmodel::RelationKind::Composes);
    EXPECT_EQ(a.fields[0].classification.targetId, a.id);
    EXPECT_EQ(a.fields[1].classification.targetId, typeId("t", "", "R"));
    EXPECT_NE(a.fields[2].classification.role, classmodel::Classification::Role::Relation);
    EXPECT_EQ(a.fields[3].classification.kind, classmodel::RelationKind::Weak);
    EXPECT_EQ(a.fields[3].access, Access::Private);
    ASSERT_EQ(a.methods.size(), 3u);
    for (const classmodel::Method& method : a.methods)
    {
        EXPECT_TRUE(method.definition) << method.name;
        if (method.name == "draw:")
        {
            EXPECT_EQ(method.signature, "draw: (at: int32) -> bool");
        }
        if (method.name == "more")
        {
            EXPECT_TRUE(isExtensionId(method.id));
            EXPECT_EQ(method.decl.line, 12u) << "its own range, in the extends block";
        }
    }
    EXPECT_TRUE(named["P"].methods.at(0).isPure);
}

TEST_F(BobClasses, AMessageMovesIntoAndOutOfPrivate)
{
    EXPECT_EQ(access("    class A {\n        msg draw { }\n\n        # how big\n        msg area -> int64 {\n            return 4;\n        }\n    }\n",
                     kA + "/-area", Access::Private),
              "    class A {\n        msg draw { }\n\n        private {\n            # how big\n            msg area -> int64 {\n"
              "                return 4;\n            }\n        }\n    }\n");
    EXPECT_EQ(access("    class A {\n        private {\n            x: int32;\n            msg area -> int64 {\n                return 4;\n            }\n"
                     "        }\n        msg draw { }\n    }\n",
                     kA + "/-area", Access::Public),
              "    class A {\n        private {\n            x: int32;\n        }\n        msg area -> int64 {\n            return 4;\n        }\n"
              "        msg draw { }\n    }\n");
    EXPECT_EQ(access("    class A { msg draw { } }\n", kA + "/-draw", Access::Private), "    class A { private { msg draw { } } }\n");
}

TEST_F(BobClasses, AFieldMovesBetweenSections)
{
    EXPECT_EQ(access("    class A {\n        public {\n            x: int32;\n            y: int32; # up\n        }\n        private {\n            z: int32;\n        }\n    }\n",
                     kA + "/y", Access::Private),
              "    class A {\n        public {\n            x: int32;\n        }\n        private {\n            z: int32;\n            y: int32; # up\n        }\n    }\n");
    EXPECT_EQ(access("    class A {\n        public { x: int32; y: int32; }\n    }\n", kA + "/x", Access::Private),
              "    class A {\n        public { y: int32; }\n        private { x: int32; }\n    }\n");
    EXPECT_EQ(access("    class A {\n        private { x: int32; }\n    }\n", kA + "/x", Access::Public),
              "    class A {\n        public { x: int32; }\n    }\n")
        << "an emptied section goes";
}

TEST_F(BobClasses, WindowsLineEndsStay)
{
    std::string text = program("    class A {\n        msg draw { }\n        msg area { }\n    }\n");
    std::string crlf;
    for (char c : text)
    {
        crlf += c == '\n' ? std::string("\r\n") : std::string(1, c);
    }
    const Answer before = read(crlf);
    std::vector<ByteEdit> edits;
    std::string error;
    ASSERT_TRUE(planAccess(before.source, kA, kA + "/-draw", Access::Private, edits, error)) << error;
    const std::string after = applied(crlf, edits);
    EXPECT_NE(after.find("        private { msg draw { } }\r\n    }\r\n"), std::string::npos) << after;
    for (std::size_t at = after.find('\n'); at != std::string::npos; at = after.find('\n', at + 1))
    {
        EXPECT_EQ(after[at - 1], '\r');
    }
}

TEST_F(BobClasses, WhatBobCannotDoIsRefused)
{
    Answer other = read(program("    class A { msg go { } }\n"));
    other.source.text.clear();   // not the text it was read from
    std::vector<ByteEdit> none;
    std::string why;
    EXPECT_FALSE(planAccess(other.source, kA, kA + "/-go", Access::Private, none, why));
    EXPECT_NE(why.find("isn't for this text"), std::string::npos) << why;
    EXPECT_NE(access("    class A { }\n    extends A { msg more { } }\n", kA + "/-more@extends", Access::Private).find("extends block"), std::string::npos);
    EXPECT_NE(access("    class A { msg go { } }\n", kA + "/-go", Access::Protected).find("public and private only"), std::string::npos);
    EXPECT_NE(access("    class A { msg go { } }\n", kA + "/-gone", Access::Private).find("isn't in the class"), std::string::npos);
}

TEST_F(BobClasses, MembersAreDeletedAndAdded)
{
    EXPECT_EQ(removed("    class A {\n        public {\n            # its size\n            x: int32;\n        }\n        msg draw { }\n    }\n", kA + "/x"),
              "    class A {\n        msg draw { }\n    }\n");
    EXPECT_EQ(removed("    class A {\n        msg draw { }\n    }\n    extends A { msg more { } }\n", kA + "/-more@extends"),
              "    class A {\n        msg draw { }\n    }\n    extends A { }\n");
    const auto add = [](const std::string& body, Access to, const std::string& declaration, bool field) {
        return edited(body, [&](const Source& source, std::vector<ByteEdit>& edits, std::string& error) {
            return field ? planAddField(source, kA, to, declaration, edits, error) : planAddMessage(source, kA, to, declaration, edits, error);
        });
    };
    EXPECT_EQ(add("    class A {\n        public {\n            x: int32;\n        }\n    }\n", Access::Public, "count: int32 := 0", true),
              "    class A {\n        public {\n            x: int32;\n            count: int32 := 0;\n        }\n    }\n");
    EXPECT_EQ(add("    class A {\n    }\n", Access::Private, "count: int32;", true), "    class A {\n        private { count: int32; }\n    }\n");
    EXPECT_EQ(add("    class A {\n    }\n", Access::Public, "draw", false), "    class A {\n        msg draw { }\n    }\n");
    EXPECT_EQ(add("    record A { x: int32; }\n", Access::Public, "y: int32", true), "    record A { x: int32; y: int32; }\n");
}
