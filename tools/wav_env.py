"""Obwiednia WAV: szczyt i RMS co krok (domyślnie 0,5 s) – do sprawdzania nagrań.
python tools/wav_env.py PLIK.wav [krok_s]"""
import sys, wave, struct, math

path = sys.argv[1]
step = float(sys.argv[2]) if len(sys.argv) > 2 else 0.5
w = wave.open(path, "rb")
ch, sw, rate, n = w.getnchannels(), w.getsampwidth(), w.getframerate(), w.getnframes()
data = w.readframes(n)
fmt = "<%dh" % (len(data) // 2)
smp = struct.unpack(fmt, data)
per = int(rate * step) * ch
print(f"{path}: {ch} kan., {rate} Hz, {n / rate:.2f} s")
line = []
for i in range(0, len(smp), per):
    blk = smp[i:i + per]
    if not blk: break
    pk = max(abs(v) for v in blk)
    rms = math.sqrt(sum(v * v for v in blk) / len(blk))
    line.append(f"{i // ch / rate:5.1f}s pk {pk:5d} rms {rms:7.1f}")
print("\n".join(line))
