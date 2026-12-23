<#
.SYNOPSIS
    Runs the cpp_codetools benchmarks (docs/benchmarks.md) on this repo and, if given, on an LLVM tree, and
    writes every result to one folder.

.DESCRIPTION
    For each corpus: cpptools_bench's lex, clang and index phases (one process each, so memory peaks are per phase),
    then codetools_bench_gui on one large file of that corpus (the real IDE, driven with real input: leave the mouse
    and keyboard alone while it runs, or pass -SkipGui).

    Build a Release configuration first (or pass -BuildFirst). The build folder must hold compile_commands.json; the
    Ninja presets write one when configured with CMAKE_EXPORT_COMPILE_COMMANDS=ON (codetools' own configure adds it),
    and this script adds it if it is missing.

.EXAMPLE
    .\tools\bench\run_bench.ps1 -BuildFirst
.EXAMPLE
    .\tools\bench\run_bench.ps1 -LlvmSource D:\code\llvm-project -LlvmBuild D:\code\llvm-project\build-ninja
#>
param(
    # The cpp_codetools build folder (Release) with compile_commands.json and the bench executables.
    [string]$Build = (Join-Path $PSScriptRoot "..\..\out\ninja\ninja-release"),
    # Build cpptools_bench, codetools_bench_gui and codetools first (in a VS developer environment).
    [switch]$BuildFirst,
    # llvm-project's root, and a build folder of it holding compile_commands.json (with the tablegen'd headers built).
    [string]$LlvmSource = "",
    [string]$LlvmBuild = "",
    # How many LLVM translation units the index phase indexes (0 = all of them; hours).
    [int]$LlvmIndexLimit = 300,
    # How many translation units the libclang phase times, per corpus.
    [int]$ClangFiles = 20,
    # Index workers (0 = all cores but one).
    [int]$Threads = 0,
    # Leave out the GUI benchmark (it takes over the mouse and keyboard while it runs).
    [switch]$SkipGui,
    # Don't stop the GUI benchmark when someone else uses the mouse or keyboard (a VM or a build machine).
    [switch]$Unattended,
    # Where the results go.
    [string]$OutDir = "",
    [string]$VsDevCmd = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
)

$ErrorActionPreference = "Stop"
$repo = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Build = [System.IO.Path]::GetFullPath($Build)
if ($OutDir -eq "") {
    $OutDir = Join-Path $repo ("bench-results\" + (Get-Date -Format "yyyyMMdd-HHmmss"))
}
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Invoke-InDevShell([string]$command) {
    # vcvars, then the command, in one cmd so the environment carries over.
    cmd /c "`"$VsDevCmd`" >nul && $command"
    if ($LASTEXITCODE -ne 0) {
        throw "failed: $command"
    }
}

function Find-Exe([string]$name) {
    foreach ($candidate in @("bench\$name.exe", "bench\Release\$name.exe", "bench\RelWithDebInfo\$name.exe")) {
        $path = Join-Path $Build $candidate
        if (Test-Path $path) {
            return $path
        }
    }
    return $null
}

# --- build --------------------------------------------------------------------------------------------------------
if (-not (Test-Path (Join-Path $Build "compile_commands.json"))) {
    Write-Host "No compile_commands.json in $Build; configuring with CMAKE_EXPORT_COMPILE_COMMANDS=ON"
    if (Test-Path (Join-Path $Build "CMakeCache.txt")) {
        Invoke-InDevShell "cmake -S `"$repo`" -B `"$Build`" -DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
    } else {
        Invoke-InDevShell "cd /d `"$repo`" && cmake --preset ninja-release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON"
    }
}
if ($BuildFirst) {
    $targets = "cpptools_bench"
    if (-not $SkipGui) {
        $targets += " codetools_bench_gui codetools"
    }
    $log = Join-Path $OutDir "build.log"
    Write-Host "Building $targets (log: $log)"
    cmd /c "`"$VsDevCmd`" >nul && cmake --build `"$Build`" --config Release --target $targets > `"$log`" 2>&1"
    if ($LASTEXITCODE -ne 0) {
        Select-String -Path $log -Pattern "error " | Select-Object -First 20 | ForEach-Object { Write-Host $_.Line }
        throw "build failed; see $log"
    }
}
$bench = Find-Exe "cpptools_bench"
if ($null -eq $bench) {
    throw "cpptools_bench.exe not found under $Build\bench; build it (Release) or pass -BuildFirst"
}
$guiBench = Find-Exe "codetools_bench_gui"
if (-not $SkipGui -and $null -eq $guiBench) {
    Write-Warning "codetools_bench_gui.exe not found (needs CPPTOOLS_GUI_AUTOMATION=ON); skipping the GUI benchmark"
    $SkipGui = $true
}

# --- runs ---------------------------------------------------------------------------------------------------------
function Run-Corpus([string]$label, [string]$source, [string]$dbDir, [int]$indexLimit, [string[]]$skip) {
    Write-Host ""
    Write-Host "=== $label ==="
    $skipArgs = @()
    foreach ($folder in $skip) {
        $skipArgs += @("--skip", $folder)
    }
    foreach ($phase in @("lex", "clang", "index")) {
        $out = Join-Path $OutDir "$label-$phase.json"
        & $bench --source $source --build $dbDir --label $label --phase $phase --clang-files $ClangFiles `
            --index-limit $indexLimit --threads $Threads @skipArgs --out $out
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "$label $phase phase failed (exit $LASTEXITCODE)"
        }
    }
}

