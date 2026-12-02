#!/bin/sh
# SoR2: wgranie wersji testowej na Amigę (blokada wzięta wcześniej!).
# sh tools/sor2_deploy.sh [cfg] [katalog]   -> program, okno startowe, ikona, ROM, nagrania
# ROM i nagrania są prywatne – tylko na Amigi użytkownika.
cd "$(dirname "$0")/.."
CFG=${1:-C:/amiga-dev/amiagent.cfg}; D=${2:-Work:Games/SoR2-test}
R="python tools/amiga_remote.py --config $CFG"
ICON=${ICON:-}
$R run "MakeDir $D $D/rom $D/sounds ALL" > /dev/null
$R put port/amiga/native/build/SoR2Native "$D/SoR2Native" || exit 1
$R put port/amiga/launcher/build/SoR2 "$D/SoR2" || exit 1
[ -n "$ICON" ] && $R put "$ICON" "$D/SoR2.info"
$R put private/rom/sor2.md "$D/rom/sor2.md" || exit 1
n=0
for f in private/sounds/amiga/*.snd private/sounds/amiga/index.txt; do
    $R put "$f" "$D/sounds/$(basename "$f")" > /dev/null || { echo "BLAD: $f"; exit 1; }
    n=$((n + 1))
done
echo "[deploy] nagrań: $n"
$R run "List $D/sounds QUICK" | tail -2
