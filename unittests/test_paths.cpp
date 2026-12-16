// paths: classifying paths by where they really lead (docs/ide-mcp-security.md §2).
#include <paths/paths.h>

#include <gtest/gtest.h>

#include <windows.h>
#include <winioctl.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>

using paths::CheckedPath;
using paths::LocalPath;
using paths::PathKind;
using paths::SymbolPath;

namespace {

PathKind kindOf(const wchar_t* text) {
    return CheckedPath::check(text).kind();
}

// Q: is a mapped network drive; every other letter is asked of Windows.
unsigned fakeDriveType(wchar_t letter) {
    if (letter == L'Q') {
        return DRIVE_REMOTE;
    }
    const wchar_t root[] = {letter, L':', L'\\', L'\0'};
    return ::GetDriveTypeW(root);
}

struct FakeMappedDrive {
    FakeMappedDrive() { previous = paths::setDriveTypeFunction(&fakeDriveType); }
    ~FakeMappedDrive() { paths::setDriveTypeFunction(previous); }
    paths::DriveTypeFunction previous = nullptr;
};

// A temp folder, removed afterwards (links first, so their targets are left alone).
struct TempFolder {
    std::filesystem::path root = std::filesystem::temp_directory_path() / ("paths_test_" + std::to_string(::GetCurrentProcessId()));
    std::vector<std::filesystem::path> links;
    TempFolder() {
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root / "real" / "sub");
    }
    ~TempFolder() {
        for (const auto& link : links) {
            ::RemoveDirectoryW(link.c_str());
            ::DeleteFileW(link.c_str());
        }
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};

} // namespace

TEST(Paths, EachKind) {
    EXPECT_EQ(kindOf(L""), PathKind::Empty);
    EXPECT_EQ(kindOf(L"C:\\Windows"), PathKind::LocalDrive);
    EXPECT_EQ(kindOf(L"c:/windows/system32"), PathKind::LocalDrive);
    EXPECT_EQ(kindOf(L"C:\\no\\such\\folder\\x.pdb"), PathKind::LocalDrive) << "need not exist";
    EXPECT_EQ(kindOf(L"\\\\?\\C:\\Windows"), PathKind::LocalDrive);
    EXPECT_EQ(kindOf(L"\\??\\C:\\Windows"), PathKind::LocalDrive);

    EXPECT_EQ(kindOf(L"\\\\server\\share\\x.pdb"), PathKind::Unc);
    EXPECT_EQ(kindOf(L"//server/share/x.pdb"), PathKind::Unc);
    EXPECT_EQ(kindOf(L"\\\\?\\UNC\\server\\share\\x.pdb"), PathKind::Unc);
    EXPECT_EQ(kindOf(L"\\??\\UNC\\server\\share\\x.pdb"), PathKind::Unc);
    EXPECT_EQ(kindOf(L"\\\\127.0.0.1\\x\\y.pdb"), PathKind::Unc);

    EXPECT_EQ(kindOf(L"\\\\.\\pipe\\x"), PathKind::Device);
    EXPECT_EQ(kindOf(L"\\\\.\\C:"), PathKind::Device);
    EXPECT_EQ(kindOf(L"\\\\?\\GLOBALROOT\\Device\\Mup\\server\\share"), PathKind::Device);
    EXPECT_EQ(kindOf(L"\\??\\Volume{00000000-0000-0000-0000-000000000000}\\x"), PathKind::Device);

    EXPECT_EQ(kindOf(L"https://msdl.microsoft.com/download/symbols"), PathKind::Url);
    EXPECT_EQ(kindOf(L"file://server/share"), PathKind::Url);

    EXPECT_EQ(kindOf(L"syms"), PathKind::Relative);
    EXPECT_EQ(kindOf(L"..\\syms"), PathKind::Relative);
    EXPECT_EQ(kindOf(L"\\syms"), PathKind::Relative) << "the current drive's root";
    EXPECT_EQ(kindOf(L"C:syms"), PathKind::Relative);

    const CheckedPath dotted = CheckedPath::check(L"C:/a/./b/../c");
    EXPECT_EQ(dotted.str(), L"C:/a/./b/../c") << "kept as given";
    EXPECT_EQ(dotted.target(), L"C:\\a\\c");
    const std::wstring& out = dotted;   // converts out, for Win32 calls
    EXPECT_EQ(out, dotted.str());
}

