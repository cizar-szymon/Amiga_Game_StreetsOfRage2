"""Zrób plik .uae dla WinUAE (Streets of Rage 2) na podstawie konfiguracji Ranger X.
Woluminy: SOR2: = port/amiga/native/build (gra), SOR2ROM: = private/rom (ROM, tylko odczyt)."""
from pathlib import Path

src = Path(r"C:/amiga-dev/winuae/RangerX_A1200_OS32_net.uae")
dst = Path(r"C:/amiga-dev/winuae/SoR2_A1200_OS32_net.uae")
root = r"C:\Workprojects\AmigaGAMES\Streets of Rage 2"

out = []
for line in src.read_text(encoding="utf-8", errors="replace").splitlines(keepends=True):
    if line.startswith("config_description="):
        line = "config_description=Streets of Rage 2 - A1200 68060 OS3.2 RTG + AmiAgent\n"
    elif line.startswith("filesystem2=rw,RANGER:"):
        line = "filesystem2=rw,SOR2:SoR2:" + root + r"\port\amiga\native\build,-128" + "\n"
    elif line.startswith("filesystem2=ro,RXROM:"):
        line = "filesystem2=ro,SOR2ROM:SoR2ROM:" + root + r"\private\rom,-128" + "\n"
    out.append(line)
dst.write_text("".join(out), encoding="utf-8")
print("Napisano", dst)
for l in out:
    if "filesystem2" in l or "uaehf" in l or "config_description" in l:
        print(" ", l.rstrip())
