# Drops lldb's statistics (large, and different each time) from the recordings beside this file.
import json
import pathlib

for path in (pathlib.Path(__file__).parent / "recorded").glob("*.txt"):
    lines = []
    for line in path.read_text(encoding="utf-8").split("\n"):
        if line.startswith("< ") and "$__lldb_statistics" in line:
            message = json.loads(line[2:])
            message["body"].pop("$__lldb_statistics")
            line = "< " + json.dumps(message, separators=(",", ":"))
        lines.append(line)
    path.write_text("\n".join(lines), encoding="utf-8", newline="\n")
