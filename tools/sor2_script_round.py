#!/usr/bin/env python3
"""SoR2 PC: skrypt wejść – OPTIONS (A+B na padzie 2), PLAYERS 9, ROUND r, potem 1 PLAYER i marsz z ciosami.
Użycie (w port/pc): python ../../tools/sor2_script_round.py r plik [klatek_gry]"""
import sys
r = int(sys.argv[1]); out = sys.argv[2]; dur = int(sys.argv[3]) if len(sys.argv) > 3 else 2400
ev = ["1600:start+", "1606:start-", "1750:start+", "1756:start-", "1800:2a+", "1800:2b+"]
for f in [1820, 1840, 1860]: ev += [f"{f}:down+", f"{f+5}:down-"]
ev += ["1900:start+", "1906:start-", "1990:2a-", "1990:2b-"]
f = 2150
def tap(b, gap=14):
    global f
    ev.extend([f"{f}:{b}+", f"{f+4}:{b}-"]); f += gap
tap("down", 30)                  # PLAYERS
for _ in range(8): tap("right")
for _ in range(4): tap("down", 30)   # ROUND
for _ in range(r - 1): tap("right")
f += 20; tap("start")            # wyjście z OPTIONS
f += 150
tap("start"); f += 150; tap("start")   # wybór postaci
f += 300
end = f + dur
while f < end:
    ev += [f"{f}:right+", f"{f+50}:right-", f"{f+52}:b+", f"{f+56}:b-", f"{f+66}:b+", f"{f+70}:b-",
           f"{f+80}:c+", f"{f+84}:c-"]
    if (f // 100) % 4 == 0: ev += [f"{f+20}:up+", f"{f+40}:up-"]
    if (f // 100) % 4 == 2: ev += [f"{f+20}:down+", f"{f+40}:down-"]
    f += 100
open(out, "w").write(" ".join(ev))
print(end)
