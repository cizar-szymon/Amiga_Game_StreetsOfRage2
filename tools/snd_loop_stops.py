"""Ranger X: ocena wyników tools/snd_loop_stops.sh – które komendy przerywają zapętlone efekty.

Plik port/pc/build/loopstops/<L>_<E>.txt: rozpiętość sygnału co 30 klatek (f = 0, 30, ..., 570);
pętla L startuje w klatce 30, komenda E w klatce 200. „Zatrzymuje”, gdy średnia z klatek 450–570
spada poniżej 15% średniej samej pętli (<L>_none) w tych samych klatkach.
    python tools/snd_loop_stops.py
"""
import glob
import os
import sys

D = os.path.join(os.path.dirname(__file__), '..', 'port', 'pc', 'build', 'loopstops')


def late(path):
    v = [int(x) for x in open(path).read().split()]
    t = v[15:]                       # f = 450 .. 570
    return sum(t) / len(t) if t else None


res = {}
for p in glob.glob(os.path.join(D, '*.txt')):
    L, E = os.path.basename(p)[:-4].split('_')
    res.setdefault(L, {})[E] = late(p)
for L in sorted(res):
    base = res[L].get('none')
    if not base:
        print(f'{L}: brak przebiegu samej pętli'); continue
    stops = sorted(E for E, a in res[L].items() if E != 'none' and a is not None and a < 0.15 * base)
    part = sorted(E for E, a in res[L].items() if E != 'none' and a is not None and 0.15 * base <= a < 0.6 * base)
    print(f'{L}: sama pętla {base:.0f}, przebiegów {len(res[L]) - 1}; zatrzymują: {" ".join(stops) or "-"}'
          + (f'; ciszej: {" ".join(part)}' if part else ''))
sys.exit(0)
