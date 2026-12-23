#include "../extension/NativeEditControls/PropertyEditor.h"

#include <newui/controls.h>
#include <newui/graphics.h>
#include <newui/layout.h>
#include <newui/models.h>
#include <newui/reflection.h>
#include <newui/subview.h>
#include <newui/viewstyle.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <typeindex>

using namespace newui::reflection;

namespace
{
    // A plain, hand-registered enum - see EnumEditorRoundTripsThroughTheRealProperty.
    enum class Direction { North, East, South, West };

    void registerDirectionEnumOnce()
    {
        static bool registered = [] {
            EnumBuilder<Direction> builder("Direction");
            builder.addValue("North", 0).addValue("East", 1).addValue("South", 2).addValue("West", 3);
            ReflectionRegistry::registerEnum(builder.build());
            return true;
        }();
        (void)registered;
    }

    // A hand-registered flags enum (real bitmask combos, not just sequential small values - see
    // Enum::isFlags()'s own comment, reflection.h, for why that distinction has to be explicit)
    // - see FlagsEnumPropertyEditor's own tests. Mirrors newui::Anchor's own real shape (a
    // dedicated None=0 that isn't itself a real bit to toggle, then independent power-of-two
    // flags) without depending on newui's own reflection data being registered for this binary.
    enum class Modifiers { None = 0, Ctrl = 1, Shift = 2, Alt = 4 };

    void registerModifiersEnumOnce()
    {
        static bool registered = [] {
            EnumBuilder<Modifiers> builder("Modifiers");
            builder.addValue("None", 0).addValue("Ctrl", 1).addValue("Shift", 2).addValue("Alt", 4).flags(true);
            ReflectionRegistry::registerEnum(builder.build());
            return true;
        }();
        (void)registered;
    }

    // Hand-registered per-test, not a real newui/cpptools class - same
    // "small example class, registered by hand" pattern as newui's own
    // examples/reflection2.cpp. Isolated so this test doesn't depend on
    // exactly which real classes reflectgen happens to expose.
    struct Widget
    {
        bool enabled = false;
        int count = 0;
        float opacity = 0.0f;
        std::string label;
        std::vector<int> tags;  // no editor type registered for this - see UnregisteredTypeReturnsNullptr
        newui::Color tint;
        std::string iconPath;  // tagged "filepath" - see TagRegistrationWinsOverTheTypeWildcard
        newui::Point origin;
        newui::Size extent;
        newui::Rect bounds;
        Direction facing = Direction::North;
        Modifiers modifiers = Modifiers::None;
        newui::Font font;
        newui::gfx::Gradient gradient;  // getter/setter, identical addressability gap font had - see GradientPropertyEditorRegistersForTheGradientTypeWildcard

        bool isEnabled() const { return enabled; }
        void setEnabled(bool v) { enabled = v; }
        int getCount() const { return count; }
        void setCount(int v) { count = v; }
        float getOpacity() const { return opacity; }
        void setOpacity(float v) { opacity = v; }
        std::string getLabel() const { return label; }
        void setLabel(std::string v) { label = std::move(v); }
        std::vector<int> getTags() const { return tags; }
        void setTags(std::vector<int> v) { tags = std::move(v); }
        newui::Color getTint() const { return tint; }
        void setTint(newui::Color v) { tint = v; }
        std::string getIconPath() const { return iconPath; }
        void setIconPath(std::string v) { iconPath = std::move(v); }
        newui::Point getOrigin() const { return origin; }
        void setOrigin(newui::Point v) { origin = v; }
        newui::Size getExtent() const { return extent; }
        void setExtent(newui::Size v) { extent = v; }
        newui::Rect getBounds() const { return bounds; }
        void setBounds(newui::Rect v) { bounds = v; }
        Direction getFacing() const { return facing; }
        void setFacing(Direction v) { facing = v; }
        Modifiers getModifiers() const { return modifiers; }
        void setModifiers(Modifiers v) { modifiers = v; }
        newui::Font getFont() const { return font; }
        void setFont(newui::Font v) { font = v; }
        newui::gfx::Gradient getGradient() const { return gradient; }
        void setGradient(newui::gfx::Gradient v) { gradient = v; }
    };

    const Class* registerWidgetOnce()
    {
        registerDirectionEnumOnce();
        registerModifiersEnumOnce();
        static const Class* registered = [] {
            ClassBuilder<Widget> builder;
            builder.clazz()
                .property("enabled", Scope::Public, &Widget::isEnabled, &Widget::setEnabled)
                .property("count", Scope::Public, &Widget::getCount, &Widget::setCount)
                .property("opacity", Scope::Public, &Widget::getOpacity, &Widget::setOpacity)
                .property("label", Scope::Public, &Widget::getLabel, &Widget::setLabel)
                .property("tags", Scope::Public, &Widget::getTags, &Widget::setTags)
                .property("tint", Scope::Public, &Widget::getTint, &Widget::setTint)
                .property("iconPath", Scope::Public, &Widget::getIconPath, &Widget::setIconPath, {"filepath"})
                .property("origin", Scope::Public, &Widget::getOrigin, &Widget::setOrigin)
                .property("extent", Scope::Public, &Widget::getExtent, &Widget::setExtent)
                .property("bounds", Scope::Public, &Widget::getBounds, &Widget::setBounds)
                .property("facing", Scope::Public, &Widget::getFacing, &Widget::setFacing)
                .property("modifiers", Scope::Public, &Widget::getModifiers, &Widget::setModifiers)
                .property("font", Scope::Public, &Widget::getFont, &Widget::setFont)
                .property("gradient", Scope::Public, &Widget::getGradient, &Widget::setGradient);
            ReflectionRegistry::registerClass(builder);
            return classinfo(typeid(Widget));
        }();
        return registered;
    }

    const Property* findProperty(const Class* clazz, const std::string& name)
    {
        std::vector<const Property*> props;
        clazz->allProperties(props);
        for (const Property* p : props) {
            if (p->name() == name) {
                return p;
            }
        }
        return nullptr;
    }
}

class PropertyEditorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        widgetClass_ = registerWidgetOnce();
        CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    }

    const Class* widgetClass_ = nullptr;
    Widget widget_;
};

