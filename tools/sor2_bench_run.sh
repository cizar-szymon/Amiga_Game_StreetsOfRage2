#!/bin/sh
# SoR2: jeden przebieg pomiarowy na Amidze (blokada amiga2 wzięta wcześniej!).
# sh tools/sor2_bench_run.sh NAZWA "DODATKOWE OPCJE" [cfg]  -> private/bench/NAZWA.log
# Gra z AUTOPAD=bench.txt (tools/sor2_bench_pad.py) i AUTOQUIT=7600 (ok. 127 s), z dźwiękiem.
cd "$(dirname "$0")/.."
NAME=$1; OPT=$2; CFG=${3:-C:/amiga-dev/amiagent-2.cfg}
R="python tools/amiga_remote.py --config $CFG"
D=Work:Games/SoR2-test
mkdir -p private/bench
$R run "Delete RAM:sor2_native.log QUIET" > /dev/null
$R start "$D/SoR2Native $D/rom/sor2.md bootstart 20000000 2000000000 NODEAD TRACE=none CLUT SOUND=$D/sounds SNDOUT=PAULA STATS AUTOPAD=$D/bench.txt AUTOQUIT=7600 $OPT" > /dev/null
sleep 20
for i in $(seq 1 40); do
    $R titles | grep -q "Streets of Rage 2" || break
    sleep 5
done
sleep 3
$R get RAM:sor2_native.log "private/bench/$NAME.log" > /dev/null && echo "[bench] $NAME gotowe"
grep "\[stats\] na klatkę\|\[stats\] render:\|\[pk\]\|\[ct\] droga\|czas gry" "private/bench/$NAME.log"