function Run-Gui([string]$label, [string]$source, [string]$dbDir, [string]$file) {
    if ($SkipGui) {
        return
    }
    if (-not (Test-Path $file)) {
        Write-Warning "GUI benchmark: $file not found; skipped"
        return
    }
    $flags = Join-Path $OutDir "$label-compile_flags.txt"
    & $bench --source $source --build $dbDir --emit-flags $file $flags
    $flagArgs = @()
    if ($LASTEXITCODE -eq 0) {
        $flagArgs = @("--flags", $flags)
    } else {
        Write-Warning "no project flags for $file; the GUI benchmark parses it with default flags"
    }
    $unattendedArgs = @()
    if ($Unattended) {
        $unattendedArgs = @("--unattended")
    }
    Write-Host ""
    Write-Host "GUI benchmark on $file. Hands off the mouse and keyboard until it finishes."
    Start-Sleep -Seconds 3
    & $guiBench --file $file @flagArgs --label $label --out (Join-Path $OutDir "$label-gui.json") @unattendedArgs
    if ($LASTEXITCODE -ne 0) {
        Write-Warning "$label GUI benchmark failed (exit $LASTEXITCODE)"
    }
}

# The largest .cpp under the given folders of a tree: the GUI benchmark's "large file".
function Largest-Cpp([string]$root, [string[]]$folders) {
    $best = $null
    foreach ($folder in $folders) {
        $path = Join-Path $root $folder
        if (Test-Path $path) {
            $found = Get-ChildItem -Path $path -Recurse -Filter *.cpp -File | Sort-Object Length -Descending | Select-Object -First 1
            if ($null -ne $found -and ($null -eq $best -or $found.Length -gt $best.Length)) {
                $best = $found
            }
        }
    }
    if ($null -eq $best) {
        return ""
    }
    return $best.FullName
}

# This repo. Build output and fetched dependencies' build trees are left out of lexing; 3rdparty sources stay in.
Run-Corpus "cpp_codetools" $repo $Build 0 @("out", "build", "bench-results")
Run-Gui "cpp_codetools" $repo $Build (Largest-Cpp $repo @("ide", "extension\NativeEditControls", "src"))

# LLVM, if given.
if ($LlvmSource -ne "") {
    if ($LlvmBuild -eq "" -or -not (Test-Path (Join-Path $LlvmBuild "compile_commands.json"))) {
        Write-Warning ("LLVM: no compile_commands.json in '$LlvmBuild'. Configure a Ninja build of LLVM with " +
                       "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON and build it (at least its tablegen targets) first; see docs/benchmarks.md.")
    } else {
        Run-Corpus "llvm" $LlvmSource $LlvmBuild $LlvmIndexLimit @("test", "unittests", "build", "out")
        $semaDecl = Join-Path $LlvmSource "clang\lib\Sema\SemaDecl.cpp"
        Run-Gui "llvm" $LlvmSource $LlvmBuild $semaDecl
    }
}

Write-Host ""
Write-Host "Results: $OutDir"
Write-Host "Send the .json files in that folder (and build.log if the build failed)."