TEST_F(PropertyEditorTest, BoolEditorRoundTripsThroughTheRealProperty)
{
    const Property* prop = findProperty(widgetClass_, "enabled");
    ASSERT_NE(prop, nullptr);

    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    EXPECT_EQ(editor->valueAsString(), "false");
    editor->setValueFromString("true");
    EXPECT_TRUE(widget_.enabled);
    EXPECT_EQ(editor->valueAsString(), "true");
}

TEST_F(PropertyEditorTest, BoolEditorInvalidTextIsANoOp)
{
    const Property* prop = findProperty(widgetClass_, "enabled");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.enabled = true;
    editor->setValueFromString("not a bool");
    EXPECT_TRUE(widget_.enabled);
}

TEST_F(PropertyEditorTest, IntEditorRoundTripsThroughTheRealProperty)
{
    const Property* prop = findProperty(widgetClass_, "count");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("42");
    EXPECT_EQ(widget_.count, 42);
    EXPECT_EQ(editor->valueAsString(), "42");
}

TEST_F(PropertyEditorTest, FloatEditorRoundTripsThroughTheRealProperty)
{
    const Property* prop = findProperty(widgetClass_, "opacity");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("0.5");
    EXPECT_FLOAT_EQ(widget_.opacity, 0.5f);
}

TEST_F(PropertyEditorTest, StringEditorRoundTripsThroughTheRealProperty)
{
    const Property* prop = findProperty(widgetClass_, "label");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("hello");
    EXPECT_EQ(widget_.label, "hello");
    EXPECT_EQ(editor->valueAsString(), "hello");
}

// Confirms the shared, real registry (not a local, isolated one like
// TagRegistrationWinsOverTheTypeWildcard below) resolves "iconPath" (tagged "filepath") to the
// real FilePathPropertyEditor - the actual production path PropertiesGrid uses - not just that
// tag dispatch works in the abstract with a throwaway MarkerPathEditor.
TEST_F(PropertyEditorTest, FilePathTaggedPropertyResolvesToTheRealFilePathEditor)
{
    const Property* prop = findProperty(widgetClass_, "iconPath");
    ASSERT_NE(prop, nullptr);
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);
    EXPECT_NE(dynamic_cast<CodeToolsVsix::FilePathPropertyEditor*>(editor.get()), nullptr);
    EXPECT_EQ(editor->editStyle(), CodeToolsVsix::PropertyEditor::EditStyle::Dialog);

    widget_.iconPath = "icons/x.png";
    EXPECT_EQ(editor->valueAsString(), "icons/x.png");
}

TEST_F(PropertyEditorTest, ColorEditorRoundTripsThroughTheRealProperty)
{
    const Property* prop = findProperty(widgetClass_, "tint");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("#ff8800");
    EXPECT_EQ(editor->valueAsString(), "#ff8800ff");

    uint8_t rgb[3];
    widget_.tint.toRGB24(rgb);
    EXPECT_EQ(rgb[0], 0xff);
    EXPECT_EQ(rgb[1], 0x88);
    EXPECT_EQ(rgb[2], 0x00);
}

TEST_F(PropertyEditorTest, ColorEditorInvalidTextIsANoOp)
{
    const Property* prop = findProperty(widgetClass_, "tint");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.tint = newui::Color(1.0f, 0.0f, 0.0f);
    editor->setValueFromString("not a color");
    EXPECT_EQ(editor->valueAsString(), "#ff0000ff");
}

TEST_F(PropertyEditorTest, ColorEditorAcceptsANamedColorToo)
{
    const Property* prop = findProperty(widgetClass_, "tint");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    editor->setValueFromString("cornflowerblue");
    uint8_t rgb[3];
    widget_.tint.toRGB24(rgb);
    EXPECT_EQ(rgb[0], 0x64);
    EXPECT_EQ(rgb[1], 0x95);
    EXPECT_EQ(rgb[2], 0xed);
}

TEST_F(PropertyEditorTest, PointEditorRoundTripsThroughTheRealProperty)
{
    const Property* prop = findProperty(widgetClass_, "origin");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("12, 34");
    EXPECT_FLOAT_EQ(widget_.origin.x, 12.0f);
    EXPECT_FLOAT_EQ(widget_.origin.y, 34.0f);
    EXPECT_EQ(editor->valueAsString(), "12, 34");
}

TEST_F(PropertyEditorTest, PointEditorInvalidTextIsANoOp)
{
    const Property* prop = findProperty(widgetClass_, "origin");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.origin = newui::Point(1.0f, 2.0f);
    editor->setValueFromString("12");  // only one component
    EXPECT_FLOAT_EQ(widget_.origin.x, 1.0f);
    EXPECT_FLOAT_EQ(widget_.origin.y, 2.0f);
}

TEST_F(PropertyEditorTest, SizeEditorRoundTripsThroughTheRealProperty)
{
    const Property* prop = findProperty(widgetClass_, "extent");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("100, 50");
    EXPECT_FLOAT_EQ(widget_.extent.width, 100.0f);
    EXPECT_FLOAT_EQ(widget_.extent.height, 50.0f);
    EXPECT_EQ(editor->valueAsString(), "100, 50");
}

TEST_F(PropertyEditorTest, RectEditorRoundTripsThroughTheRealProperty)
{
    const Property* prop = findProperty(widgetClass_, "bounds");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("0, 10, 640, 460");
    EXPECT_FLOAT_EQ(widget_.bounds.left(), 0.0f);
    EXPECT_FLOAT_EQ(widget_.bounds.top(), 10.0f);
    EXPECT_FLOAT_EQ(widget_.bounds.width(), 640.0f);
    EXPECT_FLOAT_EQ(widget_.bounds.height(), 460.0f);
    EXPECT_EQ(editor->valueAsString(), "0, 10, 640, 460");
}

TEST_F(PropertyEditorTest, RectEditorInvalidTextIsANoOp)
{
    const Property* prop = findProperty(widgetClass_, "bounds");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.bounds = newui::Rect(1.0f, 2.0f, 3.0f, 4.0f);
    editor->setValueFromString("not, a, rect");
    EXPECT_FLOAT_EQ(widget_.bounds.left(), 1.0f);
    EXPECT_FLOAT_EQ(widget_.bounds.width(), 3.0f);
}

