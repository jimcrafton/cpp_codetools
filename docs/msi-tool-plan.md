# winstaller — design plan

*Drafted 2026-12-21. Feature 40 in the cpp_codetools roadmap. The repo skeleton exists (command line, version and GUID
rules, tests); it doesn't build an MSI yet.*

A small Windows command-line tool that turns a folder and a short JSON5 file into a correct MSI. It supports a fixed
subset of Windows Installer, chosen so the author never sees a GUID, a component rule or an install sequence.

Points marked **(verify)** come from general MSI knowledge and need checking against the Windows Installer docs or a
test before code relies on them.

## Decisions

| Decision | Why |
|---|---|
| Own repo, separate from cpp_codetools | Useful on its own; builds without cpp_codetools' from-source LLVM |
| C++17 for the tool, Python for the install tests | One small exe with no runtime, and direct access to `msi.dll` and `cabinet.dll`. The tests never ship |
| No WiX, as a dependency or as a model | Too hard to use, poorly documented |
| Subset of MSI only | Most of MSI's difficulty is in parts a normal app doesn't need |
| COM and shell integration are in v1 | Thumbnails and previews matter for content-creation apps; it's only registry rows |
| Services are in v1, limited | Two tables; Windows Installer does the work |
| No custom actions in v1 | See "Custom actions" |
| No drivers | Too much |
| No raw-table escape hatch in the config | It is how the tool would grow back into WiX |
| Signing is supported, never required to build | See "Signing" |

## Config

```json5
{
  id: "com.example.curvy",          // identity: never changes after the first release
  name: "Curvy",
  version: "1.2.0",                 // three numbers
  publisher: "Example",
  source: "build/staging",          // everything in here ships
  exclude: ["**/*.pdb"],
  scope: "user",                    // or "machine"
  icon: "res/app.ico",

  shortcuts: [{ name: "Curvy", target: "bin/curvy.exe", in: "startMenu" }],
  fileTypes: [{ ext: ".curvy", name: "Curvy Document", open: "bin/curvy.exe" }],
  path: ["bin"],
  registry: [{ key: "Software/Example/Curvy", name: "InstallDir", value: "{app}" }],

  shell: [
    { kind: "thumbnail", ext: ".curvy", dll: "bin/curvyshell.dll", clsid: "{...}" },
    { kind: "preview",   ext: ".curvy", dll: "bin/curvyshell.dll", clsid: "{...}" },
  ],
  com: [{ clsid: "{...}", dll: "bin/other.dll", threading: "Apartment" }],

  services: [                       // scope: "machine" only
    { name: "CurvySync", display: "Curvy Sync", exe: "bin/curvysync.exe",
      account: "LocalService", start: "auto" },
  ],
}
```

- `source` is normally filled by `cmake --install <build> --prefix build/staging`. A bob project or any other build can
  fill it too; the tool knows nothing about CMake.
- Registry entries follow the scope (HKCU or HKLM); the config doesn't choose a hive.
- The CPU architecture is read from the shipped executables, not configured. Mixed architectures are an error.
- Unknown keys are errors, with a suggestion. A published JSON Schema drives editors and GUIs.
- Parser: `lex` from cpp_codetools (`lexer_base`, `json5_lexer`, `json5_ast`, `json5_parser`), copied in at MS-1. It uses
  only the standard library and reports line and column.

## Command line

| Command | Does |
|---|---|
| `init` | Writes a starter config |
| `build app.json5 [--set version=1.2.1] [--out x.msi] [--sign-command "..."]` | Builds the MSI |
| `validate app.msi` | Runs the Windows SDK's standard checks (ICE) |
| `inspect app.msi` | Lists the contents as text or JSON |
| `diff old.msi new.msi` | Finds upgrade problems between two releases |

`--json` emits one JSON object per line for progress and diagnostics: code, severity, message, config file, line, column.
Exit codes: 0 success, 1 problems in the input, 2 internal failure. cpp_codetools runs the exe through `build::Process`
and fills Problems; it doesn't link the library.

