// The class diagram document (.ctdiagram) and its layout (docs/class-view-plan.md §3.2, CL-2).

#include <classmodel/diagram.h>

#include <gtest/gtest.h>

#include <string>

using namespace classmodel;

namespace {

DiagramDocument threeClasses() {
    DiagramDocument document;
    document.focus = "c:@S@Canvas";
    document.add("c:@S@Canvas", "geo::Canvas", false);
    document.add("c:@S@Shape", "geo::Shape", false);
    document.add("c:@N@newui@S@Button", "newui::Button", true);
    return document;
}

std::map<std::string, LayoutSize> sizes() {
    return { { "c:@S@Canvas", { 220, 160 } }, { "c:@S@Shape", { 180, 100 } }, { "c:@S@Circle", { 180, 80 } },
             { "c:@S@Square", { 180, 80 } }, { "c:@N@newui@S@Button", { 140, 40 } } };
}

std::vector<LayoutEdge> edges() {
    return { { "c:@S@Canvas", "c:@S@Shape", LayoutEdge::Kind::Owns },
             { "c:@S@Canvas", "c:@N@newui@S@Button", LayoutEdge::Kind::Owns },
             { "c:@S@Circle", "c:@S@Shape", LayoutEdge::Kind::Inherits },
             { "c:@S@Square", "c:@S@Shape", LayoutEdge::Kind::Inherits } };
}

bool overlap(const DiagramEntry& a, const DiagramEntry& b) {
    const LayoutSize sa = sizes().at(a.id);
    const LayoutSize sb = sizes().at(b.id);
    return a.x < b.x + sb.width && b.x < a.x + sa.width && a.y < b.y + sb.height && b.y < a.y + sa.height;
}

} // namespace

TEST(DiagramDocument, ANewBoxStartsWithItsPrivateBandFoldedExceptTheFocus) {
    const DiagramDocument document = threeClasses();
    EXPECT_FALSE(document.find("c:@S@Canvas")->isFolded(Access::Private)) << "the class it was opened for";
    EXPECT_TRUE(document.find("c:@S@Shape")->isFolded(Access::Private));
    EXPECT_FALSE(document.find("c:@S@Shape")->isFolded(Access::Public));
    EXPECT_TRUE(document.find("c:@N@newui@S@Button")->folded.empty()) << "an outside box has no bands";
    EXPECT_FALSE(document.find("c:@S@Shape")->placed);
}

TEST(DiagramDocument, RoundTrip) {
    DiagramDocument document = threeClasses();
    DiagramLayout::placeNew(document, sizes(), edges());
    document.find("c:@S@Shape")->setFolded(Access::Public, true);
    document.view = DiagramView{ 0.75, -20, 35.5 };

    DiagramDocument read;
    std::string error;
    const std::string text = writeDiagram(document);
    ASSERT_TRUE(parseDiagram(text, read, &error)) << error;
    EXPECT_EQ(read.focus, document.focus);
    // Zoom and scroll are one user's: the private workspace state keeps them, the shared file doesn't.
    EXPECT_EQ(text.find("view"), std::string::npos) << text;
    EXPECT_EQ(text.find("zoom"), std::string::npos) << text;
    EXPECT_FALSE(read.hasView);
    EXPECT_EQ(read.view.zoom, 1.0);
    ASSERT_EQ(read.classes.size(), 3u);
    for (std::size_t i = 0; i < 3; ++i) {
        const DiagramEntry& a = document.classes[i];
        const DiagramEntry& b = read.classes[i];
        EXPECT_EQ(b.id, a.id);
        EXPECT_EQ(b.name, a.name);
        EXPECT_EQ(b.outside, a.outside);
        EXPECT_EQ(b.x, a.x);
        EXPECT_EQ(b.y, a.y);
        EXPECT_TRUE(b.placed);
        EXPECT_EQ(b.folded, a.folded);
    }
}

TEST(DiagramDocument, AnUnplacedClassIsWrittenWithoutAPosition) {
    DiagramDocument read;
    ASSERT_TRUE(parseDiagram(writeDiagram(threeClasses()), read));
    EXPECT_FALSE(read.find("c:@S@Shape")->placed);
}

TEST(DiagramDocument, SavingAgainKeepsTheFilesCommentsAndLayout) {
    const std::string file =
        "// The shapes, for the design review.\n"
        "{\n"
        "  type: \"ClassDiagram\",\n"
        "  focus: \"c:@S@Canvas\",\n"
        "  view: { zoom: 1, scrollX: 0, scrollY: 0 },\n"
        "  classes: [\n"
        "    // where it all starts\n"
        "    { type: \"Class\", name: \"geo::Canvas\", id: \"c:@S@Canvas\", x: 0, y: 0 },\n"
        "    { type: \"Class\", name: \"geo::Shape\", id: \"c:@S@Shape\", x: 300, y: 0, folded: [\"private\"] },  // owned\n"
        "  ],\n"
        "}\n";
    DiagramDocument document;
    ASSERT_TRUE(parseDiagram(file, document));
    document.find("c:@S@Shape")->x = 340;
    const std::string saved = writeDiagram(document, file);
    EXPECT_NE(saved.find("// The shapes, for the design review."), std::string::npos) << saved;
    EXPECT_NE(saved.find("// where it all starts"), std::string::npos) << saved;
    EXPECT_NE(saved.find("// owned"), std::string::npos) << saved;
    EXPECT_NE(saved.find("x: 340"), std::string::npos) << saved;
    EXPECT_EQ(saved.find("x: 300"), std::string::npos) << saved;

    DiagramDocument again;
    ASSERT_TRUE(parseDiagram(saved, again));
    EXPECT_EQ(again.find("c:@S@Shape")->x, 340);
    EXPECT_EQ(writeDiagram(again, saved), saved) << "nothing changed: the same text";
}