TEST_F(PropertyEditorTest, RectEditorReportsSubPropertiesEditStyleAndNames)
{
    const Property* prop = findProperty(widgetClass_, "bounds");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    EXPECT_EQ(editor->editStyle(), CodeToolsVsix::PropertyEditor::EditStyle::SubProperties);
    EXPECT_EQ(editor->subPropertyNames(), (std::vector<std::string>{"x", "y", "width", "height"}));
}

TEST_F(PropertyEditorTest, RectEditorSubPropertyRoundTripsOnlyThatOneComponent)
{
    const Property* prop = findProperty(widgetClass_, "bounds");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.bounds = newui::Rect(1.0f, 2.0f, 3.0f, 4.0f);
    EXPECT_EQ(editor->subPropertyValueAsString(0), "1");
    EXPECT_EQ(editor->subPropertyValueAsString(2), "3");

    editor->setSubPropertyValueFromString(2, "99");
    EXPECT_FLOAT_EQ(widget_.bounds.left(), 1.0f);   // untouched
    EXPECT_FLOAT_EQ(widget_.bounds.top(), 2.0f);    // untouched
    EXPECT_FLOAT_EQ(widget_.bounds.width(), 99.0f); // the one edited
    EXPECT_FLOAT_EQ(widget_.bounds.height(), 4.0f); // untouched
    EXPECT_EQ(editor->subPropertyValueAsString(2), "99");
}

TEST_F(PropertyEditorTest, RectEditorSubPropertyInvalidTextIsANoOp)
{
    const Property* prop = findProperty(widgetClass_, "bounds");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.bounds = newui::Rect(1.0f, 2.0f, 3.0f, 4.0f);
    editor->setSubPropertyValueFromString(0, "not a number");
    EXPECT_FLOAT_EQ(widget_.bounds.left(), 1.0f);
}

TEST_F(PropertyEditorTest, RectEditorSubPropertyEditIsUndoableAsTheWholeValue)
{
    const Property* prop = findProperty(widgetClass_, "bounds");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    newui::UndoStack undoStack;
    editor->setUndoStack(&undoStack);

    widget_.bounds = newui::Rect(1.0f, 2.0f, 3.0f, 4.0f);
    editor->setSubPropertyValueFromString(2, "99");
    EXPECT_FLOAT_EQ(widget_.bounds.width(), 99.0f);

    undoStack.undo();
    EXPECT_FLOAT_EQ(widget_.bounds.left(), 1.0f);
    EXPECT_FLOAT_EQ(widget_.bounds.width(), 3.0f);
}

TEST_F(PropertyEditorTest, FontEditorRoundTripsThroughTheRealProperty)
{
    const Property* prop = findProperty(widgetClass_, "font");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    editor->setValueFromString("Arial, 14");
    EXPECT_EQ(widget_.font.name(), "Arial");
    EXPECT_FLOAT_EQ(widget_.font.size(), 14.0f);
    EXPECT_EQ(editor->valueAsString(), "Arial, 14");
}

TEST_F(PropertyEditorTest, FontEditorInvalidTextIsANoOp)
{
    const Property* prop = findProperty(widgetClass_, "font");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.font.setName("Segoe UI");
    widget_.font.setSize(12.0f);
    editor->setValueFromString("no size here");
    EXPECT_EQ(widget_.font.name(), "Segoe UI");
    EXPECT_FLOAT_EQ(widget_.font.size(), 12.0f);
}

TEST_F(PropertyEditorTest, FontEditorReportsSubPropertiesEditStyleAndNames)
{
    const Property* prop = findProperty(widgetClass_, "font");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    EXPECT_EQ(editor->editStyle(), CodeToolsVsix::PropertyEditor::EditStyle::SubProperties);
    EXPECT_EQ(editor->subPropertyNames(),
        (std::vector<std::string>{"name", "size", "bold", "italic", "underlined", "strikeThrough"}));
    EXPECT_FALSE(editor->subPropertyIsBool(0));
    EXPECT_FALSE(editor->subPropertyIsBool(1));
    EXPECT_TRUE(editor->subPropertyIsBool(2));
    EXPECT_TRUE(editor->subPropertyIsBool(5));
}

TEST_F(PropertyEditorTest, FontEditorSubPropertyRoundTripsOnlyThatOneComponent)
{
    const Property* prop = findProperty(widgetClass_, "font");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.font.setName("Segoe UI");
    widget_.font.setSize(12.0f);
    EXPECT_EQ(editor->subPropertyValueAsString(0), "Segoe UI");
    EXPECT_EQ(editor->subPropertyValueAsString(1), "12");
    EXPECT_EQ(editor->subPropertyValueAsString(2), "false");

    editor->setSubPropertyValueFromString(2, "true");
    EXPECT_EQ(widget_.font.name(), "Segoe UI");   // untouched
    EXPECT_FLOAT_EQ(widget_.font.size(), 12.0f);  // untouched
    EXPECT_TRUE(widget_.font.bold());             // the one edited
    EXPECT_EQ(editor->subPropertyValueAsString(2), "true");
}

TEST_F(PropertyEditorTest, FontEditorSubPropertyInvalidTextIsANoOp)
{
    const Property* prop = findProperty(widgetClass_, "font");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.font.setSize(12.0f);
    editor->setSubPropertyValueFromString(1, "not a number");
    EXPECT_FLOAT_EQ(widget_.font.size(), 12.0f);
}

TEST_F(PropertyEditorTest, FontEditorSubPropertyEditIsUndoableAsTheWholeValue)
{
    const Property* prop = findProperty(widgetClass_, "font");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    newui::UndoStack undoStack;
    editor->setUndoStack(&undoStack);

    widget_.font.setName("Segoe UI");
    widget_.font.setSize(12.0f);
    editor->setSubPropertyValueFromString(1, "20");
    EXPECT_FLOAT_EQ(widget_.font.size(), 20.0f);

    undoStack.undo();
    EXPECT_EQ(widget_.font.name(), "Segoe UI");
    EXPECT_FLOAT_EQ(widget_.font.size(), 12.0f);
}

