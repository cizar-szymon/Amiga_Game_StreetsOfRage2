"""Zestawia zrzuty BMP z wersji PC (build/shots) w jeden PNG do obejrzenia.
Użycie: python contact_sheet.py KATALOG WYJSCIE.png [kolumny] [pierwszy] [ostatni]"""
import sys, os
from PIL import Image, ImageDraw
d, out = sys.argv[1], sys.argv[2]
cols = int(sys.argv[3]) if len(sys.argv) > 3 else 5
files = sorted(f for f in os.listdir(d) if f.endswith('.bmp'))
if len(sys.argv) > 5:
    lo, hi = int(sys.argv[4]), int(sys.argv[5])
    files = [f for f in files if lo <= int(f[1:-4]) <= hi]
w, h = 320, 224
rows = (len(files) + cols - 1) // cols
sheet = Image.new('RGB', (cols * w, rows * (h + 12)), 'black')
dr = ImageDraw.Draw(sheet)
for i, f in enumerate(files):
    im = Image.open(os.path.join(d, f)).convert('RGB')
    x, y = (i % cols) * w, (i // cols) * (h + 12)
    sheet.paste(im, (x, y + 12))
    dr.text((x + 2, y), f, fill='yellow')
sheet.save(out)
print(len(files), 'klatek ->', out)
