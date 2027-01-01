#!/bin/sh
# The core dumps that the tests open, made by gdb: what the system does with a crash is its own setting. Run in the folder with `target`.
set -e
here=$(dirname "$0")
rm -f "a core" "many core" made
c++ -g -O0 -pthread -o many "$here/many.cpp"
gdb -q -batch -ex run -ex "generate-core-file made" --args "$PWD/target" crash >/dev/null 2>&1
mv made "a core"
gdb -q -batch -ex run -ex "generate-core-file made" "$PWD/many" >/dev/null 2>&1
mv made "many core"