// Real, live-reported crash: picking an already-suffixed face name like "Trebuchet MS Bold" as
// the font *name* and separately ticking "bold" composes "Trebuchet MS Bold Bold" - not a real
// installed face, and painting with it used to crash the whole app. newui::Font now falls back to
// the nearest face it has (here the named one), so the edit commits and the font still draws.
TEST_F(PropertyEditorTest, FontEditorCommitsABoldEditOnAnAlreadyBoldFaceWhichFallsBackToThatFace)
{
    const std::vector<newui::SystemFontInfo>& fonts = newui::FontManager::listFonts();
    std::string alreadyBoldFace;
    for (const auto& info : fonts) {
        static const std::string kSuffix = " Bold";
        if (info.name.size() > kSuffix.size()
            && info.name.compare(info.name.size() - kSuffix.size(), kSuffix.size(), kSuffix) == 0) {
            alreadyBoldFace = info.name;
            break;
        }
    }
    if (alreadyBoldFace.empty()) {
        GTEST_SKIP() << "no installed font face ending in ' Bold' found on this machine";
    }

    const Property* prop = findProperty(widgetClass_, "font");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    widget_.font.setName(alreadyBoldFace);
    widget_.font.setBold(false);
    ASSERT_NE(widget_.font.blFont(), nullptr) << "test assumption: the face name alone must resolve";

    editor->setSubPropertyValueFromString(2, "true");  // "bold"

    EXPECT_TRUE(widget_.font.bold());
    EXPECT_EQ(widget_.font.name(), alreadyBoldFace);
    EXPECT_NE(widget_.font.blFont(), nullptr) << "must still have a font to paint with";
}

// A name with no installed face at all has nothing to fall back to: still a no-op.
TEST_F(PropertyEditorTest, FontEditorRejectsANameThatDoesNotResolve)
{
    const Property* prop = findProperty(widgetClass_, "font");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);
    const std::string before = widget_.font.name();

    editor->setSubPropertyValueFromString(0, "No Such Font Face 12345");  // "name"

    EXPECT_EQ(widget_.font.name(), before);
}

TEST_F(PropertyEditorTest, FontEditorCommitsABoldEditThatDoesResolve)
{
    const std::vector<newui::SystemFontInfo>& fonts = newui::FontManager::listFonts();
    bool hasArialBold = std::any_of(fonts.begin(), fonts.end(),
        [](const newui::SystemFontInfo& info) { return info.name == "Arial Bold"; });
    if (!hasArialBold) {
        GTEST_SKIP() << "this machine has no 'Arial Bold' font face installed";
    }

    const Property* prop = findProperty(widgetClass_, "font");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    widget_.font.setName("Arial");
    widget_.font.setBold(false);

    editor->setSubPropertyValueFromString(2, "true");  // "bold"

    EXPECT_TRUE(widget_.font.bold());
}

// gfx::Fill::gradient() has the identical addressability gap font had (a non-const getter, but
// also a real setGradient()) - see GradientPropertyEditor's own declaration comment
// (PropertyEditor.h) for the full reasoning. Registered the same type-only-wildcard way
// FontPropertyEditor is.
TEST_F(PropertyEditorTest, GradientEditorRegistersForTheGradientTypeWildcard)
{
    const Property* prop = findProperty(widgetClass_, "gradient");
    ASSERT_NE(prop, nullptr);

    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);
    EXPECT_NE(dynamic_cast<CodeToolsVsix::GradientPropertyEditor*>(editor.get()), nullptr);
}

TEST_F(PropertyEditorTest, GradientEditorReportsDialogEditStyle)
{
    const Property* prop = findProperty(widgetClass_, "gradient");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    EXPECT_EQ(editor->editStyle(), CodeToolsVsix::PropertyEditor::EditStyle::Dialog);
}

TEST_F(PropertyEditorTest, GradientEditorValueAsStringSummarizesKindAndStopCount)
{
    const Property* prop = findProperty(widgetClass_, "gradient");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    widget_.gradient.setKind(newui::gfx::GradientKind::Linear);
    widget_.gradient.stops().push_back(newui::gfx::GradientStop(0.0f, newui::Color()));
    widget_.gradient.stops().push_back(newui::gfx::GradientStop(1.0f, newui::Color()));
    EXPECT_EQ(editor->valueAsString(), "Linear \xC2\xB7 2 stops");
}

// Dialog-only editing - there's no sensible single-line text form to type a whole gradient into
// (see GradientPropertyEditor::parseValue()'s own comment).
TEST_F(PropertyEditorTest, GradientEditorParseValueAlwaysRejectsText)
{
    const Property* prop = findProperty(widgetClass_, "gradient");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    EXPECT_FALSE(editor->parseValue("anything").has_value());
}

TEST_F(PropertyEditorTest, EnumEditorRoundTripsThroughTheRealProperty)
{
    // No registerEditor() call anywhere registers Direction specifically -
    // this exercises PropertyEditorRegistry::createEditor()'s generic
    // ReflectionRegistry::getEnum() fallback (see EnumPropertyEditor's own
    // comment), not a per-type wildcard.
    const Property* prop = findProperty(widgetClass_, "facing");
    ASSERT_NE(prop, nullptr);
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    EXPECT_EQ(editor->valueAsString(), "North");
    EXPECT_EQ(editor->dropdownValues(), (std::vector<std::string>{"North", "East", "South", "West"}));

    editor->setValueFromString("South");
    EXPECT_EQ(widget_.facing, Direction::South);
    EXPECT_EQ(editor->valueAsString(), "South");
}

TEST_F(PropertyEditorTest, EnumEditorInvalidTextIsANoOp)
{
    const Property* prop = findProperty(widgetClass_, "facing");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.facing = Direction::East;
    editor->setValueFromString("not a direction");
    EXPECT_EQ(widget_.facing, Direction::East);
}

// ---------------------------------------------------------------------------
// FlagsEnumPropertyEditor - PropertyEditorRegistry::createEditor()'s enum fallback routes here
// instead of EnumPropertyEditor once ReflectionRegistry::getEnum(property->type())->isFlags() is
// true (Modifiers, registered above with .flags(true) - mirrors newui::Anchor's own real shape).
// ---------------------------------------------------------------------------

