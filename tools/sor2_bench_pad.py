#!/usr/bin/env python3
"""SoR2: skrypt pada 1 do pomiarów (AUTOPAD= na Amidze, US_SCRIPT_FILE na PC): Start przez tytuł,
menu (1 PLAYER), wybór postaci, potem marsz w prawo z ciosami (B) i skokami (C) przez N sekund.
Bez Startu w trakcie gry (Start = pauza). Użycie: python tools/sor2_bench_pad.py PLIK [sekund_gry=80]"""
import sys
out = sys.argv[1]
secs = int(sys.argv[2]) if len(sys.argv) > 2 else 80
ev = []
def tap(f, b, n=6):
    ev.extend([f"{f}:{b}+", f"{f + n}:{b}-"])
for f in (1600, 1750, 1900, 2100, 2250, 2400):   # tytuł, menu, 1 PLAYER, wybór postaci
    tap(f, "start")
f = 2700
end = f + secs * 60
while f < end:
    ev.append(f"{f}:right+")
    for k in range(6):                       # 6 ciosów co 10 klatek
        tap(f + 20 + k * 10, "b", 4)
    tap(f + 90, "c", 4)                      # skok
    ev.append(f"{f + 110}:right-")
    f += 120
open(out, "w", newline="\n").write(" ".join(ev) + "\n")
print(out, len(ev), "zdarzeń, koniec klatka", f)