TEST(Paths, AMappedDriveIsRemote) {
    FakeMappedDrive fake;
    EXPECT_EQ(kindOf(L"Q:\\syms"), PathKind::RemoteDrive);
    EXPECT_EQ(kindOf(L"q:/syms"), PathKind::RemoteDrive);
    EXPECT_EQ(kindOf(L"\\\\?\\Q:\\syms"), PathKind::RemoteDrive);
    EXPECT_EQ(kindOf(L"C:\\Windows"), PathKind::LocalDrive);
    EXPECT_FALSE(LocalPath::from(CheckedPath::check(L"Q:\\syms")).has_value());
    EXPECT_FALSE(SymbolPath::parse("Q:\\syms").isLocal());
    EXPECT_FALSE(SymbolPath::parse("srv*Q:\\cache*https://msdl.microsoft.com/download/symbols").isLocal());
}

TEST(Paths, OnlyALocalPathMakesALocalPath) {
    const std::optional<LocalPath> local = LocalPath::from(CheckedPath::check(L"C:\\Windows"));
    ASSERT_TRUE(local.has_value());
    EXPECT_EQ(local->str(), L"C:\\Windows");
    for (const wchar_t* other : {L"\\\\server\\share", L"\\\\.\\pipe\\x", L"https://x/y", L"syms", L""}) {
        EXPECT_FALSE(LocalPath::from(CheckedPath::check(other)).has_value()) << other;
    }
}

TEST(Paths, AJunctionIsClassifiedByItsTarget) {
    TempFolder t;
    const std::filesystem::path link = t.root / "junction";
    const std::string mklink = "mklink /J \"" + link.string() + "\" \"" + (t.root / "real").string() + "\" >nul";
    ASSERT_EQ(std::system(mklink.c_str()), 0);
    t.links.push_back(link);
    const CheckedPath through = CheckedPath::check((link / "sub" / "x.pdb").wstring());
    EXPECT_EQ(through.kind(), PathKind::LocalDrive);
    EXPECT_EQ(_wcsicmp(through.target().c_str(), (t.root / "real" / "sub" / "x.pdb").lexically_normal().c_str()), 0) << through.target();
}

// A LocalPath holds where the path led when checked, so repointing the link afterwards can't redirect it.
TEST(Paths, ALocalPathHoldsWhereItsLinkLedWhenChecked) {
    TempFolder t;
    const std::filesystem::path link = t.root / "junction";
    const std::string mklink = "mklink /J \"" + link.string() + "\" \"" + (t.root / "real").string() + "\" >nul";
    ASSERT_EQ(std::system(mklink.c_str()), 0);
    t.links.push_back(link);
    const std::optional<LocalPath> local = LocalPath::from(CheckedPath::check((link / "sub").wstring()));
    ASSERT_TRUE(local.has_value());
    EXPECT_EQ(_wcsicmp(local->str().c_str(), (t.root / "real" / "sub").lexically_normal().c_str()), 0) << local->str();
}

TEST(Paths, ASymlinkToAShareIsUnc) {
    TempFolder t;
    const std::filesystem::path link = t.root / "syms";
    if (!::CreateSymbolicLinkW(link.c_str(), L"\\\\127.0.0.1\\share", SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE)) {
        GTEST_SKIP() << "no rights to create a symlink (Developer Mode or elevation): " << ::GetLastError();
    }
    t.links.push_back(link);
    const CheckedPath folder = CheckedPath::check(link.wstring());
    EXPECT_EQ(folder.kind(), PathKind::Unc);
    EXPECT_EQ(folder.target(), L"\\\\127.0.0.1\\share");
    EXPECT_EQ(CheckedPath::check((link / "a" / "b.pdb").wstring()).kind(), PathKind::Unc) << "and everything under it";
    EXPECT_FALSE(SymbolPath::parse(link.u8string()).isLocal());

    // A relative symlink inside the folder stays local.
    const std::filesystem::path sibling = t.root / "sibling";
    ASSERT_TRUE(::CreateSymbolicLinkW(sibling.c_str(), L"real\\sub", SYMBOLIC_LINK_FLAG_DIRECTORY | SYMBOLIC_LINK_FLAG_ALLOW_UNPRIVILEGED_CREATE));
    t.links.push_back(sibling);
    const CheckedPath relative = CheckedPath::check((sibling / "x.pdb").wstring());
    EXPECT_EQ(relative.kind(), PathKind::LocalDrive);
    EXPECT_EQ(_wcsicmp(relative.target().c_str(), (t.root / "real" / "sub" / "x.pdb").lexically_normal().c_str()), 0) << relative.target();
}