TEST_F(PropertyEditorTest, FlagsEnumEditorIsSelectedInsteadOfThePlainEnumEditor)
{
    const Property* prop = findProperty(widgetClass_, "modifiers");
    ASSERT_NE(prop, nullptr);
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    EXPECT_EQ(editor->editStyle(), CodeToolsVsix::PropertyEditor::EditStyle::SubProperties);
    // None (value 0) is excluded - it isn't a real bit to toggle, same as Enum::decompose()'s own
    // zero-candidate skip (reflection.h).
    EXPECT_EQ(editor->subPropertyNames(), (std::vector<std::string>{"Ctrl", "Shift", "Alt"}));
    EXPECT_TRUE(editor->subPropertyIsBool(0));
}

TEST_F(PropertyEditorTest, FlagsEnumEditorReadsEachBitIndependently)
{
    const Property* prop = findProperty(widgetClass_, "modifiers");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.modifiers = static_cast<Modifiers>(static_cast<int>(Modifiers::Ctrl) | static_cast<int>(Modifiers::Alt));
    EXPECT_EQ(editor->subPropertyValueAsString(0), "true");   // Ctrl
    EXPECT_EQ(editor->subPropertyValueAsString(1), "false");  // Shift
    EXPECT_EQ(editor->subPropertyValueAsString(2), "true");   // Alt
    EXPECT_EQ(editor->valueAsString(), "Ctrl | Alt");
}

TEST_F(PropertyEditorTest, FlagsEnumEditorSetsOneBitWithoutDisturbingTheOthers)
{
    const Property* prop = findProperty(widgetClass_, "modifiers");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    widget_.modifiers = Modifiers::Ctrl;
    editor->setSubPropertyValueFromString(1, "true");  // check Shift too
    EXPECT_EQ(widget_.modifiers, static_cast<Modifiers>(static_cast<int>(Modifiers::Ctrl) | static_cast<int>(Modifiers::Shift)));

    editor->setSubPropertyValueFromString(0, "false");  // uncheck Ctrl
    EXPECT_EQ(widget_.modifiers, Modifiers::Shift);
}

TEST_F(PropertyEditorTest, FlagsEnumEditorSubPropertyEditIsUndoableAsTheWholeValue)
{
    const Property* prop = findProperty(widgetClass_, "modifiers");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    newui::UndoStack undoStack;
    editor->setUndoStack(&undoStack);

    widget_.modifiers = Modifiers::Ctrl;
    editor->setSubPropertyValueFromString(1, "true");  // check Shift
    EXPECT_EQ(widget_.modifiers, static_cast<Modifiers>(static_cast<int>(Modifiers::Ctrl) | static_cast<int>(Modifiers::Shift)));

    undoStack.undo();
    EXPECT_EQ(widget_.modifiers, Modifiers::Ctrl);
}

TEST_F(PropertyEditorTest, FlagsEnumEditorValueAsStringRoundTripsThroughParseValue)
{
    const Property* prop = findProperty(widgetClass_, "modifiers");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    editor->setValueFromString("Ctrl | Shift");
    EXPECT_EQ(widget_.modifiers, static_cast<Modifiers>(static_cast<int>(Modifiers::Ctrl) | static_cast<int>(Modifiers::Shift)));
    EXPECT_EQ(editor->valueAsString(), "Ctrl | Shift");
}

namespace
{
    // Minimal editor just to prove tag dispatch picked a *different* class
    // than the std::string wildcard (StringPropertyEditor) would.
    class MarkerPathEditor : public CodeToolsVsix::PropertyEditor
    {
    public:
        using CodeToolsVsix::PropertyEditor::PropertyEditor;
        std::string valueAsString() const override { return "marker:" + std::any_cast<std::string>(rawValue()); }
        std::optional<std::any> parseValue(const std::string& text) const override { return std::any(text); }
    };
}

TEST_F(PropertyEditorTest, TagRegistrationWinsOverTheTypeWildcard)
{
    const Property* prop = findProperty(widgetClass_, "iconPath");
    ASSERT_NE(prop, nullptr);
    EXPECT_EQ(prop->tags(), (std::vector<std::string>{"filepath"}));

    CodeToolsVsix::PropertyEditorRegistry registry;  // local, not instance() - same isolation lesson
    registry.registerBuiltinEditors();
    registry.registerEditor("filepath",
        [](const Property* p, void* instance) { return std::make_unique<MarkerPathEditor>(p, instance); });

    auto editor = registry.createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    widget_.iconPath = "icons/x.png";
    EXPECT_EQ(editor->valueAsString(), "marker:icons/x.png");
}

TEST_F(PropertyEditorTest, UntaggedPropertyStillFallsThroughToTheTypeWildcard)
{
    // "label" has no tags at all - a registry that only knows the
    // "filepath" tag must still resolve it via the ordinary std::string
    // wildcard, not fail or pick the tagged editor by mistake.
    const Property* prop = findProperty(widgetClass_, "label");
    ASSERT_TRUE(prop->tags().empty());

    CodeToolsVsix::PropertyEditorRegistry registry;
    registry.registerBuiltinEditors();
    registry.registerEditor("filepath",
        [](const Property* p, void* instance) { return std::make_unique<MarkerPathEditor>(p, instance); });

    auto editor = registry.createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    widget_.label = "hello";
    EXPECT_EQ(editor->valueAsString(), "hello");  // plain StringPropertyEditor, not "marker:hello"
}

TEST_F(PropertyEditorTest, NarrowerClassAndNameSpecificRegistrationWinsOverTheWildcard)
{
    const Property* prop = findProperty(widgetClass_, "count");

    // A local registry, not the shared instance() singleton - registering
    // a StringPropertyEditor override for "count" there would otherwise
    // leak into every later test in this binary that also touches "count"
    // (real bug, caught the hard way: it did, until this was a local
    // instance instead - see ComponentEditorRegistry's own tests, which
    // already avoid the singleton for exactly this reason).
    CodeToolsVsix::PropertyEditorRegistry registry;
    registry.registerBuiltinEditors();
    registry.registerEditor(
        std::type_index(typeid(int)),
        [](const Property* p, void* instance) { return std::make_unique<CodeToolsVsix::StringPropertyEditor>(p, instance); },
        widgetClass_, "count");

    auto editor = registry.createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);
    EXPECT_EQ(editor->editStyle(), CodeToolsVsix::PropertyEditor::EditStyle::None);
}

