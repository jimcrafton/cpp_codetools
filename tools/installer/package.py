"""Builds the codetools MSI from the command line, as Build > Build Installer does in the IDE. Installs nothing on this machine.

    cmake --preset installer
    cmake --build --preset installer
    python tools/installer/package.py [--build-dir out/ninja/installer] [--stage-only]

Stages the files in out/installer/stage, which it empties first, checks them, and writes
out/installer/codetools-<version>.msi. cmake/installcheck.cmake refuses a build that mustn't ship.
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
REQUIRED = ["codetools.exe", "codetools_mcp.exe", "codetools_askpass.exe", "codetools_profile.exe", "codetools_collector.exe", "winstaller.exe", "libclang.dll", "dbgeng.dll", "dbgmodel.dll", "msvcp140.dll", "vcruntime140.dll",
            "vcruntime140_1.dll", "Resources/codetools.newui", "Resources/explorer.newui", "Resources/textinputdialog.newui",
            "Resources/templates/console/template.json5", "clang/include/stddef.h", "clang/include/immintrin.h"]
UNWANTED = re.compile(r"\.(pdb|ilk|lib|exp|bak)$|(^|/)__pycache__(/|$)|_tests?\.exe$|^testharness|(^|/)claude\.exe$", re.IGNORECASE)
DEBUG_RUNTIME = re.compile(rb"(?i)\b(msvcp140d|vcruntime140d|ucrtbased)\.dll")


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
    parser = argparse.ArgumentParser(description="Builds the codetools MSI from a build of the preset \"installer\".")
    parser.add_argument("--build-dir", type=Path, default=ROOT / "out/ninja/installer")
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--config", type=Path, default=ROOT / "deploy/installer.json5", help="the installer settings")
    parser.add_argument("--stage-only", action="store_true", help="stop before building the MSI")
    options = parser.parse_args()
    build_dir = options.build_dir.resolve()

    # This script's own folder.
    output = ROOT / "out/installer"
    stage = output / "stage"
    if stage.exists():
        shutil.rmtree(stage)
    for component in COMPONENTS:
        subprocess.run([options.cmake, "--install", str(build_dir), "--prefix", str(stage), "--component", component],
                       check=True, stdout=subprocess.DEVNULL)
    check_stage(stage)
    version = (build_dir / "installer/version.txt").read_text(encoding="utf-8").strip()
    print(f"Version {version}")
    if options.stage_only:
        return 0

    msi = output / f"codetools-{version}.msi"
    return subprocess.run([str(stage / "winstaller.exe"), "build", str(options.config.resolve()), "--set", f"version={version}",
                           "--set", f"source={stage}", "--out", str(msi)]).returncode


if __name__ == "__main__":
    sys.exit(main())