Shape: a static library (`config` → `model` → `writer`) and a thin exe. `config` and `model` are plain C++ and testable
anywhere. Only `writer`, `validate`, `inspect` and `diff` use `msi.dll` / `cabinet.dll`.

## Tables written

| Piece | Tables |
|---|---|
| Files and folders | `Directory`, `Component`, `File`, `Media`, `MsiFileHash` |
| One hidden feature | `Feature`, `FeatureComponents` |
| Shortcuts, icon | `Shortcut`, `Icon` |
| File types, COM, shell handlers, registry | `Registry` |
| PATH | `Environment` |
| Upgrade, downgrade block | `Upgrade`, `LaunchCondition` |
| Clean uninstall | `RemoveFile` |
| Services | `ServiceInstall`, `ServiceControl` |
| Identity, scope, steps | `Property`, `InstallExecuteSequence`, `InstallUISequence` |

19 tables, plus the boilerplate `_Validation` table that the ICE checks need. The CAB is embedded in the MSI.

## Rules the tool applies

**Identity** (`src/guid.cpp`, frozen)
- Upgrade code = UUID v5 of `id`. Product code and package code are new for every build.
- One component per file, the file being its key path. Component GUID = UUID v5 of `id`, scope, architecture and the
  installed path. The same path keeps its GUID between releases; a moved file gets a new one. Slash direction and ASCII
  letter case don't matter.
- Shortcuts probably need their own component with a registry value as key path **(verify, MS-0)**.

**Versions** (`src/product_version.cpp`)
- Three numbers, at most 255.255.65535. Windows Installer ignores a fourth, so a fourth non-zero number is an error.

**Upgrades**
- Every release is a major upgrade: the old version is removed, then the new one is installed.
- The removal runs inside the install transaction (just after `InstallInitialize`), so a failed upgrade rolls back to the
  old version. **(verify)**
- Installing an older version over a newer one is blocked by a launch condition, with a clear message.
- **Lower file version trap:** if a new release holds a DLL with a lower file version than the installed one, Windows
  Installer can skip it and then remove the old one, leaving nothing. `diff` reports this as an error.
- **Scope change:** a per-user install and a per-machine install don't see each other, so switching `scope` between
  releases leaves both installed. **(verify)** `diff` reports it.

**Scope**
- `user`: installs under the user's local programs folder, no elevation. `machine`: Program Files, elevated.
- One MSI has one scope. No choice at install time in v1.

**UI**
- Windows Installer's basic progress window. A nicer front end comes later as a separate `setup.exe` (newui) that runs
  the MSI underneath.

## COM and shell integration

- The tool writes the registry rows itself. It never runs `DllRegisterServer`: Windows Installer can't track or undo it.
- v1 kinds: `thumbnail`, `preview`, `contextMenu`, `property`, plus plain `com` classes.
- `property` handlers need `scope: "machine"`. Check each other kind against both scopes and reject what can't work.
  **(verify per kind)** Elevated programs ignore per-user COM classes.
- **Locked DLLs:** Explorer or a helper process may hold the old DLL during an upgrade, which can force a reboot. Advice
  in the docs: keep shell code in a small separate DLL with the version in its file name.
- **Windows 11's main context menu:** classic handlers show only under "Show more options". The top level needs a signed
  package registered beside the app. Not in v1.
- Telling Explorer that associations changed (`SHChangeNotify`) is left to the app's first run, unless testing shows
  Windows Installer already does it for plain registry rows.

## Services

- `scope: "machine"` only. Accounts: `LocalService`, `NetworkService`, `LocalSystem`. No user accounts, so no passwords.
- Stopped before files are replaced, started after, removed on uninstall.
- Restart-on-failure rules are set by the service itself.

## Custom actions

Not in v1. With COM and services covered, what remains usually works better on the app's first run.

If a real app needs them, the manageable form is two hooks that run an exe the app ships, without requesting elevation,
and whose failure doesn't fail the install:

| Hook | When |
|---|---|
| `afterInstall` | After everything is committed |
| `beforeUninstall` | On a real uninstall, not during an upgrade |

Known weak spots: a hung exe hangs the installer, and it runs only for the person installing (or as SYSTEM in corporate
deployments). No elevated code in the middle of the install, ever.

