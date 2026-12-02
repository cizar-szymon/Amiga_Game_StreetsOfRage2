#!/usr/bin/env python3
"""Skrypt wejść do testów bez gracza: Start co 100 klatek na początku, potem marsz w prawo
z ogniem (B) i skokami (C), co jakiś czas w lewo i w górę/dół (drabiny).

Użycie: python tools/autopad/gen_walk.py KLATEK > tools/autopad/walk.txt
Format jak w Urban Strike: "klatka:przycisk+/-" (up down left right a b c start).
"""
import random
import sys

n = int(sys.argv[1]) if len(sys.argv) > 1 else 20000
seed = int(sys.argv[2]) if len(sys.argv) > 2 else 1
rnd = random.Random(seed)
ev = []
for f in range(300, 1300, 100):
    ev += [f"{f}:start+", f"{f + 8}:start-"]
f = 1400
held = None
while f < n:
    d = rnd.choice(['right'] * 6 + ['left', 'up', 'down'])
    if held != d:
        if held:
            ev.append(f"{f}:{held}-")
        ev.append(f"{f}:{d}+")
        held = d
    span = rnd.randint(30, 200)
    for g in range(f + 5, f + span, 12):
        ev += [f"{g}:b+", f"{g + 6}:b-"]
    if rnd.random() < 0.3:
        ev += [f"{f + 10}:c+", f"{f + 18}:c-"]
    if '--nostart' not in sys.argv and rnd.random() < 0.05:   # Start w trakcie (dalej po game over / ekrany między poziomami; w grze = pauza)
        ev += [f"{f + 20}:start+", f"{f + 28}:start-"]
    f += span
print(" ".join(ev))
