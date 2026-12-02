#!/bin/sh
# SoR2 3.4: testy wyjścia i pamięci na prawdziwej Amidze (blokada wzięta wcześniej!).
# sh tools/sor2_exit_tests.sh [cfg] [rund=3]  -> private/bench/exit_*.log, podsumowanie na końcu
# Każda runda: start z Shella + Ctrl-C, start z Shella + Esc Esc, start z ikony (wbrun okna
# startowego z ENV:SoR2AutoPlay) + Esc Esc. Po każdym wyjściu Avail FLUSH (log z RAM: usunięty).
cd "$(dirname "$0")/.."
CFG=${1:-C:/amiga-dev/amiagent.cfg}; ROUNDS=${2:-3}
R="python tools/amiga_remote.py --config $CFG"
D=Work:Games/SoR2-test
GAME="$D/SoR2Native $D/rom/sor2.md bootstart 20000000 2000000000 NODEAD TRACE=none CLUT SOUND=$D/sounds SNDOUT=PAULA"
OUT=private/bench; mkdir -p $OUT
SUM=$OUT/exit_summary.txt; : > $SUM

avail() {   # wolna pamięć Chip i Fast po Avail FLUSH
    $R run "Delete RAM:sor2_native.log QUIET" > /dev/null
    $R run "Avail FLUSH" | awk '/^chip/{c=$2} /^fast/{f=$2} END{print c, f}'
}
running() { $R titles | grep -q "Streets of Rage 2"; }
wait_gone() {
    for i in $(seq 1 20); do running || return 0; sleep 1; done
    return 1
}
esc_quit() {
    $R key esc --window "Streets of Rage 2" > /dev/null; sleep 1
    $R key esc --window "Streets of Rage 2" > /dev/null
}
one() {     # nazwa, sposób startu, sposób wyjścia
    name=$1
    case $2 in
        shell) $R start "$GAME" > /dev/null ;;
        icon)  $R run "SetEnv SoR2AutoPlay 1" > /dev/null
               $R run "RAM:wbrun $D/SoR2" > /dev/null ;;
    esac
    ok=0
    for i in $(seq 1 30); do running && { ok=1; break; }; sleep 1; done
    sleep 15                                          # intro, dźwięk
    [ "$2" = icon ] && $R run "UnSetEnv SoR2AutoPlay" > /dev/null
    case $3 in
        ctrlc) $R stop SoR2Native > /dev/null ;;
        esc)   esc_quit ;;
    esac
    wait_gone && gone=1 || gone=0
    sleep 2
    $R get RAM:sor2_native.log "$OUT/exit_$name.log" > /dev/null 2>&1
    left=$($R run "Status" | grep -c "SoR2")
    m=$(avail)
    echo "$name start=$ok koniec=$gone procesy_SoR2=$left pamiec(chip fast)=$m" | tee -a $SUM
}

$R put ../Diablo/tools/amiga/bin/wbrun RAM:wbrun > /dev/null 2>&1 || \
    $R put /c/Workprojects/AmigaGAMES/Diablo/tools/amiga/bin/wbrun RAM:wbrun > /dev/null
$R run "UnSetEnv SoR2AutoPlay" > /dev/null
echo "przed pamiec(chip fast)=$(avail)" | tee -a $SUM
for r in $(seq 1 $ROUNDS); do
    one "r${r}_shell_ctrlc" shell ctrlc
    one "r${r}_shell_esc"   shell esc
    one "r${r}_icon_esc"    icon  esc
done
$R run "Delete RAM:wbrun QUIET" > /dev/null
$R run "UnSetEnv SoR2AutoPlay" > /dev/null
echo "po pamiec(chip fast)=$(avail)" | tee -a $SUM