// A junction (needs no special rights) whose target names a share: written directly, since mklink /J refuses one.
TEST(Paths, AJunctionThatNamesAShareIsUnc) {
    TempFolder t;
    const std::filesystem::path link = t.root / "share";
    std::filesystem::create_directory(link);
    t.links.push_back(link);
    const std::wstring target = L"\\??\\UNC\\127.0.0.1\\share";
    const USHORT bytes = static_cast<USHORT>(target.size() * sizeof(wchar_t));
    std::vector<unsigned char> buffer(8 + 8 + bytes + 2 * sizeof(wchar_t));
    auto put16 = [&buffer](std::size_t at, USHORT value) { std::memcpy(buffer.data() + at, &value, sizeof value); };
    const ULONG tag = IO_REPARSE_TAG_MOUNT_POINT;
    std::memcpy(buffer.data(), &tag, sizeof tag);
    put16(4, static_cast<USHORT>(buffer.size() - 8));   // ReparseDataLength
    put16(8, 0);                                        // SubstituteNameOffset
    put16(10, bytes);                                   // SubstituteNameLength
    put16(12, static_cast<USHORT>(bytes + 2));          // PrintNameOffset
    put16(14, 0);                                       // PrintNameLength
    std::memcpy(buffer.data() + 16, target.data(), bytes);
    HANDLE handle = ::CreateFileW(link.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    ASSERT_NE(handle, INVALID_HANDLE_VALUE) << ::GetLastError();
    DWORD unused = 0;
    const BOOL set = ::DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, 0, &unused, nullptr);
    const DWORD error = ::GetLastError();
    ::CloseHandle(handle);
    if (!set) {
        GTEST_SKIP() << "NTFS refused a junction to a share: " << error;
    }
    const CheckedPath through = CheckedPath::check((link / "syms" / "x.pdb").wstring());
    EXPECT_EQ(through.kind(), PathKind::Unc);
    EXPECT_EQ(through.target(), L"\\\\127.0.0.1\\share\\syms\\x.pdb");
    EXPECT_FALSE(SymbolPath::parse(link.u8string()).isLocal());
}

TEST(Paths, ASymbolPathIsLocalOnlyForLocalFoldersAndTheMicrosoftServer) {
    for (const char* path : {"", "C:\\symbols", "c:/syms;D:\\more", "srv*C:\\symcache*https://msdl.microsoft.com/download/symbols",
                             "SRV*c:\\cache*HTTPS://msdl.microsoft.com/download/symbols/", "srv**https://msdl.microsoft.com/download/symbols",
                             "cache*C:\\cache;srv*https://msdl.microsoft.com/download/symbols", " C:\\a ; ;D:\\b "}) {
        EXPECT_TRUE(SymbolPath::parse(path).isLocal()) << path;
    }
    for (const char* path : {"\\\\symhost\\syms", "C:\\syms;\\\\symhost\\syms", "srv*C:\\cache*\\\\symhost\\syms",
                             "srv*C:\\cache*https://symbols.example.com/", "srv*C:\\cache*http://msdl.microsoft.com/download/symbols",
                             "srv*C:\\cache*https://msdl.microsoft.com.example.com/download/symbols",
                             "symsrv*symsrv.dll*C:\\cache*https://msdl.microsoft.com/download/symbols", "syms", "..\\syms",
                             "\\\\?\\UNC\\symhost\\syms", "\\\\.\\pipe\\syms", "//symhost/syms", "C:",
                             "https://msdl.microsoft.com/download/symbols"}) {
        EXPECT_FALSE(SymbolPath::parse(path).isLocal()) << path;
    }
    const SymbolPath mixed = SymbolPath::parse("C:\\ok;srv*C:\\cache*\\\\symhost\\syms*https://msdl.microsoft.com/download/symbols;\\\\other\\s");
    EXPECT_EQ(mixed.remoteParts(), (std::vector<std::string>{"\\\\symhost\\syms", "\\\\other\\s"}));
    EXPECT_EQ(mixed.str(), "C:\\ok;srv*C:\\cache*\\\\symhost\\syms*https://msdl.microsoft.com/download/symbols;\\\\other\\s");
    EXPECT_TRUE(SymbolPath().isLocal());
    EXPECT_TRUE(SymbolPath().empty());
}
