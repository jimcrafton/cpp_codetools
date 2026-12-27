"""Records what the CPU does while codetools opens a file or someone types in it, and lists the functions. See docs/benchmarks.md, "Profiling".

    python profile_ide.py open 10mb              opens the file, until quiet; sends no input
    python profile_ide.py typing 10mb            fast typing at its top; takes the mouse and keyboard
    python profile_ide.py report <folder>        the tables again, from a recording's folder

Uses Visual Studio's command-line profiler (no administrator needed) and xperf from the Windows Performance Toolkit.
"""
import argparse
import collections
import os
import re
import statistics
import subprocess
import sys
import time
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools/bench/editors"))
BUILD = REPO / "out/ninja/ninja-profile"
os.environ.setdefault("CT_EXE", str(BUILD / "codetools.exe"))
import editor_bench as bench  # noqa: E402

COLLECTOR = next(Path("C:/Program Files/Microsoft Visual Studio").glob("*/[CPE]*/Team Tools/DiagnosticsHub/Collector"), None)
XPERF = Path("C:/Program Files (x86)/Windows Kits/10/Windows Performance Toolkit/xperf.exe")
SESSION = "78"
BURSTS = 3

# What a sample was doing: the first of these that its stack's innermost matching frame names.
KINDS = [
    ("DirectWrite", r"^dwrite\.dll!"),
    ("lexing", r"!lex::"),
    ("folds", r"cppFoldsFor|FoldsFor|keepCollapsed|setFolds"),
    ("copying the text", r"toWideString|fromWide|PieceTree::str|PieceTree::substring"),
    ("the first layout, and later ones", r"TextLayoutEngine::update|replaceEditedLines|updateFontRuns|refreshFontRuns|LineList"),
    ("expanding layers", r"expandStyleLayer"),
    ("setStyleLayer", r"TextControl::(setStyleLayer|replaceLayer|rebuildStyles|indexRanges|catchUp|setFontRuns|restyle)|adjustForEdit"),
    ("building the ranges", r"appendStyleRanges|takeProblems|addProblemRange"),
    ("painting", r"::paint\b|TextRenderer::|BLContext|drawLayouts|bl::|flushPaint|onPaint"),
]


def collector(*arguments):
    done = subprocess.run([str(COLLECTOR / "VSDiagnostics.exe"), *map(str, arguments)], capture_output=True, text=True,
                          creationflags=subprocess.CREATE_NO_WINDOW)
    if done.returncode != 0:
        raise SystemExit(f"VSDiagnostics {arguments[0]} failed:\n{done.stdout}{done.stderr}")


def attach(editor, folder):
    collector("start", SESSION, f"/attach:{editor.process.pid}", f"/loadConfig:{COLLECTOR / 'AgentConfigs/CpuUsageHigh.json'}",
              f"/scratchLocation:{folder}")


def stop(folder):
    collector("stop", SESSION, f"/output:{folder / 'recording.diagsession'}")


def quiet(editor, limit=60, still=2.0):
    end = time.perf_counter() + limit
    last, at = editor.cpu_seconds(), time.perf_counter()
    while time.perf_counter() < end and time.perf_counter() - at < still:
        time.sleep(0.25)
        now = editor.cpu_seconds()
        if now - last > 0.05:
            at = time.perf_counter()
        last = now


def record(what, size, folder):
    bench.end_editors_with_us()
    folder.mkdir(parents=True, exist_ok=True)
    editor = bench.Editor("codetools", bench.corpus(size))
    try:
        if what == "open":
            bench.wait_for_quiet()
            # Attached to at once, so the program's own start (before the file is read) is partly missing.
            editor.start()
            attach(editor, folder)
            quiet(editor)
        else:
            print(bench.brief(bench.open_and_settle(editor)))
            editor.bring_forward()
            hands = bench.Hands(editor)
            x, y, width, height = editor.rect()
            hands.click(x + width * 0.45, y + height * 0.5)
            time.sleep(0.5)
            hands.key(bench.VK["home"], ctrl=True)
            for _ in range(5):
                hands.key(bench.VK["down"])
                time.sleep(0.05)
            hands.key(bench.VK["end"])
            hands.move(x + width * 0.5, y + 8)
            left, top, right, _ = bench.line_being_typed(editor, hands)
            line = bench.Grabber(left, top - 2, min(1200, right - left), 24)
            quiet(editor)
            attach(editor, folder)
            time.sleep(1)
            for burst in range(BURSTS):
                ms = bench.fast_typing(hands, line)["ms"][0]
                print(f"burst {burst + 1}: the picture is final {ms:.0f} ms after the last key", flush=True)
            time.sleep(1)
        stop(folder)
        (folder / "pid.txt").write_text(str(editor.process.pid))
    finally:
        editor.end()


