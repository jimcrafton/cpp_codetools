#!/bin/sh
# Builds codetools_agent (and with `tests` agent_tests) here, and copies it to a folder as codetools_agent-<system>-<cpu>.
#   build.sh <folder> [tests]
# CMAKE_ARGS: more for cmake, such as a cross compiler (-DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++, with AGENT_CPU=aarch64).
set -e
source="$(cd "$(dirname "$0")" && pwd)"
out="$(cd "$1" && pwd)"
case "$(uname -s)" in Darwin) system=macos;; *) system=linux;; esac
cpu="${AGENT_CPU:-$(uname -m)}"
name="codetools_agent-$system-$cpu"
# On this side's own disk, one folder for each folder it is made for.
build="$HOME/.cache/codetools/agent-build/$cpu-$(printf %s "$out" | cksum | cut -d ' ' -f 1)"
mkdir -p "$build"
generator=""
if command -v ninja >/dev/null; then generator="-G Ninja"; fi
tests=OFF
if [ "$2" = tests ]; then tests=ON; fi
# shellcheck disable=SC2086
cmake $generator -S "$source" -B "$build" -DAGENT_TESTS=$tests $CMAKE_ARGS > "$build/configure.log" || { cat "$build/configure.log"; exit 1; }
cmake --build "$build" --parallel
cp "$build/codetools_agent" "$out/$name.new"
mv -f "$out/$name.new" "$out/$name"
if [ $tests = ON ]; then echo "$build/agent_tests" > "$out/agent_tests.txt"; fi