TEST_F(PropertyEditorTest, UnregisteredTypeReturnsNullptr)
{
    // "tags" (std::vector<int>) has no registered editor at all, unlike
    // bool/int/float/std::string - createEditor() must return nullptr, not
    // crash or silently pick something unrelated.
    const Property* prop = findProperty(widgetClass_, "tags");
    ASSERT_NE(prop, nullptr);

    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    EXPECT_EQ(editor, nullptr);
}

TEST_F(PropertyEditorTest, WithNoUndoStackAttachedCommitsDirectlyLikeBefore)
{
    const Property* prop = findProperty(widgetClass_, "count");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    EXPECT_EQ(editor->undoStack(), nullptr);
    editor->setValueFromString("7");
    EXPECT_EQ(widget_.count, 7);
}

TEST_F(PropertyEditorTest, WithAnUndoStackAttachedTheEditIsUndoable)
{
    const Property* prop = findProperty(widgetClass_, "count");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    newui::UndoStack undoStack;
    editor->setUndoStack(&undoStack);
    EXPECT_EQ(editor->undoStack(), &undoStack);

    widget_.count = 3;
    editor->setValueFromString("9");
    EXPECT_EQ(widget_.count, 9);
    EXPECT_TRUE(undoStack.canUndo());

    undoStack.undo();
    EXPECT_EQ(widget_.count, 3);

    undoStack.redo();
    EXPECT_EQ(widget_.count, 9);
}

TEST_F(PropertyEditorTest, InvalidTextWithAnUndoStackAttachedPushesNothing)
{
    const Property* prop = findProperty(widgetClass_, "count");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    newui::UndoStack undoStack;
    editor->setUndoStack(&undoStack);

    widget_.count = 3;
    editor->setValueFromString("not a number");
    EXPECT_EQ(widget_.count, 3);
    EXPECT_FALSE(undoStack.canUndo());
}

TEST_F(PropertyEditorTest, PushedActionDescriptionNamesTheProperty)
{
    const Property* prop = findProperty(widgetClass_, "label");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);

    newui::UndoStack undoStack;
    editor->setUndoStack(&undoStack);

    editor->setValueFromString("hello");
    EXPECT_EQ(undoStack.undoDescription(), "Change label");
}

// LayoutPropertyEditor/ViewStylePropertyEditor tests - against real newui::View subclasses (not
// the isolated Widget fixture above), since these two editors are registered at
// typeid(newui::Layout)/typeid(newui::ViewStyle) and only reachable through newui's own real,
// generated reflection data for View::layout()/style() (registerReflectionData(), already run
// once globally for this whole binary - see test_component_editor.cpp's own ::testing::
// Environment). editAsync() itself is never called here - same untestable-by-design contract
// every other EditStyle::Dialog editor's real UI has (it creates a real WS_POPUP window; see
// PropertyEditor.h's plan notes on why - verify visually via testharness.exe instead).
namespace
{
    const Property* findViewProperty(const newui::View& view, const std::string& name)
    {
        const Class* clazz = classinfo(std::type_index(typeid(view)));
        if (clazz == nullptr) {
            return nullptr;
        }
        std::vector<const Property*> props;
        clazz->allProperties(props);
        for (const Property* p : props) {
            if (p->name() == name) {
                return p;
            }
        }
        return nullptr;
    }
}

TEST(LayoutPropertyEditorTest, RegistryResolvesTheRealLayoutPropertyToThisEditor)
{
    // Unlike PropertyEditorTest's TEST_F fixture (SetUp() below), a plain TEST() never calls
    // this - and since PropertyEditorRegistry::instance() is a shared, whole-binary singleton
    // guarded by its own builtinsRegistered_ (harmless/no-op on a repeat call), this can't be
    // skipped just because some other test in the binary happened to call it first.
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();

    newui::SubView view;
    const Property* prop = findViewProperty(view, "layout");
    ASSERT_NE(prop, nullptr);

    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(
        prop, classinfo(std::type_index(typeid(view))), &view);
    ASSERT_NE(editor, nullptr);
    EXPECT_NE(dynamic_cast<CodeToolsVsix::LayoutPropertyEditor*>(editor.get()), nullptr);
    EXPECT_EQ(editor->editStyle(), CodeToolsVsix::PropertyEditor::EditStyle::Dialog);
}

TEST(LayoutPropertyEditorTest, ValueAsStringIsNoneForAViewWithNoLayoutAttached)
{
    newui::SubView view;
    const Property* prop = findViewProperty(view, "layout");
    ASSERT_NE(prop, nullptr);
    CodeToolsVsix::LayoutPropertyEditor editor(prop, &view);
    EXPECT_EQ(editor.valueAsString(), "(none)");
}

// The real regression this guards against - see this editor's own class comment
// (PropertyEditor.h): reading through rawValue()/property_->get() instead of getClass() would
// either throw (Layout isn't copy-constructible, so TypedProperty::get()'s PtrGetter branch is
// compiled out entirely - always returns an empty std::any) or, for a copyable PtrGetter
// property, silently show the sliced *base* class name instead of the true runtime subclass.
TEST(LayoutPropertyEditorTest, ValueAsStringReflectsTheTrueRuntimeSubclassNotTheDeclaredBase)
{
    newui::SubView view;
    view.setLayout(std::make_unique<newui::FlexLayout>(newui::Orientation::Vertical));
    const Property* prop = findViewProperty(view, "layout");
    ASSERT_NE(prop, nullptr);
    CodeToolsVsix::LayoutPropertyEditor editor(prop, &view);
    EXPECT_EQ(editor.valueAsString(), "FlexLayout");
}

TEST(ViewStylePropertyEditorTest, RegistryResolvesTheRealStylePropertyToThisEditor)
{
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();

    newui::SubView view;
    const Property* prop = findViewProperty(view, "style");
    ASSERT_NE(prop, nullptr);

    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(
        prop, classinfo(std::type_index(typeid(view))), &view);
    ASSERT_NE(editor, nullptr);
    EXPECT_NE(dynamic_cast<CodeToolsVsix::ViewStylePropertyEditor*>(editor.get()), nullptr);
    EXPECT_EQ(editor->editStyle(), CodeToolsVsix::PropertyEditor::EditStyle::Dialog);
}

