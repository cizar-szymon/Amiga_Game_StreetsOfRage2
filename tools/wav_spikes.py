"""Szpilki (trzaski) w nagraniu: po filtrze górnoprzepustowym 15 Hz próbki ponad N × percentyl 99,9.
python tools/wav_spikes.py PLIK.wav [N=2.5]"""
import sys, wave
import numpy as np
from scipy.signal import butter, sosfilt

w = wave.open(sys.argv[1]); rate = w.getframerate()
d = np.frombuffer(w.readframes(w.getnframes()), '<i2').astype(float); w.close()
k = float(sys.argv[2]) if len(sys.argv) > 2 else 2.5
sos = butter(2, 15.0, btype='highpass', fs=rate, output='sos')
for ch, x in (("L", d[0::2]), ("R", d[1::2])):
    y = sosfilt(sos, x - x[0])
    p = np.percentile(np.abs(y), 99.9)
    idx = np.where(np.abs(y) > k * p)[0]
    groups = []
    for i in idx:
        if not groups or i - groups[-1][1] > rate // 20: groups.append([i, i])
        else: groups[-1][1] = i
    print(f"{ch}: p99.9 {p:.0f}, szczyt {np.abs(y).max():.0f}, szpilek {len(groups)}")
    for g0, g1 in groups[:12]:
        seg = y[g0:g1 + 1]
        print(f"   {g0 / rate:7.3f} s – {(g1 - g0) * 1000 / rate:5.1f} ms, maks {np.abs(seg).max():.0f}")
