"""Builds the codetools MSI from a finished Release build. Installs nothing on this machine.

    cmake --preset ninja-release -DCPPTOOLS_GUI_AUTOMATION=OFF
    cmake --build --preset ninja-release --target codetools codetools_mcp claude_runtime
    python tools/installer/package.py --winstaller <winstaller.exe> [--build-dir out/ninja/ninja-release] [--stage-only]

Stages the files in out/installer/stage, which it empties first, checks them, and writes
out/installer/codetools-<version>.msi.
"""

import argparse
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
COMPONENTS = ("codetools", "python")
# One of each kind of thing the IDE looks for beside its exe.
REQUIRED = ["codetools.exe", "codetools_mcp.exe", "libclang.dll", "dbgeng.dll", "dbgmodel.dll", "msvcp140.dll", "vcruntime140.dll",
            "vcruntime140_1.dll", "Resources/codetools.newui", "Resources/explorer.newui", "Resources/textinputdialog.newui",
            "Resources/templates/console/template.json5"]
UNWANTED = re.compile(r"\.(pdb|ilk|lib|exp|bak)$|(^|/)__pycache__(/|$)|_tests?\.exe$|^testharness", re.IGNORECASE)
# In a program with the static Debug runtime, which winstaller.exe has when it is built for Debug.
STATIC_DEBUG_RUNTIME = b"Run-Time Check Failure"
DEBUG_RUNTIME = re.compile(rb"(?i)\b(msvcp140d|vcruntime140d|ucrtbased)\.dll")


def msi_version(header):
    """major.minor.(release * 10000 + build): an MSI has three numbers, and build starts again after 9999."""
    text = header.read_text(encoding="utf-8")
    major, minor, release, build = (int(re.search(rf"#define CPPTOOLS_VERSION_{part} (\d+)", text)[1])
                                    for part in ("MAJOR", "MINOR", "RELEASE", "BUILD"))
    last = release * 10000 + build
    if last > 65535:
        sys.exit(f"{major}.{minor}.{release}.{build} doesn't fit an MSI version, whose third number ends at 65535. "
                 "Raise the minor version in VERSION.state and start again from release 0.")
    return f"{major}.{minor}.{last}"


def cache_value(build_dir, name):
    text = (build_dir / "CMakeCache.txt").read_text(encoding="utf-8", errors="replace")
    found = re.search(rf"^{name}:\w+=(.*)$", text, re.MULTILINE)
    return found[1] if found else ""


def add_winstaller(exe, stage):
    """Ships the winstaller.exe that builds this MSI: the IDE's Build Installer looks for it beside codetools.exe."""
    if STATIC_DEBUG_RUNTIME in exe.read_bytes():
        sys.exit(f"{exe} is a Debug build, and it ships with codetools. Give a Release one.")
    shutil.copyfile(exe, stage / "winstaller.exe")


def check_stage(stage):
    files = [path.relative_to(stage).as_posix() for path in stage.rglob("*") if path.is_file()]
    present = {file.lower() for file in files}
    problems = [f"missing: {file}" for file in REQUIRED if file.lower() not in present]
    # Python packages bring a few import libraries of their own.
    problems += [f"shouldn't ship: {file}" for file in files
                 if UNWANTED.search(file) and not (file.endswith(".lib") and "/site-packages/" in file)]
    for exe in ("codetools.exe", "codetools_mcp.exe"):
        if (stage / exe).exists() and DEBUG_RUNTIME.search((stage / exe).read_bytes()):
            problems.append(f"built for Debug: {exe}")
    if problems:
        sys.exit("The staged files are wrong:\n  " + "\n  ".join(problems[:30]))
    size = sum((stage / file).stat().st_size for file in files)
    print(f"{len(files)} files, {size / 2**20:.0f} MB in {stage}")


def main():
    parser = argparse.ArgumentParser(description="Builds the codetools MSI from a Release build.")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "out/ninja/ninja-release")
    parser.add_argument("--winstaller", type=Path, help="a Release winstaller.exe: it makes the MSI, and ships in it "
                        "for Build Installer; not needed with --stage-only")
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--stage-only", action="store_true", help="stop before building the MSI")
    options = parser.parse_args()
    if options.winstaller is None and not options.stage_only:
        parser.error("--winstaller is needed, unless --stage-only is given")
    build_dir = options.build_dir.resolve()
    if cache_value(build_dir, "CMAKE_BUILD_TYPE") != "Release":
        sys.exit(f"{build_dir} is not a Release build.")
    if cache_value(build_dir, "CPPTOOLS_GUI_AUTOMATION") != "OFF":
        sys.exit("The build has the GUI test automation. Configure it with -DCPPTOOLS_GUI_AUTOMATION=OFF.")
    version = msi_version(build_dir / "include/cpptools/version.h")

    # This script's own folder; codetools.json5 names it too.
    output = ROOT / "out/installer"
    stage = output / "stage"
    if stage.exists():
        shutil.rmtree(stage)
    for component in COMPONENTS:
        subprocess.run([options.cmake, "--install", str(build_dir), "--prefix", str(stage), "--component", component],
                       check=True, stdout=subprocess.DEVNULL)
    if options.winstaller is not None:
        add_winstaller(options.winstaller, stage)
    check_stage(stage)
    print(f"Version {version}")
    if options.stage_only:
        return 0

    msi = output / f"codetools-{version}.msi"
    return subprocess.run([str(options.winstaller), "build", str(ROOT / "tools/installer/codetools.json5"),
                           "--set", f"version={version}", "--out", str(msi)]).returncode


if __name__ == "__main__":
    sys.exit(main())
