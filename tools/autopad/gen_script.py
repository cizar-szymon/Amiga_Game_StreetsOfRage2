"""Generuje skrypt wejść wersji PC (format 'klatka:przycisk+/-', jeden na linię).
Użycie: python gen_script.py WYJSCIE [wariant]
  intro  – start, wybór Raya (A), przewijanie tekstów B co 2 s do klatki 6000
  walk   – jak intro, potem marsz w prawo z ogniem (A trzymane w seriach) i skokami (B)
"""
import sys
out, var = sys.argv[1], (sys.argv[2] if len(sys.argv) > 2 else 'walk')
ev = []
def tap(f, b, n=6):
    ev.append((f, b, '+')); ev.append((f + n, b, '-'))
tap(1900, 'start'); tap(2500, 'a')
f = 2700
while f < 5000:
    tap(f, 'b'); f += 120
if var == 'walk':
    end = int(sys.argv[3]) if len(sys.argv) > 3 else 40000
    f = 5000
    ev.append((f, 'right', '+'))
    while f < end:
        ev.append((f, 'a', '+')); ev.append((f + 40, 'a', '-'))
        if (f // 50) % 5 == 0: tap(f + 45, 'b', 10)
        if (f // 50) % 37 == 0: tap(f + 10, 'start', 4); tap(f + 30, 'start', 4)  # wyjście z ekranów pośrednich
        f += 50
    ev.append((end, 'right', '-'))
ev.sort()
with open(out, 'w') as fo:
    for fr, b, s in ev: fo.write(f'{fr}:{b}{s}\n')
print(len(ev), 'zdarzeń ->', out)
