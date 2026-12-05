#!/bin/sh
# SoR2 (4.12.2026): wszystkie nagrania od nowa poprawioną nagrywarką (commit 2787595: klatka bez cykli
# sterownika, nagłówek WAV 53 267 Hz przy NTSC). Jak sor2_rec_all.sh, ale stare katalogi przenosi
# wcześniej ręcznie (private/sounds/old/<data>/) i muzyka idzie po 12 procesów (16 rdzeni).
# Użycie (z katalogu projektu): sh tools/sor2_rec_all2.sh > private/sounds/rec_all2.txt 2>&1
set -e
cd "$(dirname "$0")/.."
S=private/sounds
for d in raw raw100 cls100 cls160 sel amiga; do [ -d "$S/$d" ] && { echo "$S/$d istnieje – najpierw przenieś stare"; exit 1; }; done
SE=$(python -c "print(' '.join('04%02X'%i for i in range(0x20,0x57)))")
VO=$(python -c "print(' '.join('02%02X'%i for i in range(0x00,0x35)))")
MU=$(python -c "print(' '.join('01%02X'%i for i in range(0x00,0x1C)))")
CL=""; for c in 03 06 07; do for i in 25 2A 2F 30 4C 4D 4E 4F 56; do CL="$CL $c$i"; done; done
date; echo "[rec] muzyka"
sh tools/sor2_rec.sh ../../$S/raw 300 "$MU" 12 > /dev/null
date; echo "[rec] efekty i głosy"
sh tools/sor2_rec.sh ../../$S/raw 20 "$SE $VO" 12 > /dev/null
AT=100 sh tools/sor2_rec.sh ../../$S/raw100 20 "$SE" 12 > /dev/null
AT=100 sh tools/sor2_rec.sh ../../$S/cls100 20 "$CL" 12 > /dev/null
sh tools/sor2_rec.sh ../../$S/cls160 20 "$CL" 12 > /dev/null
date; echo "[rec] wybór efektów, konwersja"
python tools/sor2_pick_se.py $S/raw $S/raw100 $S/sel
python tools/sor2_pick_se.py $S/cls100 $S/cls160 $S/sel --classes 03,06,07
LIM=$(grep -h LIMIT $S/raw/01*.log | awk '{print $2}' | paste -sd, -)
PYTHONIOENCODING=utf-8 python tools/snd_convert_sor2.py --limit-ids "$LIM"
date; echo "[rec_all2] gotowe"