TEST(DiagramDocument, AnOldFilesViewIsReadThenDroppedOnTheNextSave) {
    const std::string file =
        "{\n"
        "  type: \"ClassDiagram\",\n"
        "  // looked at closely\n"
        "  view: { zoom: 1.5, scrollX: 40, scrollY: -12.5 },\n"
        "  classes: [\n"
        "    { type: \"Class\", name: \"geo::Shape\", id: \"c:@S@Shape\", x: 300, y: 0 },\n"
        "  ],\n"
        "}\n";
    DiagramDocument document;
    ASSERT_TRUE(parseDiagram(file, document));
    EXPECT_TRUE(document.hasView);
    EXPECT_EQ(document.view.zoom, 1.5);
    EXPECT_EQ(document.view.scrollX, 40);
    EXPECT_EQ(document.view.scrollY, -12.5);

    const std::string saved = writeDiagram(document, file);
    EXPECT_EQ(saved.find("view"), std::string::npos) << saved;
    EXPECT_EQ(saved.find("zoom"), std::string::npos) << saved;
    EXPECT_NE(saved.find("x: 300"), std::string::npos) << saved;
    DiagramDocument again;
    ASSERT_TRUE(parseDiagram(saved, again));
    EXPECT_FALSE(again.hasView);
    EXPECT_EQ(again.find("c:@S@Shape")->x, 300);
}

TEST(DiagramDocument, AMovedBoxLandsOnWholeUnits) {
    DiagramDocument document = threeClasses();
    EXPECT_TRUE(document.moveTo("c:@S@Shape", 120.4, -33.6));
    const DiagramEntry& shape = *document.find("c:@S@Shape");
    EXPECT_TRUE(shape.placed);
    EXPECT_EQ(shape.x, 120);
    EXPECT_EQ(shape.y, -34);
    EXPECT_TRUE(document.moveTo("c:@S@Shape", 79.5, 0.49));
    EXPECT_EQ(document.find("c:@S@Shape")->x, 80);
    EXPECT_EQ(document.find("c:@S@Shape")->y, 0);
    const std::string text = writeDiagram(document);
    EXPECT_NE(text.find("x: 80, y: 0"), std::string::npos) << "no fractions in the file: " << text;
    EXPECT_FALSE(document.moveTo("c:@S@Nothing", 1, 1));
}

TEST(DiagramDocument, NotADiagram) {
    DiagramDocument document;
    std::string error;
    EXPECT_FALSE(parseDiagram("[1, 2]", document, &error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(parseDiagram("{ classes: 3 }", document, &error));
    EXPECT_TRUE(parseDiagram("{ classes: [ { id: 7 }, { name: \"no id\" } ] }", document)) << "bad entries are skipped";
    EXPECT_TRUE(document.classes.empty());
}

TEST(DiagramLayout, InheritanceGoesUpAndOwnershipLeftToRight) {
    DiagramDocument document = threeClasses();
    document.add("c:@S@Circle", "geo::Circle", false);
    document.add("c:@S@Square", "geo::Square", false);
    DiagramLayout::placeNew(document, sizes(), edges());
    const DiagramEntry& canvas = *document.find("c:@S@Canvas");
    const DiagramEntry& shape = *document.find("c:@S@Shape");
    const DiagramEntry& circle = *document.find("c:@S@Circle");
    const DiagramEntry& square = *document.find("c:@S@Square");
    const DiagramEntry& button = *document.find("c:@N@newui@S@Button");
    EXPECT_GT(shape.x, canvas.x + 220) << "what Canvas owns is right of it";
    EXPECT_GT(button.x, canvas.x + 220);
    EXPECT_GT(circle.y, shape.y + 100) << "derived classes below their base";
    EXPECT_GT(square.y, shape.y + 100);
    for (const DiagramEntry& a : document.classes) {
        EXPECT_TRUE(a.placed);
        for (const DiagramEntry& b : document.classes) {
            if (&a != &b) {
                EXPECT_FALSE(overlap(a, b)) << a.name << " / " << b.name;
            }
        }
    }
}

TEST(DiagramLayout, PlacedBoxesNeverMove) {
    DiagramDocument document = threeClasses();
    DiagramLayout::placeNew(document, sizes(), edges());
    // The user moves Shape somewhere odd, right where the layout would have put a new derived class.
    DiagramEntry& shape = *document.find("c:@S@Shape");
    shape.x = 1000;
    shape.y = 900;
    const DiagramDocument before = document;

    document.add("c:@S@Circle", "geo::Circle", false);
    document.add("c:@S@Square", "geo::Square", false);
    const std::vector<std::string> placed = DiagramLayout::placeNew(document, sizes(), edges());
    EXPECT_EQ(placed, (std::vector<std::string>{ "c:@S@Circle", "c:@S@Square" }));
    for (const DiagramEntry& old : before.classes) {
        const DiagramEntry& now = *document.find(old.id);
        EXPECT_EQ(now.x, old.x) << old.name;
        EXPECT_EQ(now.y, old.y) << old.name;
    }
    EXPECT_GT(document.find("c:@S@Circle")->y, 900 + 100) << "below Shape where it is now";
    EXPECT_FALSE(overlap(*document.find("c:@S@Circle"), *document.find("c:@S@Square")));

    // Re-layout is the one thing that moves them all.
    DiagramLayout::relayout(document, sizes(), edges());
    EXPECT_NE(document.find("c:@S@Shape")->x, 1000);
}
