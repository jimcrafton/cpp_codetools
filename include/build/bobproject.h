// A bob project as the IDE builds it (docs/ide-bob-plan.md section 2, "bob.json5"): bob has no project file of its
// own, so bob.json5 at the folder's root names the targets, profiles, module folders and output folder; bobc compiles
// one unit per call, so a target's build is one bobc per module it imports (in import order), then its main file.
#pragma once

#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace build::bob {

struct Unit;

// What a target builds, and so its bobc options and output.
enum class TargetKind { Exe, Windows, Uefi, Freestanding, Lib, Dll, BobDll };

const char* targetKindName(TargetKind kind);   // as written in bob.json5: "exe", "windows", ...
std::optional<TargetKind> targetKindFrom(const std::string& name);
bool isProgramKind(TargetKind kind);            // its main file is a `program` (else a `module` / `lib`)

struct Target {
    std::string name;
    TargetKind kind = TargetKind::Exe;
    bool linux = false;                  // system: "linux": an exe or lib for Linux x86_64 (run on a host: docs/remote-host-plan.md)
    std::filesystem::path main;          // absolute
    std::string entry;                   // freestanding: --entry=
    std::vector<std::string> flags;      // after the profile's
};

struct Profile {
    std::string name;
    std::vector<std::string> flags;
};

struct Project {
    static constexpr const char* kFile = "bob.json5";
    static constexpr std::size_t kMaxScanEntries = 20000;   // a folder scan for .bob files looks at no more entries

    std::filesystem::path folder;              // absolute; bob.json5's folder
    std::filesystem::path bobc;                // as written (absolute); empty: found by findBobc
    std::vector<std::filesystem::path> moduleFolders;   // absolute
    std::string output = "out/${profile}";     // relative to folder unless absolute; ${profile} expanded
    std::vector<Profile> profiles;             // in file order; debug / release when bob.json5 has none
    std::vector<Target> targets;
    std::filesystem::path qemu;                // for uefi runs; empty: the IDE's option, then found
    std::filesystem::path ovmf;
    std::filesystem::path linuxRuntime;        // bob's runtime for Linux (libbobrt.a, libc.so.6); empty: found beside bobc

    const Target* target(const std::string& name) const;
    const Profile* profile(const std::string& name) const;
    // The target that builds `unit` when `forTarget` imports it: a bobdll of the unit's name, for a program or library that
    // runs on Windows. Null: a static library, as any module.
    const Target* dllFor(const Target& forTarget, const Unit& unit) const;
    // The output folder of a profile, absolute.
    std::filesystem::path outputDir(const std::string& profile) const;
    // Where modules go (their .lib and .bobi): the output folder. bobc compiles a module the same for every kind of
    // program (bob's own freestanding tests build the kernel's modules for Windows), so targets share them.
    std::filesystem::path moduleDir(const std::string& profile) const { return outputDir(profile); }
    // A Linux target's modules and output have a folder of their own in it: their .bobi differ.
    std::filesystem::path moduleDir(const std::string& profile, const Target& target) const;
    // The file a target builds.
    std::filesystem::path outputOf(const std::string& profile, const Target& target) const;
};

// Reads bob.json5 text (`folder` resolves its relative paths). False, with every problem in `errors`
// ("bob.json5: ..."), when it is not usable.
bool parseProject(const std::string& text, const std::filesystem::path& folder, Project& out, std::vector<std::string>& errors);
bool readProject(const std::filesystem::path& folder, Project& out, std::vector<std::string>& errors);

// One bob source file's unit, from the lexer outline (lex::bob, B-1).
struct Unit {
    std::filesystem::path file;
    std::string kind;                    // program, module, lib; "" for a fragment
    std::string name;                    // qualified: core.io
    std::vector<std::string> imports;    // qualified names, in order
};
std::optional<Unit> readUnit(const std::filesystem::path& file);
Unit unitOf(const std::string& utf8Text, const std::filesystem::path& file);

// A step of a target's build: compile `unit`. Modules come first, in import order; the target's main file last.
struct BuildUnit {
    Unit unit;
    bool isMain = false;
};

// The units a target's build compiles, modules before what imports them. A module is found the way bobc finds its
// interface: in the importing file's folder first, then each module folder (bob.json5 "modules"), as a .bob file
// whose unit is that `module` / `lib`; one with a .bobi there and no source is prebuilt and not compiled. False, with
// `error`, for a missing main file, a main file of the wrong kind, a module that can't be found, or an import cycle
// ("import cycle: a -> b -> a").
bool buildOrder(const Project& project, const Target& target, std::vector<BuildUnit>& out, std::string& error);

// The bobc command line for one unit of a target's build. bobc: the compiler; moduleDir also gets the modules'
// outputs and is on --module-path, with the module folders.
std::vector<std::string> bobcCommand(const Project& project, const std::filesystem::path& bobc, const Profile& profile,
                                     const Target& target, const BuildUnit& unit);
// The output of one unit of a target's build (a module: <moduleDir>/<name>.lib, with its .bobi beside it; one that is a
// bobdll target: its DLL).
std::filesystem::path unitOutput(const Project& project, const Profile& profile, const Target& target, const BuildUnit& unit);

// The interface (.bobi) bobc writes with a module's output.
std::filesystem::path unitInterface(const Project& project, const Profile& profile, const Target& target, const BuildUnit& unit);

// The folder with bob's runtime for Linux: bob.json5's "linuxRuntime", else bobc's own folder, else bob's linux-release build beside
// bobc's. Empty: none; `looked` says where it looked.
std::filesystem::path findLinuxRuntime(const Project& project, const std::filesystem::path& bobc, std::string& looked);
// bobc takes -g for Linux: bob builds since then have bobDebug.py beside that runtime. An older bobc refuses it.
bool hasLinuxDebugInfo(const Project& project, const std::filesystem::path& bobc);

// Where bobc is: bob.json5's "bobc", else <bobRoot>\out\build\x64-release\bin\bobc.exe (then x64-debug) for the IDE's
// bob root option and then the BOB_ROOT environment variable, else bobc.exe on PATH. `looked` says where it looked.
std::filesystem::path findBobc(const Project& project, const std::filesystem::path& bobRootOption, std::string& looked);

// A folder with .bob files and no bob.json5 (what "Create bob.json5" is offered for).
bool hasSourcesWithoutProject(const std::filesystem::path& folder);
// The bob.json5 "Create bob.json5" writes for a folder: one exe target per `program` unit found under it, module
// folders from the folders holding `module` / `lib` units, debug and release profiles.
std::string draftProject(const std::filesystem::path& folder);

// How a uefi target runs: QEMU boots OVMF with a FAT folder (`esp`) holding the target's .efi as EFI\BOOT\BOOTX64.EFI,
// its serial port on stdout (bob's docs/boot.md). The caller copies `efi` to `bootFile` first.
struct UefiRun {
    std::filesystem::path qemu;
    std::filesystem::path ovmf;
    std::filesystem::path efi;
    std::filesystem::path esp;
    std::filesystem::path bootFile;
    std::vector<std::string> args;   // after qemu
};
// QEMU: bob.json5 "qemu", the IDE option, PATH, C:\Program Files\qemu; OVMF: bob.json5 "ovmf", the IDE option,
// share\edk2-x86_64-code.fd beside QEMU. False, with what is missing and where it was looked for, without both.
bool planUefiRun(const Project& project, const std::string& profile, const Target& target, const std::filesystem::path& qemuOption,
                 const std::filesystem::path& ovmfOption, UefiRun& out, std::string& error);

} // namespace build::bob