// Button::Button() installs a real ThemedButtonStyle (controls.cpp), not the plain declared
// ViewStyle base - same "true runtime class, not the sliced declared type" regression
// LayoutPropertyEditor's own equivalent test above guards against.
TEST(ViewStylePropertyEditorTest, ValueAsStringReflectsTheTrueRuntimeSubclassNotTheDeclaredBase)
{
    newui::Button button;
    const Property* prop = findViewProperty(button, "style");
    ASSERT_NE(prop, nullptr);
    CodeToolsVsix::ViewStylePropertyEditor editor(prop, &button);
    EXPECT_EQ(editor.valueAsString(), "ThemedButtonStyle");
}

TEST_F(PropertyEditorTest, ColorEditorShowsTheNullColorAsNoneAndAcceptsNoneBack)
{
    const Property* prop = findProperty(widgetClass_, "tint");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(prop, widgetClass_, &widget_);
    ASSERT_NE(editor, nullptr);

    widget_.tint = newui::Color::null();
    EXPECT_EQ(editor->valueAsString(), "none");

    widget_.tint = newui::Color(1.0f, 0.0f, 0.0f, 1.0f);
    EXPECT_NE(editor->valueAsString(), "none");
    editor->setValueFromString("none");
    EXPECT_TRUE(widget_.tint.isNull());
    EXPECT_EQ(editor->valueAsString(), "none");

    widget_.tint = newui::Color(1.0f, 0.0f, 0.0f, 1.0f);
    editor->setValueFromString("Null");
    EXPECT_TRUE(widget_.tint.isNull());
}

// ---------------------------------------------------------------------------
// GridLayout rows / columns as one line of text.
// ---------------------------------------------------------------------------

TEST(GridTracksText, FormatsEachTrackKindAndParsesItBack)
{
    using CodeToolsVsix::GridTracksPropertyEditor;
    std::vector<newui::GridTrack> tracks = {
        { newui::GridTrackKind::Fixed, 40.0f },
        { newui::GridTrackKind::Star, 1.0f },
        { newui::GridTrackKind::Star, 2.0f },
        { newui::GridTrackKind::Star, 0.5f },
        { newui::GridTrackKind::Auto, 0.0f },
    };
    EXPECT_EQ(GridTracksPropertyEditor::format(tracks), "40px, *, 2*, 0.5*, Auto");

    auto parsed = GridTracksPropertyEditor::parse(GridTracksPropertyEditor::format(tracks));
    ASSERT_TRUE(parsed.has_value());
    ASSERT_EQ(parsed->size(), tracks.size());
    for (std::size_t i = 0; i < tracks.size(); ++i) {
        EXPECT_EQ((*parsed)[i].kind, tracks[i].kind) << i;
        EXPECT_FLOAT_EQ((*parsed)[i].value, tracks[i].value) << i;
    }
}

// "2" in a rows field means two rows (the user typed 2 x 2 and got two 2-pixel tracks); pixels need "px".
TEST(GridTracksText, ALoneWholeNumberIsATrackCount)
{
    using CodeToolsVsix::GridTracksPropertyEditor;
    auto two = GridTracksPropertyEditor::parse(" 2 ");
    ASSERT_TRUE(two.has_value());
    ASSERT_EQ(two->size(), 2u);
    EXPECT_EQ((*two)[0].kind, newui::GridTrackKind::Star);
    EXPECT_EQ((*two)[1].kind, newui::GridTrackKind::Star);
    EXPECT_TRUE(GridTracksPropertyEditor::parse("0")->empty());

    auto pixels = GridTracksPropertyEditor::parse("40px");
    ASSERT_TRUE(pixels.has_value());
    ASSERT_EQ(pixels->size(), 1u);
    EXPECT_EQ((*pixels)[0].kind, newui::GridTrackKind::Fixed);
    EXPECT_FLOAT_EQ((*pixels)[0].value, 40.0f);

    EXPECT_FALSE(GridTracksPropertyEditor::parse("5000").has_value());
}

TEST(GridTracksText, ParsingIsForgivingAboutCaseSpacesAndPixelUnitsButRejectsNonsenseWhole)
{
    using CodeToolsVsix::GridTracksPropertyEditor;
    auto loose = GridTracksPropertyEditor::parse("  AUTO ,40px,  3* ");
    ASSERT_TRUE(loose.has_value());
    ASSERT_EQ(loose->size(), 3u);
    EXPECT_EQ((*loose)[0].kind, newui::GridTrackKind::Auto);
    EXPECT_EQ((*loose)[1].kind, newui::GridTrackKind::Fixed);
    EXPECT_FLOAT_EQ((*loose)[1].value, 40.0f);
    EXPECT_FLOAT_EQ((*loose)[2].value, 3.0f);

    auto none = GridTracksPropertyEditor::parse("   ");
    ASSERT_TRUE(none.has_value());
    EXPECT_TRUE(none->empty());                       // blank = no tracks

    for (const char* bad : { "40,,*", "abc", "-5", "0*", "*2", "40 60", "auto, nope", "," }) {
        EXPECT_FALSE(GridTracksPropertyEditor::parse(bad).has_value()) << bad;
    }
}

TEST(GridTracksText, TheEditorReadsAndWritesARealGridLayoutsTracksUndoably)
{
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    newui::GridLayout layout;
    layout.addFixedRow(40.0f);

    const Class* gridClass = classinfo(typeid(newui::GridLayout));
    const Property* rows = findProperty(gridClass, "rows");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(rows, gridClass, &layout);
    ASSERT_NE(editor, nullptr);
    newui::UndoStack undo;
    editor->setUndoStack(&undo);

    EXPECT_EQ(editor->editStyle(), CodeToolsVsix::PropertyEditor::EditStyle::Dialog);   // a list: edited in a dialog
    EXPECT_EQ(editor->valueAsString(), "1 row: 40px");
    editor->setValueFromString("Auto, *, 2*");
    ASSERT_EQ(layout.rows().size(), 3u);
    EXPECT_EQ(layout.rows()[0].kind, newui::GridTrackKind::Auto);
    EXPECT_FLOAT_EQ(layout.rows()[2].value, 2.0f);

    editor->setValueFromString("40,,");           // unparseable: nothing changes
    EXPECT_EQ(layout.rows().size(), 3u);

    undo.undo();
    ASSERT_EQ(layout.rows().size(), 1u);
    EXPECT_FLOAT_EQ(layout.rows()[0].value, 40.0f);
}

