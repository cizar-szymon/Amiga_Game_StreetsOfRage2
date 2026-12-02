"""Zestawienie zrzutów DUMPEVERY z Amigi (RAM:ctdump_NN.bin): ostatnia wysłana klatka
(indeksy + CRAM) jako arkusz PNG. Użycie: python dump_sheet.py KATALOG WYJSCIE.png"""
import sys, os
from PIL import Image, ImageDraw
d, out = sys.argv[1], sys.argv[2]
fs = sorted(f for f in os.listdir(d) if f.endswith('.bin'))
lut = [0, 52, 87, 116, 144, 172, 206, 255]
cols = 6; rows = (len(fs) + cols - 1) // cols
sheet = Image.new('RGB', (cols * 320, rows * 236)); dr = ImageDraw.Draw(sheet)
for n, f in enumerate(fs):
    b = open(os.path.join(d, f), 'rb').read()
    cram = b[24 + 0x50:24 + 0x50 + 0x80]; o = 24 + 0x50 + 0x80 + 0x10000
    idx = b[o:o + 71680]; ram = b[o + 71680:o + 71680 + 0x10000]
    tick = int.from_bytes(b[-4:], 'big')
    def col(i):
        if 64 <= i < 67: i = i - 64 + 17
        i &= 63; w = (cram[i * 2] << 8) | cram[i * 2 + 1]
        return (lut[(w >> 1) & 7], lut[(w >> 5) & 7], lut[(w >> 9) & 7])
    im = Image.new('RGB', (320, 224)); im.putdata([col(v) for v in idx])
    x, y = (n % cols) * 320, (n // cols) * 236
    sheet.paste(im, (x, y + 12))
    dr.text((x + 2, y), f'{f} t={tick} A09E={ram[0xA09E]} A1EA={ram[0xA1EA]} R1={b[1]:02X}', fill='yellow')
sheet.save(out); print(len(fs), '->', out)
