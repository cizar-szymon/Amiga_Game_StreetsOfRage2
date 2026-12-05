#!/usr/bin/env python3
"""SoR2 (4.12.2026): tempo nagrania względem wzorca (MAME). Obwiednie RMS 200 Hz obu plików (czas wg
nagłówka WAV), szukanie skali czasu s i przesunięcia o najlepszej korelacji. s = 1,000 – tempo jak we wzorcu;
s < 1 – nagranie wolniejsze. Użycie: python tools/sor2_tempo_cmp.py wzorzec.wav nagranie.wav [od_s] [dl_s]"""
import sys, wave
import numpy as np

def env(path, fs=200):
    w = wave.open(path); r = w.getframerate(); n = w.getnframes(); ch = w.getnchannels()
    d = np.frombuffer(w.readframes(n), dtype='<i2').astype(np.float64).reshape(-1, ch).mean(axis=1)
    hop = r / fs
    m = int(len(d) / hop)
    e = np.array([np.sqrt(np.mean(d[int(i * hop):int((i + 1) * hop)] ** 2) + 1e-9) for i in range(m)])
    return np.log(e), r

ref, rr = env(sys.argv[1]); rec, r2 = env(sys.argv[2])
t0 = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
L = float(sys.argv[4]) if len(sys.argv) > 4 else 20.0
fs = 200
seg = rec[int(t0 * fs):int((t0 + L) * fs)]
best = (-2, 0, 0)
for s in np.arange(0.85, 1.15, 0.002):
    # nagranie w czasie wzorca: próbka t nagrania = t*s w czasie wzorca  -> resample segmentu
    x = np.interp(np.arange(0, len(seg) * s) / s, np.arange(len(seg)), seg)
    x = (x - x.mean()) / (x.std() + 1e-9)
    n = len(x)
    for off in range(0, len(ref) - n, 2):
        y = ref[off:off + n]
        c = float(np.dot(x, (y - y.mean()) / (y.std() + 1e-9))) / n
        if c > best[0]: best = (c, s, off / fs)
print("rate %d / %d Hz; najlepsza skala %.3f (nagranie %s), korelacja %.3f, we wzorcu od %.2f s" %
      (rr, r2, best[1], "wolniejsze" if best[1] < 0.995 else "szybsze" if best[1] > 1.005 else "jak wzorzec", best[0], best[2]))