def samples_of(folder):
    """(microseconds, thread, [innermost frame, ...]) for each sample of the editor's."""
    pid = (folder / "pid.txt").read_text().strip()
    text = folder / "samples.txt"
    if not text.exists():
        with zipfile.ZipFile(folder / "recording.diagsession") as archive:
            traces = [i for i in archive.namelist() if i.endswith(".etl")]
            for i, name in enumerate(traces):
                (folder / f"{i}.etl").write_bytes(archive.read(name))
        environment = dict(os.environ, _NT_SYMBOL_PATH=str(BUILD), _NT_SYMCACHE_PATH=str(folder / "symcache"))
        subprocess.run([str(XPERF), "-i", str(folder / "0.etl"), "-symbols", "-o", str(text), "-a", "dumper"], env=environment,
                       check=True, capture_output=True)
    found = collections.OrderedDict()
    with open(text, encoding="utf-8", errors="replace") as lines:
        for line in lines:
            event = line.lstrip()
            if event.startswith("SampledProfile,"):
                part = line.split(",", 7)
                if f"({pid})" in part[2].replace(" ", ""):
                    found[(part[1].strip(), part[3].strip())] = []
            elif event.startswith("Stack,"):
                part = line.rstrip("\n").split(",", 5)
                stack = found.get((part[1].strip(), part[2].strip()))
                if stack is not None:
                    image, _, function = part[5].strip().partition("!")
                    stack.append(image.strip().strip('"').lower() + "!" + function.strip())
    return [(int(at), thread, stack) for (at, thread), stack in found.items() if stack]


def kind_of(stack):
    for frame in stack:
        for name, pattern in KINDS:
            if re.search(pattern, frame):
                return name
    return "other"


def short(frame):
    frame = re.sub(r"0x[0-9a-f]+$", "(no symbol)", frame.replace("codetools.exe!", ""))
    while re.search(r"<[^<>]*>", frame):
        frame = re.sub(r"<[^<>]*>", "", frame)
    return frame[:90].replace("|", "/")


def table(title, stacks, seconds_each):
    total = len(stacks)
    print(f"\n### {title}: {total * seconds_each * 1000:,.0f} ms of CPU\n")
    kinds = collections.Counter(kind_of(stack) for stack in stacks)
    print("| What | Share | ms |\n|---|---|---|")
    for name, count in kinds.most_common():
        print(f"| {name} | {count / total:.0%} | {count * seconds_each * 1000:,.0f} |")
    own = collections.Counter(short(stack[0]) for stack in stacks)
    whole = collections.Counter(f for stack in stacks for f in {short(frame) for frame in stack})
    for heading, counter in (("Exclusive", own), ("Inclusive", whole)):
        print(f"\n| {heading}: function | Share |\n|---|---|")
        for name, count in counter.most_common(22 if counter is whole else 15):
            print(f"| `{name}` | {count / total:.0%} |")


def report(folder):
    samples = samples_of(folder)
    if not samples:
        raise SystemExit("no samples of the editor")
    # The usual time between two samples of a thread that keeps running.
    gaps, last = [], {}
    for at, thread, _ in samples:
        gaps.append(at - last.get(thread, at))
        last[thread] = at
    seconds_each = statistics.median(g for g in gaps if 0 < g < 2000) / 1e6
    print(f"{len(samples):,} samples, one each {seconds_each * 1e6:.0f} us")
    groups = {"UI thread": [], "Highlight worker": [], "Other threads": []}
    for _, _, stack in samples:
        ui = any(f == "codetools.exe!main" for f in stack)
        on_worker = any(re.search(r"analyzeCpp|appendStyleRanges|takeProblems|expandStyleLayer|HighlightController", f) for f in stack)
        groups["UI thread" if ui else "Highlight worker" if on_worker else "Other threads"].append(stack)
    for title, stacks in groups.items():
        if stacks:
            table(title, stacks, seconds_each)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("what", choices=["open", "typing", "report"])
    parser.add_argument("target", help="tiny, 2mb, 10mb, 20mb, 50mb; for report, a folder")
    options = parser.parse_args()
    if options.what == "report":
        folder = Path(options.target)
    else:
        folder = REPO / "out/profile" / f"{options.what}_{options.target}_{time.strftime('%Y%m%d-%H%M%S')}"
        record(options.what, options.target, folder)
        print("recorded:", folder)
    report(folder)


if __name__ == "__main__":
    main()
