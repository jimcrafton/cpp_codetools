// A light/dark switch with the IDE open (docs/ide-plan.md "Blockers before the delete", Theme). No input is sent: the switch
// is newui automation's darkMode command, and the looks are read from what each window drew.

#define NOMINMAX
#include "McpTestClient.h"
#include "GuiDriver.h"

#include <dwmapi.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;

constexpr unsigned char kColored = 128;

// What the window holding a view last drew.
struct Picture {
    std::vector<std::uint32_t> pixels;   // 0x00RRGGBB
    int width = 0;
    int height = 0;
    std::vector<unsigned char> luma;   // kColored: not a gray, so the accent (a selected tab, the status bar), the same in both modes
};

Picture pictureOf(guitest::App& app, const std::string& view, const fs::path& file) {
    guitest::Reply reply = app.ask("{\"cmd\":\"screenshot\",\"name\":\"" + view + "\",\"path\":\"" + file.generic_string() + "\"}");
    if (!reply.ok()) {
        throw std::runtime_error(reply.error());
    }
    Picture picture;
    HBITMAP bitmap = static_cast<HBITMAP>(::LoadImageW(nullptr, file.c_str(), IMAGE_BITMAP, 0, 0, LR_LOADFROMFILE | LR_CREATEDIBSECTION));
    if (bitmap == nullptr) {
        throw std::runtime_error("can't read " + file.string());
    }
    BITMAP info{};
    ::GetObjectW(bitmap, sizeof(info), &info);
    BITMAPINFO wanted{};
    wanted.bmiHeader = { sizeof(BITMAPINFOHEADER), info.bmWidth, -info.bmHeight, 1, 32, BI_RGB };
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(info.bmWidth) * info.bmHeight);
    HDC dc = ::GetDC(nullptr);
    ::GetDIBits(dc, bitmap, 0, info.bmHeight, pixels.data(), &wanted, DIB_RGB_COLORS);
    ::ReleaseDC(nullptr, dc);
    ::DeleteObject(bitmap);
    picture.width = info.bmWidth;
    picture.height = info.bmHeight;
    picture.pixels = pixels;
    for (const std::uint32_t p : pixels) {
        const int red = (p >> 16) & 255;
        const int green = (p >> 8) & 255;
        const int blue = p & 255;
        const int spread = (std::max)({ red, green, blue }) - (std::min)({ red, green, blue });
        picture.luma.push_back(spread > 60 ? kColored : static_cast<unsigned char>((red * 54 + green * 183 + blue * 19) >> 8));
    }
    return picture;
}

// The 16-pixel cells whose background (what most of the cell is) is of the other mode, as "x,y ...".
std::string strayCells(const Picture& picture, bool dark) {
    constexpr int kCell = 16;
    std::string out;
    for (int y = 0; y + kCell <= picture.height; y += kCell) {
        for (int x = 0; x + kCell <= picture.width; x += kCell) {
            int other = 0;
            for (int i = 0; i < kCell * kCell; ++i) {
                const unsigned char luma = picture.luma[static_cast<std::size_t>(y + i / kCell) * picture.width + x + i % kCell];
                other += (dark ? luma > kColored : luma < kColored) ? 1 : 0;
            }
            if (other > kCell * kCell * 3 / 4) {
                out += std::to_string(x) + "," + std::to_string(y) + " ";
            }
        }
    }
    return out;
}

bool darkTitleBar(HWND window) {
    BOOL dark = FALSE;
    return SUCCEEDED(::DwmGetWindowAttribute(window, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark, sizeof(dark))) && dark != FALSE;
}

HWND mainWindowOf(guitest::App& app) {
    struct Search {
        DWORD process;
        HWND found;
    } search{ app.processId(), nullptr };
    ::EnumWindows([](HWND window, LPARAM data) -> BOOL {
        auto* wanted = reinterpret_cast<Search*>(data);
        DWORD process = 0;
        ::GetWindowThreadProcessId(window, &process);
        if (process == wanted->process && ::IsWindowVisible(window) && (::GetWindowLongPtrW(window, GWL_STYLE) & WS_CAPTION) == WS_CAPTION) {
            wanted->found = window;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&search));
    return search.found;
}

}  // namespace

