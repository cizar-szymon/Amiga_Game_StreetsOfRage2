#!/bin/sh
# SoR2: gra przy małej ilości wolnej pamięci (MemHog). sh tools/sor2_memtest.sh <KB wolnych> [SoR2Native]
# Blokada amiga1 wzięta wcześniej. Gra z Work:Games/SoR2memtest/SoR2, nagrania z Work:Games/SoR2/sounds.
cd "$(dirname "$0")/.."
R="python tools/amiga_remote.py"
G=Work:Games/SoR2memtest/SoR2
EXE=${2:-$G/SoR2Native}
$R run "Delete RAM:sor2_native.log QUIET" > /dev/null
$R start "RAM:MemHog $1" > /dev/null; sleep 3
$R start "$EXE $G/rom/sor2.md bootstart 20000000 2000000000 NODEAD TRACE=none CLUT SOUND=Work:Games/SoR2/sounds SNDOUT=PAULA" > /dev/null
sleep 12
$R titles | head -4
$R shot private/bench/rel/mem_$1.png > /dev/null
$R run "Status" | grep -ci "sor2native" | sed 's/^/procesów gry: /'