## Signing

**Windows Installer doesn't require a signature.** An unsigned MSI installs. What it costs is trust: a strong SmartScreen
warning on downloaded files, "unknown publisher" on elevation, and possible blocking by Smart App Control or company
policy.

Options, checked 2026-12-21:

| Option | Cost | Notes |
|---|---|---|
| Azure Artifact Signing | ~$9.99/month | Individuals in the USA and Canada qualify. Default recommendation |
| Certificate from a CA (OV) | ~$150–300/year | Worldwide |
| Certum Open Source | ~€49/year (third-party report) | Open source projects only |
| SignPath Foundation | Free | Open source, by application. The publisher shown is SignPath Foundation |
| Microsoft Store, MSIX | Free | Microsoft signs it. MSI/EXE submitted to the Store must already be signed |
| Self-signed | Free | Testing, or machines you manage |

- **A certificate doesn't remove the SmartScreen warning at once.** The file shows a verified publisher, and reputation
  builds with downloads. EV certificates no longer skip this, so they aren't worth the extra price for it.
- Reputation can carry over between releases signed with the same trusted certificate. Unsigned files start from zero
  every release.

In the tool:
- `--sign-command` is a command template with a file placeholder. It runs on the app's own unsigned `.exe` and `.dll`
  files (on copies, before packing) and then on the finished MSI. Any signing service works.
- It is a command-line option, not a config key, so the project file holds no signing details. The tool never handles a
  key or password.
- Always timestamp; warn if the signature has no timestamp, since it would stop being valid when the certificate expires.
- Set the signature's description to the app name, so the elevation prompt shows it. **(verify)**
- Without `--sign-command`, `build` succeeds and prints one note that the MSI is unsigned.

Sources: [code signing options](https://learn.microsoft.com/en-us/windows/apps/package-and-deploy/code-signing-options),
[SmartScreen reputation](https://learn.microsoft.com/windows/apps/package-and-deploy/smartscreen-reputation),
[Store package requirements](https://learn.microsoft.com/en-us/windows/apps/publish/publish-your-app/msix/app-package-requirements),
[SignPath terms](https://signpath.org/terms).

## Milestones

| Step | Content | Done when |
|---|---|---|
| MS-0 | One exe, one shortcut, per-user, hard-coded model (`docs/ms-0.md` in the repo) | Install 1.0, upgrade to 1.1, uninstall; nothing left behind |
| MS-1 | JSON5 config, folder trees, both scopes, file types, PATH, registry, downgrade block | cpp_codetools itself installs from a config |
| MS-2 | `--json`, `validate`, `inspect`, `diff`, `--sign-command`, JSON Schema | ICE clean; the lower-file-version trap is caught |
| MS-3 | COM, shell handlers, services | A thumbnail handler and a service survive an upgrade |
| MS-4 | cpp_codetools integration: Build Installer output choice, settings page | Built from the IDE, errors in Problems |
| Later | newui `setup.exe` front end, the two hooks, Windows 11 context menu package | On demand |

MS-0 includes the upgrade on purpose: it is the riskiest part.

## Testing

- **Model tests:** config in, expected rows out. No Windows Installer needed.
- **Round trip:** build, then `inspect --json` against a stored snapshot.
- **Real installs in a clean VM**, for both scopes: install, upgrade, repair, uninstall, failed upgrade. Python scripts
  compare files and registry before and after. Expect this to cost about as much as the code.
- Windows Sandbox is fine for a quick manual check; it needs Windows Pro or higher.

## Risks

- **A shipped mistake stays on users' machines.** Wrong component identity or a broken uninstall in 1.0 can't always be
  repaired by 1.1. GUID derivation must be final before the first public release.
- **Scope creep.** New requests go to the app's first run, or to Inno Setup.
- **CAB limits** on very large apps (file count, 2 GB). Split into several cabinets only when needed. **(verify)**

## Open questions

1. Licence.
2. Does `shell` add the version to the DLL's file name automatically, or only advise it?
3. The VC++ runtime: ship its DLLs beside the app (simplest, works per-user), or leave it to the project's install rules.