TEST(GridTracksText, TheSummarySaysHowManyAndWhichKind)
{
    using CodeToolsVsix::GridTracksPropertyEditor;
    EXPECT_EQ(GridTracksPropertyEditor::summary({}, true), "no rows (one cell)");
    EXPECT_EQ(GridTracksPropertyEditor::summary({ {}, {} }, false), "2 columns: *, *");
    EXPECT_EQ(GridTracksPropertyEditor::summary({ { newui::GridTrackKind::Auto, 0.0f } }, true), "1 row: Auto");
}

TEST(StringListText, FormatsWithSemicolonsAndParsesTrimmingAndDroppingBlanks)
{
    using CodeToolsVsix::StringListPropertyEditor;
    EXPECT_EQ(StringListPropertyEditor::format({ "Red", "Green", "Blue" }), "Red; Green; Blue");
    EXPECT_EQ(StringListPropertyEditor::format({}), "");

    EXPECT_EQ(StringListPropertyEditor::parse("Red; Green; Blue"),
        (std::vector<std::string>{ "Red", "Green", "Blue" }));
    EXPECT_EQ(StringListPropertyEditor::parse("  a ;; b  ;  "), (std::vector<std::string>{ "a", "b" }));
    EXPECT_TRUE(StringListPropertyEditor::parse("   ").empty());
    EXPECT_EQ(StringListPropertyEditor::parse("one item, with a comma"),
        (std::vector<std::string>{ "one item, with a comma" }));
}

TEST(StringListText, TheEditorEditsAStringListModelsItemsUndoablyAndNotifiesTheModel)
{
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    newui::StringListModel model;
    model.items() = { "a", "b" };
    int changes = 0;
    model.onChanged.add([&changes](newui::Model&) { ++changes; return newui::SyncReturn::Handled; });

    const Class* modelClass = classinfo(typeid(newui::StringListModel));
    const Property* items = findProperty(modelClass, "items");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(items, modelClass, &model);
    ASSERT_NE(editor, nullptr);
    EXPECT_NE(dynamic_cast<CodeToolsVsix::StringListPropertyEditor*>(editor.get()), nullptr);
    newui::UndoStack undo;
    editor->setUndoStack(&undo);

    EXPECT_EQ(editor->valueAsString(), "a; b");
    editor->setValueFromString("x; y; z");
    EXPECT_EQ(model.items(), (std::vector<std::string>{ "x", "y", "z" }));
    EXPECT_EQ(changes, 1);   // written through the container, so the editor must tell the model itself

    undo.undo();
    EXPECT_EQ(model.items(), (std::vector<std::string>{ "a", "b" }));
    EXPECT_EQ(changes, 2);
}

TEST(TreeRowsText, FormatsWithDepthChevronsAndParsesThemBack)
{
    using CodeToolsVsix::TreeRowsPropertyEditor;
    std::vector<newui::TreeRow> rows = {
        { 0, "Fruits" }, { 1, "Apple" }, { 1, "Banana" }, { 0, "Vegetables" },
    };
    EXPECT_EQ(TreeRowsPropertyEditor::format(rows), "Fruits; >Apple; >Banana; Vegetables");
    EXPECT_EQ(TreeRowsPropertyEditor::format({}), "");

    auto parsed = TreeRowsPropertyEditor::parse("Fruits; >Apple; >Banana; Vegetables");
    ASSERT_EQ(parsed.size(), rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
        EXPECT_EQ(parsed[i].depth, rows[i].depth) << i;
        EXPECT_EQ(parsed[i].text, rows[i].text) << i;
    }

    auto deeper = TreeRowsPropertyEditor::parse("  Fruits ;  >> Gala ; ;  >Apple  ");
    ASSERT_EQ(deeper.size(), 3u);   // the blank entry between ';;' is dropped, same as StringListText
    EXPECT_EQ(deeper[0].depth, 0u);
    EXPECT_EQ(deeper[0].text, "Fruits");
    EXPECT_EQ(deeper[1].depth, 2u);
    EXPECT_EQ(deeper[1].text, "Gala");
    EXPECT_EQ(deeper[2].depth, 1u);
    EXPECT_EQ(deeper[2].text, "Apple");

    EXPECT_TRUE(TreeRowsPropertyEditor::parse("   ").empty());
}

TEST(TreeRowsText, TheEditorEditsAStringTreeModelsRowsUndoablyAndNotifiesTheModel)
{
    CodeToolsVsix::PropertyEditorRegistry::instance().registerBuiltinEditors();
    newui::StringTreeModel model;
    model.rows() = { { 0, "a" }, { 1, "b" } };
    int changes = 0;
    model.onChanged.add([&changes](newui::Model&) { ++changes; return newui::SyncReturn::Handled; });

    const Class* modelClass = classinfo(typeid(newui::StringTreeModel));
    const Property* rows = findProperty(modelClass, "rows");
    auto editor = CodeToolsVsix::PropertyEditorRegistry::instance().createEditor(rows, modelClass, &model);
    ASSERT_NE(editor, nullptr);
    EXPECT_NE(dynamic_cast<CodeToolsVsix::TreeRowsPropertyEditor*>(editor.get()), nullptr);
    newui::UndoStack undo;
    editor->setUndoStack(&undo);

    EXPECT_EQ(editor->valueAsString(), "a; >b");
    editor->setValueFromString("x; >y; z");
    ASSERT_EQ(model.rows().size(), 3u);
    EXPECT_EQ(model.rows()[1].depth, 1u);
    EXPECT_EQ(model.childCount({0}), 1u);   // "y" really nests under "x", not just three flat rows
    EXPECT_EQ(changes, 1);   // written through the container, so the editor must tell the model itself

    undo.undo();
    ASSERT_EQ(model.rows().size(), 2u);
    EXPECT_EQ(model.rows()[1].text, "b");
    EXPECT_EQ(changes, 2);
}
