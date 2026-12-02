#!/bin/sh
# Seria zrzutów clutshot z Amigi (AmiAgent): amiga_shots.sh CFG KATALOG LICZBA ODSTEP_S
cfg=$1; out=$2; n=$3; dt=$4
mkdir -p "$out"
i=0
while [ $i -lt $n ]; do
  python tools/amiga_remote.py --config "$cfg" run "Work:Games/Contra-test/clutshot" >/dev/null 2>&1
  python tools/amiga_remote.py --config "$cfg" get RAM:clutshot.ppm "$out/s$(printf %02d $i).ppm" >/dev/null 2>&1
  i=$((i+1)); sleep "$dt"
done