TEST(ThemeMcp, EveryViewFollowsASwitch) {
    const fs::path root = fs::canonical(fs::temp_directory_path()) / ("codetools_theme_" + std::to_string(::GetTickCount64()));
    fs::create_directories(root / "project");
    std::ofstream(root / "project" / "main.cpp", std::ios::binary) << "// A comment\nint main()\n{\n    return 42;\n}\n";
    std::ofstream(root / "settings.json5", std::ios::binary) << "{ mcp: { policy: \"full\" } }";
    const std::string pipe = "\\\\.\\pipe\\codetools-guitest-theme-" + std::to_string(::GetCurrentProcessId());
    {
        guitest::App app(CODETOOLS_EXE, { (root / "project").string(), "--session", (root / "session.json5").string(), "--settings",
                                          (root / "settings.json5").string(), "--mcp-pipe", pipe });
        guitest::McpClient client(pipe);
        client.call("open_document", "{\"path\":\"" + (root / "project" / "main.cpp").generic_string() + "\"}");
        app.find("cppEditorText");
        const fs::path keep = fs::path(CODETOOLS_EXE).parent_path();   // looked at by hand
        for (const std::string mode : { "light", "dark", "light", "dark" }) {   // the first is only where it starts from
            ASSERT_TRUE(app.ask("{\"cmd\":\"darkMode\",\"mode\":\"" + mode + "\"}").ok());
            app.waitIdle();
            ::Sleep(700);   // the posted restyle, and a frame drawn after it
            app.waitIdle();
            const bool dark = mode == "dark";
            const Picture window = pictureOf(app, "statusBar", keep / ("theme-" + mode + ".bmp"));
            EXPECT_EQ(strayCells(window, dark), "") << mode << ": the window, of " << window.width << "x" << window.height;
            const Picture text = pictureOf(app, "cppEditorText", keep / ("theme-" + mode + "-editor.bmp"));
            EXPECT_EQ(strayCells(text, dark), "") << mode << ": the editor";
            EXPECT_EQ(darkTitleBar(mainWindowOf(app)), dark) << mode;
        }
    }
    std::error_code ignored;
    fs::remove_all(root, ignored);
}

// The highlighted items of the menu bar, by what is drawn inside each one's edge against the empty end of the bar.
static std::string highlightedMenus(guitest::App& app, const fs::path& file) {
    const Picture window = pictureOf(app, "menuBar", file);
    const guitest::ScreenRect root = app.find("rootview");
    const guitest::ScreenRect bar = app.find("menuBar");
    const auto pixelAt = [&](double screenX, double screenY) {
        const int x = static_cast<int>(screenX - root.x);
        const int y = static_cast<int>(screenY - root.y);
        return window.pixels.at(static_cast<std::size_t>(y) * window.width + x) & 0xFFFFFFu;
    };
    const std::uint32_t plain = pixelAt(bar.x + bar.w - 20, bar.y + bar.h / 2);
    std::string out;
    guitest::Reply menus = app.ask("{\"cmd\":\"menuBar\",\"name\":\"menuBar\"}");
    for (const guitest::Reply& menu : menus.objects("menus")) {
        if (pixelAt(menu.number("x") + 6, menu.number("y") + menu.number("h") / 2) != plain) {
            out += menu.text("text") + " ";
        }
    }
    return out;
}

// Found by the user 2026-12-22: a menu opened and left kept its item (or another one) highlighted.
TEST(MenuBarGui, OnlyTheItemUnderThePointerIsHighlighted) {
    const fs::path root = fs::canonical(fs::temp_directory_path()) / ("codetools_menubar_" + std::to_string(::GetTickCount64()));
    fs::create_directories(root / "project");
    {
        guitest::App app(CODETOOLS_EXE, { (root / "project").string(), "--session", (root / "session.json5").string(), "--no-mcp" });
        const auto shown = [&]() {
            app.waitIdle();
            ::Sleep(200);
            return highlightedMenus(app, root / "bar.bmp");
        };
        const POINT away = app.find("explorerTree").center();
        app.hoverAt(away);
        EXPECT_EQ(shown(), "");
        for (const std::string menu : { "View", "Debug", "View" }) {
            app.openMenu("menuBar", menu);
            app.closeMenu();
            EXPECT_EQ(shown(), menu + " ") << "the pointer is still on it";
            app.openMenu("menuBar", menu);
            ::SetCursorPos(away.x, away.y);   // with the menu open, so the window sees no move (and the app answers nothing)
            ::Sleep(200);
            app.closeMenu();
            EXPECT_EQ(shown(), "") << menu;
        }
    }
    std::error_code ignored;
    fs::remove_all(root, ignored);
}
