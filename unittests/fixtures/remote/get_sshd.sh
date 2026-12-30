#!/bin/sh
# The sshd that the remote tests talk to (unittests/wslssh.h): Ubuntu's own package, unpacked in ~/.cache, not installed. It needs no root and
# opens no port. From Windows, in this folder:  wsl -e sh ./get_sshd.sh
set -e
folder="$HOME/.cache/codetools-tests/sshd"
mkdir -p "$folder"
cd "$folder"
if [ ! -x root/usr/sbin/sshd ]; then
    apt-get download openssh-server
    dpkg -x openssh-server_*.deb root
    rm -f openssh-server_*.deb
fi
echo "$folder/root/usr/sbin/sshd"
