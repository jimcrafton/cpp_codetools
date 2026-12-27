"""Records every key the GUI tests type and who took it in the IDE, to catch a lost key (IDE-TERM-1). See README.md.

    python record_keys.py run                    one full GUI suite, about 10 minutes; takes the mouse and keyboard
    python record_keys.py run --times 3          up to 3, ending at the first lost key or failed test
    python record_keys.py run --filter Terminal* only these tests
    python record_keys.py compare <folder>       the comparison again, from a run's folder
"""
import argparse
import collections
import difflib
import re
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO = HERE.parents[1]
OUT = REPO / "out/keylog"
BIN = OUT / "bin"
TESTS = REPO / "out/ninja/ninja-debug/guitest/codetools_guitests.exe"
UNICODE_KEY = "vk=e7"   # what SendInput's KEYEVENTF_UNICODE arrives as
KEY_UP = 0x80
WM_CHAR = "102"


def build():
    sources = {"keytap.cpp": "keytap.dll", "key_watch.cpp": "key_watch.exe", "sent_keys.cpp": "sent_keys.exe"}
    if all((BIN / made).exists() and (BIN / made).stat().st_mtime > (HERE / source).stat().st_mtime for source, made in sources.items()):
        return
    vcvars = next(Path("C:/Program Files/Microsoft Visual Studio").glob("*/*/VC/Auxiliary/Build/vcvars64.bat"), None)
    if vcvars is None:
        raise SystemExit("no Visual Studio C++ tools found")
    BIN.mkdir(parents=True, exist_ok=True)
    lines = ["@echo off", f'call "{vcvars}" >nul 2>nul', f'cd /d "{BIN}"']
    for source, made in sources.items():
        kind = "/LD " if made.endswith(".dll") else ""
        lines.append(f'cl /nologo /O2 /EHsc /std:c++17 /DUNICODE /D_UNICODE {kind}"{HERE / source}" /Fe{made} user32.lib || exit /b 1')
    script = BIN / "build.bat"
    script.write_text("\n".join(lines) + "\n")
    done = subprocess.run(["cmd", "/c", str(script)], capture_output=True, text=True)
    if done.returncode != 0:
        raise SystemExit(done.stdout + done.stderr)


def typed(folder):
    """The characters sent: (milliseconds, code). And how many events a hook blocked."""
    sent, blocked = [], 0
    for line in (folder / "sent.log").read_text().splitlines():
        parts = line.split()
        if len(parts) > 5 and parts[1] == "HOOK":
            blocked += parts[5] != "blocked=0"
            if parts[2] == UNICODE_KEY and int(parts[4][6:], 16) & KEY_UP == 0:
                sent.append((float(parts[0]), int(parts[3][5:], 16)))
    return sent, blocked


def taken(folder):
    """The characters the IDEs took: (milliseconds, code, process). And how often each caller took a key."""
    got, callers = [], collections.Counter()
    for line in (folder / "taken.log").read_text(errors="replace").splitlines():
        parts = line.split()
        if len(parts) < 9 or parts[2:4] != ["G", "take"]:
            continue
        if parts[4] == WM_CHAR and int(parts[6], 16) == 1:   # scan code 0: simulated Unicode, not Enter or Escape
            got.append((float(parts[1]), int(parts[5], 16), parts[0]))
        callers[next((frame for frame in parts[9:] if frame.startswith("codetools.exe")), "?")] += 1
    return got, callers


def compare(folder):
    """Prints what was sent and not taken. True when a few characters are missing: a lost key."""
    (sent, blocked), (got, callers) = typed(folder), taken(folder)
    print(f"sent {len(sent)}, taken {len(got)}, blocked by a hook {blocked}")
    for caller, count in callers.most_common(5):
        print(f"  {count:6} keys taken by {caller}")
    sent_codes, got_codes = [c for _, c in sent], [c for _, c, _ in got]
    lost = False
    for kind, i1, i2, j1, j2 in difflib.SequenceMatcher(None, sent_codes, got_codes, autojunk=False).get_opcodes():
        if kind == "equal":
            continue
        text = lambda codes: repr("".join(map(chr, codes)))
        at = f"sent at {sent[i1][0]:.1f} ms" if i1 < len(sent) else ""
        print(f"  {text(sent_codes[i1:i2])} arrived as {text(got_codes[j1:j2])} {at}, after {text(sent_codes[max(0, i1 - 40):i1])}")
        lost = lost or i2 - i1 <= 5   # a whole string missing: an IDE that was not watched
    return lost


def record(gtest_filter):
    folder = OUT / time.strftime("%Y%m%d-%H%M%S")
    folder.mkdir(parents=True)
    logs = [folder / "taken.log", folder / "sent.log"]
    recorders = []
    try:
        recorders.append(subprocess.Popen([str(BIN / "key_watch.exe"), "codetools.exe", str(logs[0])], cwd=BIN))
        recorders.append(subprocess.Popen([str(BIN / "sent_keys.exe"), str(logs[1])], cwd=BIN))
        time.sleep(1)
        if any(recorder.poll() is not None for recorder in recorders):
            raise SystemExit("a recorder did not start")
        with open(folder / "tests.log", "w") as out:
            code = subprocess.run([str(TESTS), f"--gtest_filter={gtest_filter}"], cwd=REPO, stdout=out, stderr=subprocess.STDOUT).returncode
    finally:
        for log in logs:
            Path(f"{log}.stop").touch()
        for recorder in recorders:
            recorder.wait(10)
    logs[0].touch()   # no IDE was started
    for line in sorted(set(re.findall(r"^\[  (?:PASSED|FAILED).*$", (folder / "tests.log").read_text(errors="replace"), re.M))):
        print(line)
    print(folder)
    return folder, code


def main():
    sys.stdout.reconfigure(errors="backslashreplace")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    run = commands.add_parser("run")
    run.add_argument("--times", type=int, default=1)
    run.add_argument("--filter", default="*")
    commands.add_parser("compare").add_argument("folder", type=Path)
    arguments = parser.parse_args()
    if arguments.command == "compare":
        return 1 if compare(arguments.folder) else 0
    build()
    for _ in range(arguments.times):
        folder, code = record(arguments.filter)
        if compare(folder) or code != 0:
            return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
