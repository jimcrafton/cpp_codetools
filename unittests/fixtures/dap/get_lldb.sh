#!/bin/sh
# The two lldb-dap that remote_tests uses besides an installed gdb: 20 from Ubuntu 24.04 and 23 from apt.llvm.org, unpacked in ~/.cache, not
# installed (561 MB, x86-64). From Windows, in this folder:  wsl -e sh ./get_lldb.sh
set -e
folder="$HOME/.cache/codetools-tests/lldb"
site="https://apt.llvm.org/noble"
mkdir -p "$folder/deb"
cd "$folder/deb"
if [ ! -x "$folder/23/usr/lib/llvm-23/bin/lldb-dap" ]; then
    curl -sSf "$site/dists/llvm-toolchain-noble-23/main/binary-amd64/Packages.gz" | gunzip > packages
    mkdir -p "$folder/23"
    for name in lldb-23 liblldb-23 libllvm23 libclang-cpp23 python3-lldb-23; do
        # Its file and checksum, from the list.
        found="$(awk -v name="$name" 'BEGIN { RS = ""; FS = "\n" } $1 == "Package: " name { for (i = 1; i <= NF; i++) { if ($i ~ /^Filename: /) f = substr($i, 11); if ($i ~ /^SHA256: /) s = substr($i, 9) } print f " " s; exit }' packages)"
        curl -sSf -o "$name.deb" "$site/${found% *}"
        echo "${found#* }  $name.deb" | sha256sum -c -
        dpkg -x "$name.deb" "$folder/23"
    done
fi
if [ ! -x "$folder/20/usr/lib/llvm-20/bin/lldb-dap" ]; then
    apt-get download lldb-20 liblldb-20 libllvm20 libclang-cpp20 python3-lldb-20
    mkdir -p "$folder/20"
    for file in *_*.deb; do
        dpkg -x "$file" "$folder/20"
    done
fi
rm -rf "$folder/deb"
echo "$folder"
