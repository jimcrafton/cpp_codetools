markdown# Implementation Plan: Shared Version Header for DLL Resource Metadata

## Objective
Establish a single source of truth for DLL versioning in Visual Studio 2026 by exposing shared version macros in a C++ header (`version.h`) and consuming them inside the project's resource script (`.rc`), ensuring binary metadata and application runtime strings stay synchronized.

---

## User Review Required

> [!IMPORTANT]
> - Verify whether the `.rc` file is already managed by the Visual Studio Resource Editor. If so, manually editing standard blocks can sometimes be overwritten if opened in graphical designer mode.
> - Verify target DLL names, company strings, and copyright metadata values before applying.

---

## Proposed Changes

### Configuration & Header Files

#### [NEW] `version.h`
Create a centralized header file in the project include directory defining integer components, comma-separated version lists, and stringified representation macros.

- Define individual components: `VERSION_MAJOR`, `VERSION_MINOR`, `VERSION_REVISION`, `VERSION_BUILD`.
- Implement preprocessor stringification utilities (`STRINGIZE_HELPER`, `STRINGIZE`).
- Define composite macros:
  - `VERSION_NUMERIC_CSV`: Comma-separated format required by `FILEVERSION` and `PRODUCTVERSION` (e.g., `1,0,4,12`).
  - `VERSION_STRING_RAW`: Dot-delimited string literal required by `VALUE "FileVersion"` and `VALUE "ProductVersion"`.
  - Application metadata strings: `COMPANY_NAME_STR`, `LEGAL_COPYRIGHT_STR`, `FILE_DESCRIPTION_STR`, `ORIGINAL_FILENAME_STR`.

#### [MODIFY] `<ProjectName>.rc`
Update or create the project's resource definition script:

- Add `#include "version.h"` alongside `<windows.h>` or `<winres.h>`.
- Replace hardcoded integers in `VS_VERSION_INFO VERSIONINFO` with `VERSION_NUMERIC_CSV`:
  - `FILEVERSION VERSION_NUMERIC_CSV`
  - `PRODUCTVERSION VERSION_NUMERIC_CSV`
- Replace hardcoded strings in the `StringFileInfo` block:
  - `VALUE "CompanyName", COMPANY_NAME_STR`
  - `VALUE "FileDescription", FILE_DESCRIPTION_STR`
  - `VALUE "FileVersion", VERSION_STRING_RAW`
  - `VALUE "InternalName", ORIGINAL_FILENAME_STR`
  - `VALUE "LegalCopyright", LEGAL_COPYRIGHT_STR`
  - `VALUE "OriginalFilename", ORIGINAL_FILENAME_STR`
  - `VALUE "ProductVersion", VERSION_STRING_RAW`

#### [MODIFY] `dllmain.cpp` (or Core Export File)
- Include `version.h` to expose version macros directly into C++ logic (e.g., runtime getter functions like `GetLibraryVersion()`).

---

## Verification Plan

### Automated / Build Steps
1. Execute the MSBuild compilation targeting the project:
   ```cmd
   msbuild /p:Configuration=Release /p:Platform=x64 <SolutionName>.sln
   ```
2. Ensure no resource compiler warnings or errors (`RC2104`, `RC1015`) are emitted during compilation.

### Manual Verification
1. Locate the built artifact: `<OutDir>/<TargetName>.dll`.
2. Inspect properties using PowerShell:
   ```powershell
   (Get-Item .\<TargetName>.dll).VersionInfo | Format-List FileVersion, ProductVersion, CompanyName, LegalCopyright
   ```
3. Confirm that the output matches the definitions declared in `version.h`.