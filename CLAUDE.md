# Streets of Rage 2 na Amigę 68060 (kod 68000 z Mega Drive, sposób C)

@C:/Workprojects/AmigaGAMES/PORTING_PLAN.md
@C:/Workprojects/AmigaGAMES/AmiAgent/AMIAGENT.md

**Przed pierwszym krokiem przeczytaj w całości `C:\Workprojects\AmigaGAMES\MegaDrive_PORTING.md`**:
- sprzęt Mega Drive, sposób C pod mmu.library, renderer VDP, dźwięk, F10, wydanie;
- rozdział 0 „Szybki start”;
- rozdziały 9–11 (RoboCop, Contra, **Ranger X**).

Potem przeczytaj dziennik poprzedniego portu: `C:\Workprojects\AmigaGAMES\RangerX\docs\PORTING.md`. To najnowszy port z ROM-em USA i 60 Hz, jak tutaj.

To piąty port z Mega Drive (po Urban Strike, RoboCopie, Contrze i Ranger X). **Kopiuj działający kod z Ranger X**
(`RangerX\`). Ma wszystkie poprawki wspólnego kodu:
- z RoboCopa i Contry: rejestr wersji, okno VDP, pauza bez vsync, frameskip, MOVE16, maska `v>>6`, DMA wypełniania, model linii, renderer wzorcowy `md/vdp_ref.c`;
- z Ranger X: kod w RAM-ie z `CacheClearU()`, czekanie na linię wiązki jako 1 VBlank, ciągłe dźwięki;
- zgłoszenia przez WarpReport (`MegaDrive_REPORT.md`);
- okno startowe z **nazwami akcji tej gry** i polem z klawiszem / przyciskiem obok (reguła w `MegaDrive_PORTING.md`), zamykane po „Graj”;
- sterowanie JOY2A / JOY2B / pad CD32.

Zmieniaj tylko to, co zależy od gry.

Ogólne zasady, sprzęt, maszyny testowe, procedury i wydanie są w `PORTING_PLAN.md`. Gdy coś tutaj różni
się od planu, obowiązuje ten plik, a różnicę trzeba zapisać w `docs/PORTING.md` (sekcja „Decyzje”).

### Nazwa wydania (do potwierdzenia przez użytkownika w fazie 0)

- **Gra:** Streets of Rage 2. Pełna nazwa jest za długa na pliki: `StreetsOfRage2_release_en.txt.info` ma 34 znaki,
  a limit to 30 razem z `.info`. **Propozycja: krótka nazwa `SoR2`**:
  - szuflada i ZIP `SoR2`;
  - programy `SoR2` (okno startowe) i `SoR2Native` (gra);
  - teksty `SoR2_release*.txt`.
- **Klucz WARP HUB:** `streetsofrage2`. W katalogu pełna nazwa w `NAME`.
- **Zgłoszenia:** przedrostek wersji `SoR2-<v>`. Dopisać go do `Amiga_GameSerwer/protocol.py`; zmiana serwera
  tylko na słowo użytkownika.
- **Repo:** `cizar-szymon/Amiga_Game_StreetsOfRage2`.
- **Agent:** blokady `lock.py` z nazwą `sor2`.

---

## Cel

- **Streets of Rage 2 (Sega / Ancient, 1992)** z Mega Drive na Amigę z kartą Warp: **68060**, RTG Warpa, kod gry
  68000 wykonywany **natywnie** (sposób C).
- **ROM USA (NTSC, 60 Hz)**: obraz Warpa (HDMI) jest 60 Hz, więc tak jak Ranger X i Contra (D1) VBlank gry bierze
  się z odświeżania ekranu, z vsync. Wzorem dla regionu jest **Ranger X / Contra**.
- **Gra na dwóch graczy naraz** (nowość względem poprzednich portów): drugi pad musi działać. Szczegóły
  w fazie 0, punkt 8.
- **Cel wydajności:** pełne tempo, każda klatka. Bijatyka ma dużo dużych sprite'ów naraz (wielu przeciwników,
  dwóch graczy) – **mierzyć, nie zakładać**.

---

## ROM (odczytany 2.12.2026)

| Pole | Wartość |
|---|---|
| Plik | `private/rom/Streets of Rage 2 (USA).gen` (zwykły BIN; skopiować pod krótką nazwą, np. `private/rom/sor2.md`, oryginał zostawić) |
| Rozmiar | 2 097 152 B (**2 MB**), ROM `$000000–$1FFFFF`, RAM `$FF0000–$FFFFFF`, **bez SRAM** |
| Nagłówek | `SEGA GENESIS`, `(C)SEGA 1992.OCT`, japoński „BARE KNUCKLE 2”, zagraniczny „STREETS OF RAGE 2”, `GM MK-1054 -00` |
| Region | `U` (USA, NTSC) |
| I/O | **`J`: tylko pad 3-przyciskowy** (procedura padów `$19CC` czyta oba porty, `$A10003` i `$A10005`) |
| Suma w nagłówku | `$7447`, zgodna z obliczoną; **gra ją liczy** (niżej) |
| CRC32 | `E01FA526` |
| MD5 | `cb75d5a6919b61efe917bea5762c1cb7` |
| SHA-1 | `8b656eec9692d88bbbb84787142aa732b44ce0be` |

Do zrobienia:
- porównać z DAT-em No-Intro (wymaga logowania – zrobi to użytkownik) i zapisać w `docs/PORTING.md`;
- sprawdzić, czy mapowanie MMU i ładowanie z poprzednich portów przyjmuje **2 MB** ROM-u (Ranger X: 1 MB).

**ROM jest prywatny:**
- trzymać go w `private/rom/` (w `.gitignore`);
- nigdy nie trafia do gita, do `releases/` ani na publiczny GitHub;
- pełna paczka z ROM-em (i nagraniami dźwięków) idzie tylko na prywatny serwer RP4 (WARP HUB z kłódką).

### Pierwsze obserwacje (przegląd bajtów 2.12.2026 – potwierdzić)

**Start**
- Wektory: SSP `$00000000` (stos ustawia kod startowy), PC `$208`.
- Kod startowy pod `$208` jest standardowy Segi (`tst.l $A10008`, `tst.w $A1000C`), **z zapisem TMSS** („SEGA”
  pod `$A14000` przez rejestr adresowy). HAL musi go przyjąć bez skutku.
- Po inicjalizacji wywołania `jsr $15F4`, `jsr $164C`.

**Wyjątki i przerwania**
- **Wszystkie wyjątki → `$200` = `nop; bra *-2`**, czyli pętla bez końca. Błąd portu zawiesi grę bez komunikatu.
  Na PC i na Amidze trzeba łapać wejście na `$200` i wypisywać, skąd przyszło.
- `TRAP #0–#4` → `$206` = samo `RTE`.
- **HBlank (poziom 4) `$498` i EXT (poziom 2) `$496` = samo `RTE`**. Przerwania w trakcie klatki są nieużywane.

**Suma ROM-u pod `$320–$348`**
- Gra sumuje słowa od `$200` do końca z nagłówka i porównuje z `$18E`.
- Gdy suma się nie zgadza, ekran jest czerwony i gra stoi w pętli bez końca (`$34C`).
- **Każda zmiana bajtów ROM-u wymaga wyłączenia sumy** (`beq.w $400` pod `$348` → `bra.w`). Dotyczy też strony-cienia
  `$0–$FFF`, jak w Ranger X.

**VBlank (poziom 6) → `$49A` jest długi** (inaczej niż w Ranger X):
- zapis wszystkich rejestrów;
- **bajt zajętości `$FFFC4B`**: gdy jest ≠ 0 (poprzednia klatka nie skończona), skok do `$794`, czyli tylko dźwięk;
- odczyt padów (`$19AE`, z zatrzymaniem Z80);
- kolejne DMA dla dwóch graczy (`$FFEF00`, `$FFF000`, `$FFF100`…: bity `$1E`), tablica zadań `$11B8`, `$191C`;
- licznik klatek `$FFFC11` (+1);
- na końcu **sterownik dźwięku: `jsr $40000`, `jsr $40004`**.

Bajt `$FC4B`:
- ustawiają go VBlank (`st` pod `$4A6`) i pętla główna;
- zerują go `$1924` i `$1A46`.

**Czekanie na klatkę:** kandydaci to pętle po `$FC4B` albo po liczniku `$FC11` (odczyty pod `$3252`, `$328E`, `$352C`,
`$1F544`). Ustalić na PC (punkt 3).

**Pętla opóźniająca tylko dla PAL:**
- pod `$1928` gra robi `btst #6,$A10001` (bit PAL), a potem `dbra` 1775 razy;
- pod `$7A0` przy PAL co 5. klatkę woła sterownik dźwięku drugi raz (wyrównanie tempa 50→60 Hz).

Na konsoli NTSC (rejestr wersji `$A0`) obie rzeczy są pomijane. Sprawdzić, że HAL zwraca NTSC.

**Licznik HV: 1 odwołanie, `$1A8A`**
- Gra czyta linię wiązki, dodaje `$80` i zapisuje maksimum w `$FFFCDC` (z czasem `$3C` w `$FFFCDE`).
- Wygląda na **miernik obciążenia klatki** (do czego?), nie na efekt w trakcie klatki. Potwierdzić.
- W porcie wystarczy wartość „wiązka w VBlanku”.

**RAM adresowany abs.w** (`$FC4B.w` = `$FFFC4B`, `$EF00.w`), jak w Urban Strike. Potwierdzić skanem (`scan_absw.py`).

**Surowe trafienia** (`rom_scan.py`):

| Rejestr | Trafienia |
|---|---|
| VDP dane | 108 |
| VDP sterowanie | 99 |
| licznik HV | 1 |
| PSG `$C00011` | 3 |
| RAM Z80 | 18 (zakres 151) |
| **YM2612 `$A04000`** | **24 – wszystkie w `$40000–$40D5A`, w sterowniku** |
| rejestr wersji `$A10001` | 33 |
| żądanie magistrali Z80 | 273 |
| reset Z80 | 4 |
| `STOP` | 0 |
| `MOVE #imm,SR` | 2 |
| `RTE` | 5 |
| `TAS` | 110 (surowe) |

**Dźwięk – sterownik Mucom-MD na 68000**
- Pod `$4000F` jest napis „MUSIC DRIVER Mucom-MD Ver0.85 Programmed by T.Maruyama (M.N.M Software)”. Muzyka:
  Yuzo Koshiro; „SOUND DRIVER”: Ancient.
- **Sterownik działa na 68000**:
  - wejścia `$40000` / `$40004` (co VBlank), `$4000C` (inicjalizacja, woła ją `$460`);
  - sterownik sam pisze do YM2612.
- Z80 dostaje program kopiowany z ROM-u `$559C2` (8 KB, `$40DA2`). To prawdopodobnie odtwarzacz próbek
  PCM (perkusja, głosy).
- To inaczej niż w poprzednich portach: tam 68k tylko wysyłał numer do Z80 albo GEMS. Szczegóły w punkcie 9.

---

## Jak pracować – w skrócie

1. **Faza 0** według `MegaDrive_PORTING.md`, rozdziały 7 i 9–11.
   - Narzędzia **skopiować z `RangerX\tools\`**: `rom_header.py` (z `PYTHONIOENCODING=utf-8`), `rom_scan.py`,
     `scan_full.py`, `scan_absw.py`, `find_rom_bytes.py`, `compare_ram.py`, `mame_lua/`.
   - Z `analysis/`: `disasm_start.py`, `find_refs.py`, `find_callers.py`, `scan_cov.py`, `find_state_byte.py`,
     `scan_sp_writes.py`, `scan_060_unimpl.py`, `scan_page0_refs.py`.
   - **Mapę kodu robić z pokrycia wersji PC (`US_PCCOV`)**, nie z Ghidry (headless Ghidra zawiesiła się przy
     RoboCopie).
2. **Faza 2 (PC)**: skopiować `RangerX\md\` i `RangerX\port\pc\` (Musashi + SDL2).
   - `build.ps1` zmienia katalog roboczy, więc wołać go pełną ścieżką.
   - Konsola NTSC: rejestr wersji `$A0`, 60 Hz.
   - Wzorzec obrazu i RAM-u: **MAME** (`tools/mame_lua/`, `compare_ram.py`) i renderer wzorcowy `md/vdp_ref.c`.
   - Opcje PC jak w Ranger X: `US_CHECK_RENDER`, `US_VDPSTATS`, `US_PCCOV`, `US_DUMP_FRAMES`, `US_VDPDUMP` /
     `US_VDPLOAD`, `US_SNDLOG`, `US_AUDIO` / `US_WAV`, `US_SCRIPT_FILE`, `US_SHOT_EVERY`.
   - Na PC jest potrzebny **YM2612 + PSG** (sterownik 68k pisze wprost do YM), jeśli `md.c` z Ranger X go nie ma.
3. **Faza 3 (Amiga)**:
   - Skopiować `RangerX\port\amiga\` (`native/`, `launcher/`, `version.h`) i dopasować punkty zależne od gry
     (tabela niżej).
   - Skrypty `tools/analysis/patch_*.py` z poprzednich portów pokazują, co zmieniano. Nie kopiować ich w ciemno.
   - **Najpierw WinUAE** (łatwiej zresetować po zawieszeniu), potem prawdziwe Amigi.
4. **Faza 4–5**: optymalizacja według pomiarów na prawdziwej Amidze, wydanie jak Ranger X:
   - `tools/make_release.sh` i `make_zip.py` (programy z bitem E), `push_public.sh`;
   - teksty `docs/release/amiga` PL/EN/DE;
   - ikona z kadru (`make_icon.py`), szuflada WARP;
   - WARP HUB i RP4;
   - kopia `WarpReport` w szufladzie gry (`MegaDrive_common/WarpReport/build`).

Każdy krok kończyć sprawdzeniem i wpisem w `docs/PORTING.md`.

Na Amigach:
- blokady `lock.py` z nazwą agenta `sor2`;
- przed startem `titles` / `Status` (nie zatrzymywać programu użytkownika);
- po testach sprzątanie: `Avail FLUSH` przed i po, różnica 0.

Commity lokalne. Push, WARP HUB i RP4 tylko na prośbę użytkownika.

---

## Faza 0 – rzeczy do ustalenia w tej grze

1. **ROM i repo.** Katalog ma na razie tylko `private/rom/`.
   - `.gitignore`: `private/`, `build/`, `__pycache__/`, `/*.md` poza `CLAUDE.md` i `README.md`, `*.gen`.
   - `.gitattributes`: `releases/** -text`.
   - `git init` i pierwszy commit **bez ROM-u**. Przed commitem sprawdzić `git status` i `find_rom_bytes.py --git`.
2. **PC:** ROM w Musashi jako konsola NTSC.
   - Zrzuty co 100 klatek, przejście logo → tytuł → wybór postaci → poziom 1.
   - Suma ROM-u przechodzi bez łatek. Z łatkami trzeba ją wyłączyć (`$348`).
3. **Czekanie na klatkę.** Ustalić:
   - kto ustawia i kto czeka na `$FC4B`;
   - pętle na liczniku `$FC11`;
   - czy gra liczy logikę co klatkę, czy co 2 klatki (Ranger X: `d0 = 1`, 30 kl./s).

   Gra ma długi VBlank z ochroną przed spóźnioną klatką (`$FC4B`), więc logika jest raczej w pętli głównej
   (jak RoboCop / Ranger X). Próbkowanie PC (`[pcsample]`) na Amidze potwierdzi miejsca.

   Łatka: `jsr` do HAL (sen do VBlanku) w miejscach czekania. Bez niej gra zjada 100 % CPU.
4. **Licznik HV (`$1A8A`)** – potwierdzić, że to tylko miernik obciążenia. Ustalić też, czy gra **zmienia
   przewijanie, paletę albo rejestry VDP w trakcie klatki** (HBlank jest pusty, więc tylko przez DMA w VBlanku
   – sprawdzić `US_VDPSTATS`).
5. **Tryby VDP** (`US_VDPSTATS=1` w długim przebiegu, wszystkie etapy, przerywniki, wybór postaci, mapa):
   - H40/H32, V28/V30;
   - przewijanie co linię / 8 linii / 2 kolumny;
   - **okno (plan W, pasek życia u góry?)**;
   - **cień / podświetlenie** (bijatyki Segi go używają);
   - rozmiar planów, **liczba sprite'ów na linię** (limit 20 i przepełnienie – gra może na nim polegać, migotanie).

   Czego brakuje w `md/vdp_render.c`, dopisać z kontrolą `US_CHECK_RENDER` (0 różnic) i z MAME.
6. **DMA:** gra przesyła dane obu graczy w VBlanku (bloki `$FFEF00` / `$FFF000` / `$FFF100`, bit 5 / bit 6 pod `+$1E`,
   VSRAM `$7F00…`). Sprawdzić, czy DMA z ROM-u / RAM-u model obsługuje szybko (koszt na Amidze).
7. **Skan wykonanego kodu:**
   - zapisy stałej do A7 (`scan_sp_writes.py`);
   - instrukcje uprzywilejowane (`MOVE #imm,SR`, `MOVE USP` – jest w starcie, `RTE`), `TAS`, `MOVEP`;
   - **kod wykonywany z RAM-u** (Ranger X go miał – `CacheClearU()`);
   - pętle opóźniające (PAL `$1932`);
   - instrukcje, których 060 nie ma (`scan_060_unimpl.py`).
8. **Dwóch graczy i pady:** procedura `$19CC` czyta oba porty (3 przyciski: A – specjalny, B – cios, C – skok,
   Start). Ustalić:
   - jak gracz 2 wchodzi do gry (Start na padzie 2);
   - tryb Duel;
   - menu opcji gry (zmiana przycisków).

   **Pytanie do użytkownika:** jak sterują dwie osoby na Amidze? Do wyboru:
   - port 1 + port 2 (mysz ↔ drugi joystick);
   - joystick + klawiatura;
   - dwa pady CD32;
   - co z JOY2A / JOY2B z okna startowego.

   Okno startowe musi pokazać akcje tej gry (Cios, Skok, Specjalny, Start / Pauza) z klawiszem / przyciskiem
   obok, **dla gracza 1 i gracza 2**. Kod okna i `read_pad` z Ranger X mają tylko jednego gracza – to nowa
   praca.
9. **Dźwięk – sterownik Mucom-MD na 68000** (największa różnica względem poprzednich portów):
   - Znaleźć wejście „graj numer N” (kolejka komend w RAM-ie albo stałe miejsce; kto je woła) i tablicę utworów
     i efektów (numery muzyki a efekty).
   - Ustalić, co robi Z80 (`$559C2`, 8 KB): próbki PCM z ROM-u przez bank `$6000`? Kanał 6 YM jako DAC? Jak 68k
     mu zleca próbkę?
   - **Dwie drogi (decyzja użytkownika):**
     - **A. Nagrania + Paula**, jak w poprzednich portach. Muzyka i efekty nagrane na PC (`US_WAV`), wywołanie
       sterownika (`jsr $40000/$40004`) zastąpione odczytem komend i graniem nagrań. Tanio dla CPU, sprawdzone.
       Trudność: sterownik na 68k sam przetwarza komendy i trzeba je przechwycić przed nim.
     - **B. Wierny**: sterownik działa natywnie na 68060, a zapisy do YM2612 / PSG / Z80 idą do emulacji układów
       na Amidze. Wierny dźwięk, ale emulacja YM2612 kosztuje dużo CPU. Zmierzyć, zanim się wybierze.
   - Wzory konwersji: `snd_convert_rx.py` / `snd_convert_ct.py` (muzyka mono, gdy L−R ≈ 0, pętle, `--music-ids`),
     ciągłe dźwięki i ich wyłączanie (`snd_loop_stops.py`, Ranger X 0.03).
10. **Rozpoznanie „trwa rozgrywka”** (dla Esc, F10, nakładek):
    - zmienne RAM (`find_state_byte.py`) albo miejsce czekania na klatkę (Ranger X);
    - zrzuty w grze i poza nią;
    - sprawdzić na **wszystkich** etapach i w trybie Duel.
11. **Decyzje użytkownika** (zapisać w `docs/PORTING.md`):
    - nazwa wydania (`SoR2`?), ROM USA na ekranie 60 Hz;
    - dźwięk: A (nagrania + Paula) czy B (wierny, emulacja YM);
    - sterowanie dla dwóch graczy (punkt 8), menu przycisków gry;
    - licencja (poprzednie porty: GPL 2);
    - czy nagrania dźwięków są w paczce publicznej (poprzednie porty: nie).

**Decyzje użytkownika (2.12.2026):**
- **dźwięk: droga A** (nagrania + Paula);
- **sterowanie dla dwóch graczy: dwa joysticki** (port 1 + port 2), **oraz opcja joystick + klawiatura**;
- nazwa `SoR2` jeszcze niepotwierdzona.

**Wyjście z fazy 0:** decyzje zaakceptowane, lista kroków w `docs/PORTING.md`.

---

## Punkty zależne od gry w `port/amiga/native` (do znalezienia na nowo)

| Co | Ranger X (wzór) | Streets of Rage 2 |
|---|---|---|
| wektor resetu | `$20A` | `$208` |
| stos startowy | `$FFFE00` | SSP `0`, stos z kodu startowego – ustalić |
| obsługa wyjątków gry | `$200` pętla | `$200` pętla – łapać wejście |
| suma kontrolna ROM-u | `$354` 2 × `nop` | `$348` `beq.w` → `bra.w` (punkt 2) |
| czekanie na klatkę | `$B538`, `$60508` | punkt 3 (`$FC4B`, `$FC11`) |
| czekanie na linię wiązki | 5 miejsc → 1 VBlank | brak; `$1A8A` miernik obciążenia |
| kod w RAM-ie | `$FF7800` | sprawdzić |
| migawka obrazu | przy wejściu do czekania | ustalić |
| rozpoznanie „trwa rozgrywka” | adres powrotu czekania | punkt 10 |
| zapisy RAM gry w `main_native.c` | – | **usunąć wszystkie z Ranger X** (`grep 0x00FF`, `gram_base[`) |
| dźwięk | skrzynka Z80 `$1FFF` | sterownik 68k `$40000/$40004/$4000C`, Z80 `$559C2` (punkt 9) |
| pady | gracz 1 | **gracz 1 i 2** (punkt 8) |
| rozmiar ROM-u | 1 MB | **2 MB** – sprawdzić mapowanie |
| teksty (okno, F10, Esc, `$VER`, nazwy plików, WarpReport `GAME=` / `VERSION=`) | `RangerX`, `RangerXNative` | `SoR2`, `SoR2Native` |
| przełączniki testowe | `ENV:RangerXAutoPlay` | `ENV:SoR2AutoPlay` |
| WinUAE | `C:\amiga-dev\winuae\RangerX_*_net.uae` | skopiować (`tools/make_uae.py`) i zmienić wolumeny |

---

## Pułapki z poprzednich portów (nie powtarzać)

- **Zrzuty ekranu.** `shot` AmiAgenta na ekranie gry (8 bit) pokazuje błędną zawartość. Obraz oceniać przez
  `clutshot` (`Diablo\tools\amiga\bin\clutshot`). Przy vsync (potrójny bufor) robić zrzut klatki w chwili
  wysłania (`DUMPEVERY`).
- **Start i pauza.** Gra może przyjmować Start tylko bez innych przycisków, a Start w grze to pauza. Do pomiarów
  używać `AUTOSTART` + `AUTOPAD` bez Startów.
- **Amiga i system:**
  - nie wychodzić `longjmp` z wyjątku zadania Exec (zawiesza Amigę);
  - pauza nie może wstrzymywać sygnału VBlank;
  - kolory 17–19 przenosić na pióra 64–66, nakładki rysować w stałych piórach 67/68.
- **Kod w RAM-ie** (Ranger X): po złożeniu kodu przez grę trzeba `CacheClearU()`, inaczej 68060 wykona stare
  bajty.
- **Łatki ROM-u.** Każda zmiana bajtów ROM-u wymaga wyłączenia sumy kontrolnej (tu gra ją liczy, `$348`).
- **Edycja kodu.** Zmiany kodu C robić przez Edit albo skrypty `.py` zapisane do pliku (heredoc psuje `\n`).
  Koniec fragmentu szukać od jego początku (`s.index(end, start)`).
- **Testy skryptem.** Testową grę uruchamiać skryptem **w jednej kopii naraz**. Po teście zamknąć grę i usunąć
  przełączniki `ENV:` (`UnSetEnv`).
- **Muzyka a efekty.** Listę numerów muzyki brać z tablicy w ROM-ie, nie z nagrań.
- **Ciągłe dźwięki** (Ranger X 0.03): sprawdzić, które komendy je wyłączają, jak na konsoli.
- **RP4.** `make_private.sh` bierze najnowszy pełny ZIP **każdej** gry. Pełny ZIP w `private/` budować tylko na
  prośbę i mówić o nim koordynatorowi.
- **Opis WarpHub-private.** Nowy prywatny opis wysłać przez `private_games.py push` **przed** `make_private.sh`
  (robi to koordynator).

---

## Układ katalogów (jak Ranger X)

```
Streets of Rage 2\
  CLAUDE.md, README.md, COPYING, .gitignore, .gitattributes (releases/** -text)
  docs/PORTING.md, docs/release/amiga/    stan, decyzje, pomiary; teksty dla graczy PL/EN/DE
  md/                                     kopia z Ranger X (warstwa Mega Drive) + YM2612/PSG, jeśli trzeba
  game/                                   wiedza o kodzie gry (bez bajtów ROM): adresy, łatki (sor2_game.h)
  port/pc/, port/amiga/native/, port/amiga/launcher/, port/amiga/version.h
  tools/                                  narzędzia z Ranger X
  private/                                rom/, analysis/, sounds/, pełne ZIP-y – nigdy w gicie
  releases/amiga/                         wydanie (faza 5)
```

Nazwa katalogu ma spacje. W skryptach `sh` brać ścieżki w cudzysłowy. Ścieżki pod Amigę (wolumin WinUAE) dawać
bez spacji.

---

## Ryzyka (mierzyć, nie zgadywać)

- **Sterownik dźwięku na 68000 (Mucom-MD)** z PCM na Z80 – największa niewiadoma. Droga A wymaga przechwycenia
  komend, droga B emulacji YM2612.
- **Dwóch graczy naraz:** drugi pad, okno startowe dla dwóch, nowe sterowanie.
- **Dużo sprite'ów:** limit sprite'ów na linię, cień / podświetlenie, koszt renderu – droższe niż w Ranger X.
- **2 MB ROM-u:** mapowanie, czas wczytania, pamięć.
- **Wyjątki gry** kończą się w pętli bez końca, więc błędy portu nie dają komunikatu (łapać `$200`).
- **Prawo:** żadnych bajtów ROM-u w repo publicznym ani w wydaniu. Pilnują tego `tools/find_rom_bytes.py --git`,
  `make_release.sh` (sprawdza paczkę) i `push_public.sh` z `public_exclude.txt`.
