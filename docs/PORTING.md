# Streets of Rage 2 (SoR2) – port na Amigę 68060 (sposób C)

Dziennik portu: stan, decyzje, ustalenia z ROM-u, pomiary. Ogólny plan: `AmigaGAMES\PORTING_PLAN.md`,
wiedza o Mega Drive: `AmigaGAMES\MegaDrive_PORTING.md`, zasady projektu: `CLAUDE.md`.
Kod skopiowany z Ranger X (`md/`, `port/pc/`, `port/amiga/`, `tools/`, `game/`; stan `bc5ca7c`, 0.03, 2.12.2026).
`port/amiga/` i `game/rx_game.h` są jeszcze w stanie Ranger X (do dopasowania).

## Stan prac

| Krok | Stan |
|---|---|
| 0.1 ROM w `private/rom/sor2.md`, repo (`git init`, ROM poza gitem) | ✅ 2.12.2026 |
| 0.2 Wersja PC: ROM USA w Musashi jako konsola NTSC | ✅ 2.12.2026: logo SEGA → intro → tytuł → menu → wybór postaci → STAGE 1 → walka; 2 graczy |
| 0.3 Czekanie na klatkę | ✅ 2.12.2026: jedna procedura `$1A18` (pętla `$1A4E`), wariant `$1A5E` (niżej) |
| 0.4 Licznik HV `$1A8A` | ✅ martwy kod (miernik obciążenia, bez odwołań), 0 odczytów HV w przebiegu |
| 0.5 Tryby VDP (`US_VDPSTATS`) | ✅ wszystkie 8 etapów + Duel: H40, okno HUD, bez cienia; etap 6 przewijanie co linię, 7 co 8 linii; `US_CHECK_RENDER` 0 różnic (niżej) |
| 0.6 DMA w VBlanku | ✅ model PC poprawny (0 różnic obrazu, 46 wypełnień DMA na przebieg); koszt na Amidze – pomiar w fazie 3 |
| 0.7 Skan wykonanego kodu (A7, uprzywilejowane, `TAS`, `MOVEP`, kod w RAM-ie, 060) | ✅ 10 790 instrukcji (8 etapów, menu, intro): bez zapisów A7, `MOVEP`, `TAS`, `STOP`, `RESET`, `CHK`, `TRAP`, kodu w RAM-ie, dostępów poza mapą |
| 0.8 Dwóch graczy, pady | ✅ PC: Start na padzie 2 w grze dołącza gracza 2; Duel: wybór postaci i etapu (walka Duel – w fazie 3) |
| 0.9 Dźwięk Mucom-MD: komendy, tablice muzyki i efektów | ✅ API `$40008`, klasy komend, listy z testu dźwięku i tablicy `$429CE`, Z80 = próbki głosu (niżej) |
| 0.10 Rozpoznanie „trwa rozgrywka” | ✅ powrót z czekania `$7666` (gra, także 2 graczy), `$7838` (pauza) – potwierdzić na Amidze |
| 3.1 Wersja natywna Amigi: łatki (suma `$348`, czekanie `$1A4E`/`$1A6C`, sterownik dźwięku), stos z wektora 0, 2 MB ROM-u – WinUAE: intro → menu → wybór postaci → runda 1, bez dźwięku | ✅ |
| 3.2 Dźwięk: nagrania (muzyka 26, efekty 55, głosy 53) + Paula, thunk `$40192`; Amiga 2: 278 komend, 0 braków, 0 przerw Pauli – czeka na ocenę użytkownika | ⏳ |
| 3.3 Dwóch graczy: pad 2 dla gry, urządzenie i port każdego gracza, okno startowe z akcjami SoR2 dla obu – PC i Amiga 2 (gracz 2 dołącza w rundzie 1) | ✅ |
| 3.4 Testy na Amidze 1: start z Shella i z ikony, Ctrl-C / Esc, 3 rundy – pamięć 0 B różnicy; pomiar = Amiga 2 | ✅ |
| 4.1 Renderer: zachowane plany, plany wysokie z bitem 7, pomijanie aktualizacji planów – Amiga 2: render 8,83 → 4,63 ms | ✅ |
| 5.1 Wydanie 0.01 lokalnie: `releases/amiga/SoR2-0.01.zip` + szuflada, `private/SoR2-0.01-full.zip`, teksty PL/EN/DE, ikona z logo, README; test paczki na Amidze 1 | ✅ |
| 5.2 GitHub: repo `cizar-szymon/Amiga_Game_StreetsOfRage2` (założone przez użytkownika), `push_public.sh` → `main` 910d30a, 277 plików, pliki wydania na `raw.githubusercontent.com` = ZIP | ✅ 2.12.2026 |
| 5.3 Serwer zgłoszeń: przedrostek `SoR2-` → `streetsofrage2` (koordynator, na słowo użytkownika); test z Amigi 1 `WarpReport … SEND` z plikami F10 → `REPORTED 46` (zgłoszenie testowe) | ✅ 2.12.2026 |
| 5.4 WARP HUB: `catalog/games/streetsofrage2.txt` + kafelek (Amiga_WarpHub da72c29, ORDER 79, `LOCAL "Streets of Rage 2"`); RP4: `SoR2-0.01-full.zip` (157 plików), prywatny opis – koordynator, na słowo użytkownika. Kolejne pełne ZIP-y zgłaszać koordynatorowi (on wysyła na RP4) | ✅ 2.12.2026 |

## ROM

| Pole | Wartość |
|---|---|
| Plik | `private/rom/sor2.md` (kopia `Streets of Rage 2 (USA).gen`) |
| Nagłówek | `SEGA GENESIS`, `(C)SEGA 1992.OCT`, `BARE KNUCKLE 2` / `STREETS OF RAGE 2`, `GM MK-1054 -00`, region `U`, I/O `J`, bez SRAM |
| Rozmiar | 2 MB |
| Suma w nagłówku | `$7447` = obliczona |
| CRC32 / SHA-1 | `E01FA526` / `8b656eec9692d88bbbb84787142aa732b44ce0be` |
| No-Intro | ⏳ porównanie z DAT-em (użytkownik) |

Wektory (`rom_header.py`): SSP `0`, PC `$208`, wyjątki `$200`, TRAP `$206`, EXT `$496`, HBlank `$498`, VBlank `$49A`.

`rom_scan.py` (surowe trafienia): VDP dane 108, sterowanie 99, HV 1, PSG 3, RAM Z80 18 (zakres 151),
YM2612 24, wersja 33, BUSREQ 273, reset Z80 4, TMSS abs.l 0, `MOVE #imm,SR` 2, `STOP` 0, `RTE` 5, `TAS` 110,
wzorzec `MOVEP` 2708 (surowy, głównie dane – rozstrzygnie pokrycie z PC).

## Ustalenia z ROM-u (PC, 2.12.2026)

Narzędzia PC dodane w tym porcie: `US_PCHIST=f0-f1` (najczęstsze PC, próbka co linię), `US_CALLERS=0x40008`
(log komend dźwięku `[sndapi]`), w `US_CALLERS` starszy bajt adresu = `d1`, pad 2 w skrypcie (`2up` … `2start`,
`md_pad2_set` w `md/`). Skrypty wejść: `tools/sor2_script_1p.py` (1 gracz) i `tools/sor2_script_2p.py` (2 graczy), uruchamiane w `port/pc`.

### Start i stos
- Standardowy kod Segi `$208`: TMSS (`SEGA` pod `$A14000`, jedyny nieobsłużony zapis), `move a6,usp` (USP = 0),
  `move #$2700,sr`, skok `$302`. **SP zostaje z wektora = 0** (stos od `$FFFFFE..` po zawinięciu), żadnych zapisów stałej do A7.
- Suma ROM-u `$320–$348` przechodzi bez łatek (PC). Klatka 100: gra jeszcze liczy sumę (`$33A`).

### Czekanie na klatkę
- **`$1A18`** (d1 = liczba klatek − 1, `dbra`): `jsr $20BDC`, lista sprite'ów `$EC80`, `$FC10 = 3`, `sf $FC4B`,
  obniżenie IPL, **pętla `$1A4E: tst.b $FC10 / bne`**.
- VBlank `$49A`: gdy `$FC4B ≠ 0` – tylko dźwięk (`$794`); inaczej `st $FC4B`, pady (`$19AE`), DMA graczy, kasuje
  bit 1 `$FC10` (`$52E`) i warunkowo bit 0 (`$6B4`), `addq #1,$FC11`, sterownik dźwięku `jsr $40000 / $40004`.
  Pełna praca VBlanku jest więc tylko raz po każdym wejściu gry do czekania (ochrona przed spóźnioną klatką).
- `US_PCHIST`: pętla `$1A4E–$1A52` to 80% czasu 68000 w intrze, 75% w menu, **51% w rozgrywce** (1 gracz, poziom 1).
  Innych pętli czekania nie ma.
- Wariant **`$1A5E`** (`$FC10 = 2`, pętla `$1A6C`): woła `$E6A2`, `$E816`, `$1F384`; w przebiegu do poziomu 1 nieużyty.
- Wołający `$1A18` (`US_CALLERS=0x1A18`): rozgrywka **`$7666`, d1 = 0 → logika co klatkę (60 kl./s)**, pauza `$7838`,
  intro `$22F4C`, tytuł `$5A56`, menu `$6778`, wybór postaci `$6890`/`$6C12`/`$69D2`, ekran STAGE `$A51A`/`$A562`.

### Obraz
- R12 `$81` (H40), R11 `$00` (przewijanie poziome i pionowe całych planów), R16 `$01` (64×32), bez cienia /
  podświetlenia, 0 odczytów licznika HV, HBlank pusty.
- **Okno: R18 = `$05`** od wyboru postaci (`$7C3A`) – 5 pasów po 8 linii u góry (HUD z paskami życia).
- R1 zmieniany w 5 klatkach w trakcie (start), CRAM w trakcie 1 klatki (`1606`).
- `US_CHECK_RENDER=1`: **0 różnych pikseli** – poziom 1 (4000 klatek, 286 M pikseli), **wszystkie etapy 1–8**
  (`tools/sor2_script_round.py r`: OPTIONS → ROUND r, ok. 5100 klatek każdy, 2000 klatek gry), Duel (4400 klatek).
- Etap 6: R11 = `$03` (przewijanie poziome co linię), etap 7: R11 = `$02` (co 8 linii) – szybki renderer linia po
  linii z Contry / Ranger X. Pozostałe etapy: całe plany. Nigdzie cienia, HV.
- **Poprawka 2.12.2026 (pełne przejście gry): przewijanie pionowe co 2 kolumny JEST używane** – R11 = `$07`
  (VS co 2 kolumny + HS co linię) w etapie 3 (wesołe miasteczko) na **huśtającym się statku pirackim** i w **Duelu na
  etapie 3** (cała walka). Wcześniejsze przebiegi (2000 klatek od startu etapu) tam nie dochodziły. Szybki renderer
  (`frame_lines_impl`) wysyła takie klatki drogą wzorcową (`lines_slow` → `md_render_frame_ref`) – obraz dobry, ale
  wolno (jak Contra 0.04 przy pierwszym bossie). Obsługa kolumn w szybkiej drodze: przenieść z Contry.
- Narzędzia (PC, diagnostyka): `US_VDPSTATS=1` wypisuje teraz `[slowpath]` – odcinki klatek, które na Amidze poszłyby
  drogą wzorcową, z powodem (`md_lines_slow_reason()` w `vdp_lines.inc`: 1 struktura w klatce, 2 H32, 4 VS co 2 kol.,
  8 cień, 16 obraz wył., 32 okno w kolumnach). `US_SOR2_GOD=1` (gracze nieśmiertelni, przeciwnik trafiony ma 1 pkt
  życia; obiekty po `$100` od `$FFEF00`, zdrowie `+$80`, życia `+$83`, x `+$02`, y `+$06`), `US_SOR2_BOT=klatka[,2]`
  (bot pada 1 / obu padów: idzie do najbliższego przeciwnika i bije). Skrypt menu: `sor2_script_round.py 1 plik 0`,
  bot od klatki 3074.
- Wyniki (`US_NTSC=1`): **1 gracz, cała gra** (etapy 1–8, wszyscy bossowie, napisy końcowe, 200 000 klatek): drogą
  wzorcową 2198 klatek – 1774 VS co 2 kol. (statek, kl. 51416–53189), 421 obraz wyłączony (przejścia), 25 struktura
  (pojedyncze klatki przejść), 1 H32 (start). **2 graczy, cała gra**: 2444 klatki VS co 2 kol. (statek, 60595–63038),
  reszta jak wyżej. **Duel na etapach 1–8** (po 9000 klatek): tylko etap 3 – 4472 klatki VS co 2 kol. (cała walka);
  etapy 5, 6 R11 `$03`, etap 7 `$02` (szybko). Cienia, H32 w grze, okna w kolumnach – nigdzie.
- **Kolumny szybką drogą (3.12.2026, po Contrze 0.05).** Który plan: na statku różnią się kolumny **planu A**
  (B nigdy); w Duelu na etapie 3 R11 = `$07`, ale kolumny są **równe** (statek się nie huśta). Z Contry przeniesione:
  znaczniki „kolumny różne” w `md_line_capture` (`pad[0]`, bit 0 A, bit 1 B) i zasada „kolumny równe = zwykła droga”.
  Kolumny planu A (w Contrze ich nie ma) dopisane w tym samym duchu: pamięć podręczna A dostaje wirtualne linie
  (linia × różne wiersze kolumn, jak plan B w Contrze; `cells_update` bez pominięcia `cuskip` przy liczbie linii > 224),
  linia składana odcinkami komórek z wierszem swojej kolumny (`line_ba_fused_cols`, `line_a_cached_cols`,
  `line_plane_cols`; wskaźniki wierszy 20 kolumn liczone raz na linię), bez zachowanych planów (`pkeep`) w takich
  klatkach. Kolumny planu B dalej drogą wzorcową (SoR2 ich nie używa). `NOVCOL` / PC `US_NOVCOL` = stara droga.
- Sprawdzenie PC (`US_CHECK_LINES=1`, szybka droga linia po linii kontra `md_render_frame_ref`): **0 różnych pikseli**
  (bez sprite'ów i ze sprite'ami) – 1 gracz 54 000 klatek (etapy 1–3 ze statkiem: 1105 klatek z różnymi kolumnami A,
  669 z równymi), 2 graczy 64 000 klatek (433 / 2011), Duel etap 3 9000 klatek (4468 z równymi). Licznik `[vcol]`
  (PC liczy każdą klatkę dwa razy – przebieg bez i ze sprite'ami).
- **Amiga 1** (A1200 + Warp 1260, 68060), `SoR2Native <rom> renderbench <zrzuty> 20 N`, zrzuty z PC `US_CTDUMP`
  (format `DUMPEVERY`, 20 klatek); „przed” = zainstalowane wydanie 0.01:

| Scena | 0.01 (wzorzec) | po zmianie | CHECK |
|---|---:|---:|---|
| statek, kolumny A różne (1 gracz, kl. 52 600–52 619) | **147,1 ms** | 19,2 ms; wskaźniki wierszy kolumn raz na linię: **18,3 ms** | 0 px |
| Duel etap 3, kolumny równe (kl. 4000–4019) | **143,3 ms** | **8,7 ms** | 0 px |
| dla porównania: etap 3 przed statkiem (kl. 51 000–51 019) | | 8,7 ms | |

  Statek, rozbicie 18,3 ms: B + A nisko 8,2 ms (plan A przesuwa się co klatkę – zachowane plany nie pomagają),
  plany wysoko 5,0, aktualizacja A 1,7, sprite'y 1,9. Nadal ponad 16,7 ms klatki 60 Hz, więc na statku część klatek
  obrazu będzie pomijana (logika w pełnym tempie), ale to ok. 8 razy mniej pracy niż w 0.01. Gry na Amidze
  (przebieg AUTOPAD do statku) nie mierzyłem.

### Dźwięk – API Mucom-MD
- Wejścia: `$40000` / `$40004` (co VBlank, FM + PSG; stan sterownika w RAM-ie `$FFA000+`), **`$40008` – komenda
  (`d0.w`)**, `$4000C` – inicjalizacja.
- `$40008` (`$40192`): `d0 = 0` – osobna droga; starszy bajt 0: młodszy 1–6 komendy sterujące, `≥ $E0` – inne,
  reszta – dźwięk; starszy bajt `$01–$07` – osobne funkcje (`$40488`, `$409AC`, `$405FA`…).
- Przebieg 4000 klatek (`US_CALLERS=0x40008`): 33 komendy, np. `$0000` (start, `$597C`), `$010A` (intro), `$0001`
  (tytuł/menu), `$0438` (menu), `$0118`, `$0100`, `$0002` (pauza), **`$0420` przy każdym ciosie** (`$B518`),
  `$0203` / `$020A` / `$020B` w walce. Znaczenie klas `$01xx–$07xx` i rola Z80 (`$559C2`) – do ustalenia.
- **Klasy komend** (`$40192`, starszy bajt d0):
  - `$00`: sterowanie – `0` zatrzymanie wszystkiego (`bset #0,$C(a5)`), `1` / `3` wyciszanie (prędkość w `$8/$9`,
    bity `$C`), `4` przywrócenie, `5` bit 4 `$C`, `2` pauza (bity kanałów), **`6` zwraca w d0 maskę grających kanałów**,
    `$E0–$E8` wyciszenie / włączenie kanału (d1). Gra w przebiegach woła tylko `0`, `1`, `2`.
  - `$01`: **muzyka** (`$40488`: stop wszystkiego, YM, utwór N z tablicy `$429CE`).
  - `$02`: **próbka PCM (głos)** – `$409AC`: numer + `$8A` do skrzynki Z80 `$A01FFF`. **Z80 (`$559C2`) gra tylko próbki.**
  - `$03`, `$04`, `$06`, `$07`: **efekty** z tej samej tablicy `$429CE` (klasa = grupa kanałów); `$05` wyłączona.
  - Wynik: d0 = 0 (przyjęte) albo `$FF`.
- **Tablica `$429CE`**: 83 wpisy – muzyka `$00–$1B`, efekty `$20–$56`.
- **Test dźwięku** (OPTIONS z A+B na padzie 2: LEVEL, PLAYERS, BGM, SE, VOICE, ROUND; A gra, Start wychodzi):
  BGM 0–25 → `$0100–$011B` bez `$010C`, `$0110` (`$FA64`); SE 0–49 → `$0420–$044B`, `$0450–$0454`, `$0456` (`$FAEC`);
  VOICE 0–52 → `$0200–$0234` (`$FB78`).
- Przebiegi 8 etapów (`[sndapi]`): `$00`: 0 1; muzyka `$00 $06 $07 $0A $0D $0F $11 $18 $1A`; głos `$00–$03 $0A $0B $14 $16
  $1B $31`; efekty klasy 4 `$20–$22 $29 $2E $2F $34 $37 $38 $3B $40 $41 $53`, **klasy 7 `$4C $4D`** (poza testem dźwięku).
- **Gra nie czyta stanu sterownika** (`US_RWATCH=FFA000-FFA9FF`: odczyty spoza sterownika tylko `$FFA900+` = bufor gry,
  rozpakowywanie `$3130`, kopia do VDP `$716`).
- Na Amidze (D3): `$40000` / `$40004` / `$4000C` → `rts`, `$40008` → thunk do HAL (jak `$1135A` w Urban Strike);
  komenda `6` → maska z miksera. Nagrania: muzyka `$00–$1B`, efekty `$20–$56`, głos `$00–$34` (każde w osobnym procesie).

## Faza 3 – wersja natywna Amigi

### 3.1 Pierwszy start (2.12.2026, WinUAE, `SoR2_A1200_OS32_net.uae`)

- Kod z Ranger X 0.03, nazwy `rx_` → `sor2_`, `RangerX` → `SoR2`; adresy gry w `game/sor2_game.h`.
- Łatki przy starcie (każda po sprawdzeniu bajtów):
  - `$348` `beq.w $400` → `bra.w` (suma ROM-u), także w stronie-cieniu;
  - `$40000` / `$40004` / `$4000C` → `rts`, `$40008` → `moveq #0,d0 ; rts` (cisza do kroku 3.2);
  - `$1A4E` i `$1A6C` (`tst.b $FC10.w ; bne.b`, 6 B) → `jsr sor2_hal_wait_asm`. HAL śpi do VBlanku
    i dostarcza go w zadaniu gry, aż `$FC10 = 0`; adres powrotu wywołującego bierze z `64(sp)`.
- Wektor VBlank brany z ROM-u (`$49A`), stos z HAL-u (SSP w ROM-ie = 0), 2 MB ROM-u bez lustra.
- Wynik: intro, menu, wybór postaci, runda 1 (ruch, przeciwnicy) – obraz poprawny, 97 s bez błędu.
  Bus error obsłużone 393 210 (VDP / I/O), 0 nieobsłużonych, 0 wyjątków gry (`$200`).
- Miejsca czekania (adres powrotu): intro `$22F4C`, tytuł `$5A56`, `$5764` i inne – lista w logu `[sor2]`.
- WinUAE (bez pomiaru): render ~8,5 ms na klatkę, wolne CPU 12–52%.
- `Avail FLUSH` przed / po (log usunięty): Chip 0, Fast −992 B (prawdopodobnie bufor `T:` AmiAgenta) –
  sprawdzić na prawdziwej Amidze.

### 3.1 Amiga 2 (2.12.2026, A4000 + Warp 7060, gra użytkownika)

- 512 s gry (intro, menu, rozgrywka), 30 783 klatek – **każda klatka wyrenderowana** (bez pomijania), 0 błędów.
- Na klatkę: render 8,7 ms, blit 1,5 ms (CLUT 8 bit); handler VBlanku gry średnio 0,6 ms.
- Wolne CPU w rozgrywce ok. 25% (68060, 60 Hz).
- `Avail FLUSH` przed / po (log usunięty): **Chip 0 B, Fast 0 B różnicy**.

### 3.2 Dźwięk – nagrania (2.12.2026, PC)

Nagrywarka `US_MREC` (port/pc/main.c, `tools/sor2_rec.sh`): w klatce `US_MREC_AT` gra staje, nagrywarka woła
sterownik sama, jak VBlank (`$794`): co klatkę Z80 + YM + PSG, potem `jsr $40000` i `jsr $40004`; komenda
przez `jsr $40008` z `d0` = komenda, `d1 = 0`. Każde nagranie w osobnym procesie, WAV do ciszy 1,5 s albo limitu.

Ustalenia o sterowniku (ważne dla nagrań i dla Amigi):
- **`d1` to grupa kanałów efektu** (`move.l d1,d6` w `$4068C`) – gra zawsze daje 0; z przypadkowym `d1` efekt nie gra.
- **`$0000` = pauza**: zatrzymanie wszystkiego (`$409F6`) i bit 0 `$FFA00C` (pętla `$40000` pomija pracę).
  **`$0002` = wznowienie** (kasuje bit 0, przywraca kanały) – gra: pauza Start `$0000` (f=4000), koniec `$0002`.
  Wznawia też muzykę przerwaną przez `$0000` (intro), więc nagrywarka nie używa stopu.
- Komenda muzyki zeruje `$FFA00C` (`sf $C(a5)`, `$4050C`); inicjalizacja `$4000C` (gra, przed f=147) ustawia bit 0.
  Po wyciszeniu `$0001` sterownik też stoi – efekty FM w menu (`$0437`) są wtedy ciche także w zwykłym przebiegu PC.
- Efekty mają swoją klasę: `25 2A 2F 30 56` grają tylko jako `$03NN`, `4C–4F` jako `$06NN` / `$07NN` (gra: `$074C`),
  reszta jako `$04NN`. Na Amidze liczy się tylko numer (jedna tablica `$429CE`).
- Program Z80 (próbki PCM: głosy, część efektów) jest wgrany w klatce 147. Efekty FM brzmią pełniej przed nim
  (klatka 100; prawdopodobnie kanał 6 YM w trybie DAC), efekty z próbkami tylko po nim (klatka 160).
  `tools/sor2_pick_se.py` bierze z dwóch przebiegów nagranie z większą energią → `private/sounds/sel`.
  **Do odsłuchu przez użytkownika** (różnica względem konsoli możliwa).
- Nagrane: głosy `$0200–$0234` (53, wszystkie), efekty 54 z 55 (`$28` cichy w każdej klasie), muzyka `$0100–$011B`.

**Poprawka emulacji YM2612 na PC (2.12.2026).** Pierwsze nagrania muzyki miały od kilku do 140 s pełny
przester (±32 768), także w zwykłym przebiegu rundy 1 (od ok. 60 s). Przyczyna: `OPN2_Write` (Nuked) trzyma
jeden zapis do najbliższego taktu układu, a sterownik na 68000 pisze adres i dane seriami, bez taktów YM
pomiędzy – dane nadpisywały adres. Sterowniki Z80 z poprzednich portów pisały w rytmie emulowanego czasu,
więc błąd się nie ujawniał. Teraz zapisy 68k i Z80 idą przez jedną kolejkę (`ymq_push` w `port/pc/md_audio.c`),
zdejmowaną w rytmie układu (po adresie 2 takty, po danych 32 = czas zajętości). Runda 1: 0% przesteru,
szczyty 6–8 tys. Filtr górnoprzepustowy 15 Hz w konwerterze zostaje (skoki poziomu DAC).

Amiga: `$40192` (początek obsługi komendy) → `jmp _us_snd_api_asm` (tylko z `SOUND=`), `us_snd_api_c` w `snd_paula.c`:
`$0000` pauza wszystkich głosów, `$0002` wznowienie, `$0001`/`$0003` wyciszanie, `$01NN` muzyka (zestaw 1, kasuje też
wstrzymane), `$02NN` głos (zestaw 3), `$03/$04/$06/$07 NN` efekt (zestaw 2). Nagrania tylko z tego samego zestawu.

### 3.2 Amiga 2 z dźwiękiem (2.12.2026, gra użytkownika 238 s)

- 134 nagrania (153 MB, muzyka wczytywana na żądanie: 3 wczytania, najdłuższe 400 ms).
- 278 komend, **0 brakujących nagrań**, 0 przerw Pauli; mikser średnio 0,28 ms na tyknięcie (maks. 0,93 ms).
- Każda klatka wyrenderowana (14 320 / 14 320), render 8,9 ms + blit 1,5 ms; wolne CPU w bitwie chwilami 1–3%.
- `Avail FLUSH` przed / po: Chip 0, Fast 0 B różnicy.

### Kafelek WARP HUB (2.12.2026)

- Źródło od użytkownika: `private/Streets of Rage 2_Kafelek.jpeg` (1312×816, okładka z napisem AMIGA, czarne pasy y < 50, y > 776).
- Kadr 1,6 z całym tytułem: `IMAGE-SOURCE <ścieżka> 75 50 1238 777` → `private/tile_224x140.png` (i wersja 256 kolorów).
- Do katalogu WARP HUB (`catalog/images/streetsofrage2.png`) dopiero na słowo użytkownika. Ten sam obraz posłuży na ikonę programu.

### 3.3 Dwóch graczy (2.12.2026)

Gra czyta oba porty (`$19CC`, `$A10003` / `$A10005`), więc port daje stan pada 2 przez `md_pad2_set`
(dotąd nieużywane na Amidze). `main_native.c`:

- Każdy gracz ma urządzenie: `CONTROL=` (gracz 1: `KEYBOARD`, `JOY`, `CD32`; stare `JOY1` / `JOY2A` / `JOY2B`
  działają jak `JOY`) i `CONTROL2=` (`OFF`, `KEYBOARD`, `JOY`, `CD32`).
- Porty lowlevel: `JOYPORT=` / `JOYPORT2=` (1 = port joysticka, 0 = port myszy). Domyślnie gracz 2 ma port myszy,
  gdy gracz 1 też ma joystick / pad, inaczej port joysticka. Typ portu ustawiany `SetJoyPortAttrs` na starcie,
  `SJA_Reinitialize` obu portów przy sprzątaniu.
- Klawiatura (`KEYS=`) należy do jednego gracza: pierwszego z urządzeniem `KEYBOARD` (dwóch z klawiaturą
  nie ma – gracz 2 dostaje wtedy `OFF`).
- Joystick: przycisk 1 = cios (B), 2 = skok (C), oba wciśnięte w ciągu 6 tyknięć = cios specjalny (A, do
  puszczenia obu). Poza walką przycisk 1 = Start (menu, wybór postaci). W walce Start (dołączenie gracza 2,
  pauza gry) klawiszem `STARTKEY1=` / `STARTKEY2=` (domyślnie `1` i `2`).
- Pad CD32: `PADBTN=` / `PADBTN2=` (cios, skok, specjalny, Start, pauza; domyślnie czerwony, niebieski,
  zielony, Play, żółty).
- Usunięte pozostałości Ranger X: Spacja jako trzecia funkcja joysticka.
- `AUTOPAD`: przyciski pada 2 z przedrostkiem `2` (`2start+`, `2right-`), jak w skrypcie PC.
- Log: `[ctl] gracz 1: urządzenie … port …, gracz 2: …`.

Okno startowe (`launcher.c`, przepisane): dwie kolumny Gracz 1 / Gracz 2 z urządzeniem (nagłówek pokazuje
port), akcje gry Góra / Dół / Lewo / Prawo / Cios / Skok / Cios specjalny / Start / Pauza, pole z klawiszem
albo przyciskiem obok i przycisk „Zmień” (przy joysticku do zmiany tylko klawisze Startu i pauzy), lampki
podglądu na prawo od przycisków. Klawiatura u obu graczy nie jest możliwa (drugi przechodzi na joystick).
`SoR2.prefs` z `LAYOUT=3` (stare ustawienia Ranger X: klawisze i przyciski wracają do domyślnych).

Test:
- PC: `bench2p.txt` (skrypt walk + `3500:2start`, ruch i ciosy pada 2) – w klatce 3600 „SELECT PLAYER”, w 3900
  Skate walczy obok Axela.
- Amiga 2: ten sam skrypt, zrzuty `DUMPEVERY=300 DUMPFROM=3300` – ten sam przebieg co na PC; `Avail FLUSH`
  po teście bez zmian.
- Okno startowe na Amidze 2: układy klawiatura / brak oraz joystick / pad CD32 (zrzut). Z myszą w porcie
  myszy i ustawionym padem CD32 lampki kierunków gracza 2 mogą świecić (mysz czytana jako pad).

Do sprawdzenia przez użytkownika: prawdziwe dwa joysticki (port myszy) i joystick + klawiatura w grze,
wygoda „oba przyciski = cios specjalny”.

### 3.4 Testy na prawdziwej Amidze (Amiga 1, 2.12.2026)

Amiga 1 (A1200 + Warp 1260, AmigaOS 3.2.2.1), szuflada `Work:Games/SoR2-test` wgrana `tools/sor2_deploy.sh`
(gra, okno startowe, ikona robocza, ROM, nagrania z `index.txt` – bez niego gra startuje w ciszy: „0 nagrań”).

`tools/sor2_exit_tests.sh` (3 rundy po 3 starty, ok. 30 s każdy, z dźwiękiem):
- start z Shella, wyjście Ctrl-C (`stop SoR2Native`);
- start z Shella, wyjście Esc, Esc (pytanie i potwierdzenie);
- start z ikony: `wbrun` (Diablo, `OpenWorkbenchObjectA` jak podwójne kliknięcie) okna startowego `SoR2`
  z `ENV:SoR2AutoPlay`, okno uruchamia grę i się zamyka; wyjście Esc, Esc.

Wynik: 9 z 9 startów z oknem gry i 134 nagraniami, każde wyjście zakończone, bez procesów `SoR2` w `Status`;
`Avail FLUSH` po każdym wyjściu Chip 2 026 992 B i Fast 217 654 528 B – **0 B różnicy** względem stanu przed
testem (log w `RAM:` usuwany przed `Avail`). Nieprzetestowane: wyjście gadżetem zamknięcia okna (AmiAgent nie
klika myszą).

Pomiar wydajności (`tools/sor2_bench_run.sh`, ta sama scena 127 s):

| Maszyna | Render | Blit | Wolne CPU (całość) | Wolne CPU w najcięższych walkach | Pominięte klatki obrazu |
|---|---|---|---|---|---|
| Amiga 2 (A4000 + Warp 7060) | 4,63 ms | 1,55 ms | 58% | 24–35% | 2 |
| Amiga 1 (A1200 + Warp 1260) | 4,48 ms | 1,55 ms | 59% | 24–35% | 3 |

Dźwięk na Amidze 1: 0 przerw Pauli, najdłuższy odstęp procesu dźwięku 19 ms.

## Faza 4 – optymalizacja (2.12.2026)

Pomiar: Amiga 2 (A4000 + Warp 7060), `tools/sor2_bench_run.sh` – gra z dźwiękiem, `AUTOPAD=bench.txt`
(`tools/sor2_bench_pad.py`: Start do rundy 1, potem marsz w prawo z ciosami i skokami), `AUTOQUIT=7600`
(127 s), logi w `private/bench/`. Ta sama scena w każdym przebiegu.

Wyjście (gra użytkownika i pomiar): kod gry 68000 to tylko **1,4%** próbek PC; czas idzie na renderer
(8,8 ms na klatkę) i wysłanie obrazu (1,5 ms). Pułapki dostępu do sprzętu: 67 na klatkę (PC `US_IOHIST`:
pętla zapisu VDP `$1B06` 11 na klatkę, `$17C2` 4, `$3C9E` 3,8, reszta po 1 – ustawienia DMA w VBlanku),
kilka µs każda – na razie bez zmian.

| Zmiana | Render na klatkę | Składanie B+A | Aktualizacja B / A | Wolne CPU w najcięższych walkach |
|---|---|---|---|---|
| przed (`NOPKEEP`) | 8,83 ms | 4,13 ms | 0,56 / 0,63 ms | 2–8% |
| zachowane plany | 6,17 ms | 1,64 ms | 0,56 / 0,63 ms | 12–17% |
| + plany wysokie z bitem 7 (`HIBIT` domyślnie przy `CLUT`) | 5,13 ms | 1,81 ms | 0,56 / 0,63 ms | 23–29% |
| + pomijanie aktualizacji (cały VRAM poza SAT / przewinięciem) | 5,09 ms | 2,04 ms | 0,53 / 0,55 ms | 23–29% |
| + pomijanie per plan (tablica nazw i użyte kafelki) | **4,63 ms** | 2,04 ms | **0,26 / 0,33 ms** | **24–31%** |

1. **Zachowane plany** (`md/vdp_lines.inc`, `md_render_pkeep`, opcja `NOPKEEP`). Przewinięcie zmienia się
   w ok. 10–16% klatek, a tło B + A niski było składane w każdej. Gdy stan planów (przewinięcie każdej linii,
   okno, bazy tablic, tło, 0 przerysowanych komórek) jest taki sam jak w poprzedniej klatce, złożone tło leży
   w `s_pk`, a bufor klatki dostaje z niego tylko pola 32 px, gdzie poprzednio w tym buforze rysowały sprite'y
   (maska na bufor, `pk_mark` w `render_sprites_fast`). Tło wypełniane dopiero przy drugiej nieruchomej
   klatce (przy przewijaniu co drugą klatkę wypełnianie byłoby droższe). Nakładki portu (Esc, F10, kreska
   menu) → `md_render_pk_forget`, H32 bez tej drogi. Średnio 264 pola 32 px z 1840 na klatkę.
2. **Plany wysokie z bitem 7** (`md_render_hibit`, w Contrze wolniejsze: 12,9 vs 10,8 ms). Z zachowanymi
   planami plany wysokie są w tle `s_pk`, więc przebieg wysoki po sprite'ach niskich znika poza oknem
   (1,8 → 0,3 ms). Włączane razem z `CLUT` (paleta 128+ tylko na ekranie 8-bit), `NOHIBIT` wyłącza.
3. **Pomijanie aktualizacji planu** (`md_render_cuskip`, `NOCUSKIP`). Gdy wejście aktualizacji (tablica
   nazw, rozmiar, przewinięcie każdej linii, linie okna) jest takie samo jak poprzednio, a żaden blok VRAM
   zmieniony od poprzedniego renderu (poza tablicą sprite'ów i przewinięcia) nie leży w tablicy nazw planu
   ani nie jest kafelkiem użytym przez jego widoczne komórki (bitmapa `s_cu_used` z ostatniej zwykłej
   aktualizacji) – wynik bez zmian. Pierwsza wersja (cały VRAM) działała tylko w 22% wywołań: gra co klatkę
   wgrywa kafelki sprite'ów i pisze HUD w tablicy okna. Per plan: 85% pominiętych.

Sprawdzenie każdej zmiany: PC `US_CHECK_LINES=1` (szybka droga vs wzorcowa, z `US_HIBIT=1`; każda klatka
rysowana dwa razy do tego samego bufora – bez i ze sprite'ami – więc przechodzi drogę przywracania),
**0 różnych pikseli**: poziom 1 (5400 klatek), etapy 6 i 7 (przewijanie co linię / co 8 linii, 5100),
skrypt walk (7600), Duel (4400). `US_IOHIST=1` – dostępy do sprzętu według PC.

Pamięć po 5 przebiegach: `Avail FLUSH` Chip i Fast 0 B różnicy.

Dalej do zmierzenia: wysłanie klatki 1,55 ms (tylko zmienione wiersze, przy potrójnym buforze sumy masek),
składanie przy przewijaniu (klatki „wprost” 18%), sprite'y niskie 0,9 ms, pętla VDP `$1B06` przez HAL.

## Faza 5 – wydanie 0.01 (2.12.2026)

Decyzja użytkownika 2.12.2026: nazwa **SoR2** (szuflada, ZIP, programy `SoR2` i `SoR2Native`, teksty `SoR2_*.txt`).

- `port/amiga/version.h`: `US_VERSION "0.01"` – w `$VER` obu programów, w tytule okna startowego
  („Streets of Rage 2 0.01 - ustawienia”), w zgłoszeniu F10 (`VERSION=SoR2-0.01`).
- Teksty `docs/release/amiga`: `SoR2.txt`, `SoR2_en.txt` (wymagania, uruchomienie, dwóch graczy, klawiatura,
  joystick, pad CD32, F10, opcje, prawa), `SoR2_release*.txt` PL/EN/DE, `Install.txt`, ReadMe w `rom/` i `sounds/`.
  Nazwy z `.info` najwyżej 28 znaków (`SoR2_release_en.txt.info`).
- Ikona programu z logo z ekranu tytułowego (PC, klatka 5000 przebiegu bez Startu; `make_icon.py --crop 24 4
  276 146 --resize 104 55 --colors 64`) → `port/amiga/launcher/SoR2.info`; szuflada z logo WARP.
- `tools/make_release.sh` (z Ranger X): publiczny ZIP 177 KB, 21 plików, bez ROM-u i nagrań
  (`find_rom_bytes.py`: 0); pełny `private/SoR2-0.01-full.zip` 121 MB (+ `rom/sor2.md`, 134 nagrania i `index.txt`).
  `tools/make_zip.py`: bit E dla `SoR2`, `SoR2Native`, `WarpReport` (w pierwszej próbie lista z Ranger X –
  programy bez bitu E).
- `README.md`, `tools/push_public.sh` (ROM `sor2.md`), `tools/public_exclude.txt` (+ narzędzia nagrań SoR2).
  Usunięte skrypty Ranger X (`perf_ab.sh`, `krec_solo.sh`, `snd_loop_stops.sh`) i `RangerX.info`.

Test paczki (`tools/sor2_release_test.sh`, Amiga 1): publiczny ZIP rozpakowany `UnZip` w `RAM:rel`, ROM
i nagrania dokopiowane na Amidze; `Version` obu programów 0.01, bity E; okno startowe z ikony (`wbrun`), gra
z ikony (`ENV:SoR2AutoPlay`) z 134 nagraniami i vsync 59,9 Hz, Esc Esc; gra z Shella, F10 → `user/bug001`
(`.txt`, `-screen.bmp`, `.bin`) i okno WarpReport, Esc w WarpReport (kod 5, bez wysyłania), Esc Esc; 0 procesów.
Pamięć: 4 cykle gra + F10 + WarpReport z rzędu – po pierwszym 64 B mniej (raz), dalej bez zmian.

Poprawka przy teście: raz na kilka startów pomiar odświeżania tuż po otwarciu ekranu dał 49,9 Hz na ekranie
60 Hz i gra szła z `timer.device` bez vsync. `disp_decide`: wynik spoza 60 Hz – do dwóch powtórek pomiaru po
0,2 s (`[ekran] pomiar N: … - powtórka` w logu). Następne 4 starty: 59,9 Hz, vsync.

Przed wysłaniem (na słowo użytkownika):
- serwer zgłoszeń: przedrostek `SoR2-` w `Amiga_GameSerwer/protocol.py` (bez niego „Send” w WarpReport
  może zostać odrzucony);
- `git push` przez `tools/push_public.sh`, repo `cizar-szymon/Amiga_Game_StreetsOfRage2`;
- WARP HUB: `catalog/games/streetsofrage2.txt` + obrazek; RP4: pełny ZIP (`make_private.sh`, `push_private.sh`).

## Wydanie 0.02 (3.12.2026, zgoda użytkownika przez koordynatora)

- Zmiana: przewijanie pionowe co 2 kolumny szybką drogą (statek w etapie 3, Duel etap 3) – sekcja „Obraz”.
- `US_VERSION "0.02"`, historia wydań PL/EN/DE (tylko obecne działanie). `make_release.sh`: publiczny
  `releases/amiga/SoR2-0.02.zip` 180 KB, 21 plików, bajty ROM-u 0; pełny `private/SoR2-0.02-full.zip` 121 MB;
  0.01 (publiczny i pełny) w `private/old/`. `check_release.py`: „21 files, all the same in git”.
- Test paczki, Amiga 1: UnZip 21 plików, `Version` obu programów 0.02, bity E; okno startowe z ikony
  („Streets of Rage 2 0.02 - settings”, zamknięte `breaktask`); gra z ikony (AutoPlay) z 134 nagraniami, vsync
  59,9 Hz, Esc Esc; gra z Shella, F10 → `user/bug001` (`.bin`, `-screen.bmp`) i okno WarpReport, Esc, Esc Esc;
  0 procesów; pamięć Fast przed / po grze z ikony 175 619 224 / 175 632 928.
- **Uwaga z testu:** nagrania muzyki w `sounds/` mają teraz 153 MB. Skrypt testu kopiował paczkę z nagraniami
  do `RAM:` – zostawało 7 MB Fast i gra (także 0.01) kończyła się po ok. 1 s z „NIEZNANA instrukcja
  uprzywilejowana” zamiast komunikatu o braku pamięci. Test przeniesiony na dysk (`REL`, domyślnie
  `Work:Games/SoR2reltest`). Do poprawy w grze: czytelny komunikat przy braku pamięci.

## Brak pamięci – komunikat przed startem (3.12.2026, zgoda użytkownika)

- Pomiar (Amiga 1, `MemHog` zostawiający N KB wolnej pamięci Fast): gra bez muzyki ok. 8,5 MB (intro z muzyką
  ok. 15,7 MB); 10 MB i 9 MB – gra działa (utwory muzyki się nie wczytują, cisza); 7 MB – wyjście po 1 s
  „NIEZNANA instrukcja uprzywilejowana” (gra skacze na `$50006`); **8 MB – restart całej Amigi** (zamknął
  WARP HUB i grę użytkownika). Przyczyna przy 7–8 MB nie wyjaśniona (żaden przydział gry nie zgłasza błędu).
  Zasada koordynatora: testów, które mogą wywrócić system, nie robić przy otwartych programach użytkownika
  bez zgody; `MemHog` tylko za zgodą.
- `mem_check()` w `main_native.c` (tylko `bootstart`, przed jakimkolwiek przydziałem gry): wolne Fast ≥ 16 MB
  i największy blok ≥ 4 MB, inaczej okno EasyRequest na Workbenchu (PL / DE / EN według `locale.library`):
  ile potrzeba (16 MB, blok 4 MB, z muzyką ok. 40 MB), ile jest, „zamknij inne programy albo zwolnij RAM:”;
  po OK zwykła ścieżka sprzątania (rc 13). Log `[mem]`. `MEMTEST=<KB>`: sprawdzenie liczy tak, jakby wolnych było
  tyle KB – okno bez zajmowania pamięci systemu. Wymagania w `SoR2.txt`, `SoR2_en.txt`, `README.md`.
- Test (Amiga 1, za zgodą koordynatora, bez `MemHog`, na Amidze tylko Workbench): `MEMTEST=7000` – okno
  „Not enough free memory…” (system po angielsku), Esc zamyka okno, 0 procesów gry, pamięć Fast przed / po
  217 675 608 / 217 683 672 B; zwykły start – `[mem]` 211 071 KB wolnych, gra działa (vsync 59,9 Hz), Esc Esc,
  0 procesów, Fast 217 675 224 B. Katalog `Work:Games/SoR2memtest` i log usunięte.

## Wydanie 0.03 (3.12.2026, zgoda użytkownika przez koordynatora)

- Zmiana: sprawdzenie pamięci przed startem (16 MB Fast, blok 4 MB) i okno komunikatu – sekcja „Brak pamięci”.
- `US_VERSION "0.03"`, historia wydań PL/EN/DE. Publiczny `releases/amiga/SoR2-0.03.zip` 181 KB, 21 plików,
  bajty ROM-u 0; pełny `private/SoR2-0.03-full.zip` 121 MB; 0.02 do `private/old/`. `check_release.py`: „21 files,
  all the same in git”.
- Test paczki, Amiga 1 (na Amidze tylko Workbench), rozpakowanie na dysk `Work:Games/SoR2reltest`: 21 plików,
  `Version` 0.03 obu programów, bity E; okno startowe z ikony („… 0.03 - settings”); gra z ikony (AutoPlay),
  134 nagrania, vsync 59,9 Hz, Esc Esc; gra z Shella, F10 → `user/bug001` (`.txt`, `-screen.bmp`, `.bin`), WarpReport
  kod 5 (bez wysyłania), Esc Esc; 0 procesów. Pamięć Fast przed / po: 217 483 032 / 217 482 840 B; Chip
  2 029 920 → 2 028 456 → 2 026 992 B (ok. 1,4 KB mniej po każdej grze – do sprawdzenia). Kopia 153 MB nagrań
  na dysk przekracza czas odpowiedzi AmiAgenta (błąd `timed out` w skrypcie), kopia mimo to kończy się.

## Poziom trudności (zgłoszenie gracza, 3.12.2026)

Zgłoszenie: „na najwyższym poziomie przeciwnicy nie atakują albo rzadko”.
- Zmienna: **`$FFFD04`** (słowo, 0/2/4/6/8/10 = Very Easy / Easy / Normal / Hard / Hardest / Mania; Very Easy
  i Mania tylko w ukrytym menu OPTIONS z A+B na padzie 2). Na początku etapu kopia do `$FFFC6A` (`$7E78`).
  Czytają ją: `$DFB6` (lista wrogów etapu – wpisy z wymaganym poziomem > bieżący pomijane: więcej wrogów na
  wyższych), `$E0B6` (zdrowie wroga: ×0,5 / ×0,75 / ×1 / ×1,25 / ×1,5 / ×2), `$E126` (umiejętność AI wroga
  `+$DF` = bazowa + poziom/2, Mania +20).
- **Błąd portu (PC i Amiga): po włączeniu był poziom Very Easy i 1 życie zamiast Normal i 3 życia.** Kod pod
  `$400`: `btst #6,$A1000D` – przy 0 (zimny start) ustawienia domyślne (`$FD04 = 4`, `$FD06 = 2` …), przy 1 (reset)
  zostawia RAM. `$A1000D` (rejestr sterowania portu rozszerzeń) był nieobsłużony i zwracał `$FF`, więc gra brała
  start za reset i zostawiała zera (`[md] nieobsłużone odczyty: $A10008 $A1000A $A1000D` także w dzienniku Amigi
  0.03). Poprawka w `md/md.c`: `$A1000D` zwraca zapisaną wartość (po włączeniu 0), `$A10008/A/C` zero.
- Pomiar (gracz 1 stoi w miejscu na etapie 1, nieśmiertelny, 6000 klatek od 2800; trafienia gracza):
  PC przed poprawką, poziomy z ukrytego menu: Very Easy 19, Easy 50, Normal 106, Hard 145, Hardest 231,
  Mania 308. **MAME 0.289 (`genesis`, `tools/mame_lua/sor2_level.lua`)**: domyślnie `$FD04 = 4`, Normal 117,
  Mania (`$FD04 = 10` wpisane w klatce 1800) 331. PC po poprawce: domyślnie 4 / życia 3, Normal 116, Mania 333.
  Wybrany poziom trafia do gry (`$FC6A` = wybrany) – kod AI to oryginał, port niczego nie nadpisuje
  (okno startowe i Tool Types nie znają poziomu).
- Wniosek: przy poziomie wybranym w menu port zachowuje się jak oryginał (Mania ok. 3 razy więcej ataków niż
  Normal); gracz bez wejścia w OPTIONS grał dotąd na Very Easy (najłatwiejszy, wrogowie rzadko atakują).
- Narzędzia: PC `US_SOR2_DMG=klatka` (z `US_SOR2_GOD=1`), Amiga `SOR2DMG=tyknięcie` (dziennik `[dmg]`),
  MAME `sor2_level.lua` (`US_LEVEL`, `US_DMG_FROM`, `US_PEEK`).
- **Amiga 1** (A1200 + Warp 1260, katalog testowy, `AUTOPAD` ze Startami, `SOR2DMG=2800 AUTOQUIT=8800`):
  domyślnie `$FD04 = 4`, **119 trafień**; Mania (`AUTOPOKE=1800:FFFD04:A:2`) **338** – jak PC (116 / 333) i MAME
  (117 / 331). Pamięć Fast przed / po: 210 177 064 / 210 177 064 B.

## Wydanie 0.04 (3.12.2026, „wydaj poprawione wersje”)

- Zmiana: domyślny poziom Normal i 3 życia (`$A1000D`). Historia wydań PL/EN/DE. Publiczny
  `releases/amiga/SoR2-0.04.zip` 182 KB, 21 plików; pełny `private/SoR2-0.04-full.zip` 121 MB; 0.03 w `private/old/`;
  `check_release.py`: „21 files, all the same in git”.
- Test paczki, Amiga 1 (otwarty WARP HUB użytkownika nietknięty): UnZip na dysk 21 plików, `Version` 0.04 obu
  programów, bity E; gra z Shella (vsync 59,9 Hz, `[mem]` 203 557 KB), Esc Esc, 0 procesów, Fast po sprzątaniu
  210 177 064 B (jak przed testami).

## Wspólne poprawki portów MD (3.12.2026, MegaDrive_PORTING.md rozdz. 8, bez wydania)

| # | Poprawka | Dotyczy SoR2? | Stan |
|---|---|---|---|
| 1 | `bus_fast.c` `is_md_io`: tylko adresy z górnym bajtem $00/$FF (BattleTech 9a8a0cb) | tak – ten sam kod (odczyt z Fast RAM o dolnych 24 bitach $A0xxxx–$C0xxxx brany za port) | poprawione |
| 2 | ekran RTG o wysokości trybu (DTAG_DIMS), obraz na środku, pasy piórem 255 w MOVE16 i WriteChunkyPixels (BattleTech c8d245e) | tak – Amiga 1 ma tryb „csgfx:320x240 8bit”, ekran był na 224 linie | poprawione; H32 (tylko klatka startu) idzie przez `md_h32_center` w tej samej klatce 320 |
| 3 | `$A10009/B/D` = ostatni zapis (po włączeniu 0), `$A10008/A/C` = 0 (BattleTech d5c9c5d) | tak – zastępuje częściową poprawkę `$A1000D` (4134328) | poprawione; PC: `$FD04..` przy klatce 1700 = `0004 0002 …` (Normal, 3 życia, jak MAME), 0 nieobsłużonych odczytów |
| 4 | `lines_slow` unieważnia zachowane plany (`md_render_pk_forget`) | tak – SoR2 ma `pkeep` (faza 4) | poprawione |
| 5 | nagłówek WAV 53 267 Hz przy NTSC | tak – nagrania z `US_NTSC`, nagłówek 52 781 | nagłówek poprawiony; **błąd większy**: nagrywarka (`sor2_call`) przesuwała Z80/YM o cykle sterownika ponad pełną klatkę – 971 zamiast 888 próbek na klatkę, muzyka i efekty FM w nagraniach ok. 9 % za wolne (wysokość −0,9 %). Poprawione (`g_call_cyc_debt`): test 20 s – 888,5 próbki na klatkę, nagłówek 53 267. Nagrania **nie przegrane** – decyzja koordynatora / użytkownika (ok. 1,5–2 h na PC, 8 procesów; surowe ~1,7 GB, wynik ~154 MB) |

Dodatkowo (BattleTech d6f3f63): `s_bh` zerowany przy przydziale, na PC bufory planów po przydziale wypełnione
śmieciami `$5A` (`US_PLANE_ZERO` = zera) – testy PC widzą odczyt nieczyszczonego bufora.

Sprawdzenie PC (`US_CHECK_LINES`, bufory planów ze śmieciami): **0 różnych pikseli** – 1 gracz 54 000 klatek
(etapy 1–3 ze statkiem), Duel etap 3 9000, etapy 5, 6, 7, 8 (`sor2_script_round.py` + bot) po 16 000 klatek.
Pomiar poziomu po zmianie: Normal domyślnie, 116 trafień (MAME 117).
Amiga 1 (A1200 + Warp 1260, katalog testowy, WARP HUB użytkownika otwarty i nietknięty): start, tytuł, intro;
tryb „csgfx:320x240 8bit” – pasy czarne nad i pod obrazem (zrzut); 0 nieobsłużonych odczytów; wyjście czyste;
pamięć Fast / Chip przed i po: 210 177 064 / 2 013 240 B – bez zmian. Uwaga: pierwsze Esc nie zamknęło gry
(wysłane z `--window "Streets of Rage 2"`), zamknięta `stop` (Ctrl-C) – do sprawdzenia przy następnym teście.

## Wydanie 0.05 (3.12.2026, „wydaj wszystkie pięć”)

- Zmiany: wspólne poprawki portów MD (sekcja wyżej) – ekran RTG o wysokości trybu z pasami, rejestry portów
  `$A10008–D`, `is_md_io`, zachowane plany po drodze wzorcowej. Nagrania dźwięku bez zmian (przegranie później).
- Historia wydań PL/EN/DE. Publiczny `releases/amiga/SoR2-0.05.zip` 183 KB, 21 plików (rom/, sounds/ tylko ReadMe);
  pełny `private/SoR2-0.05-full.zip` 121 MB; 0.04 w `private/old/`. `check_release.py`: „21 files, all the same in git”.
- Test paczki (Amiga 1, przed decyzją „bez testów”): UnZip na dysk 21 plików, `Version` 0.05 obu programów, bity E;
  gra z Shella z `AUTOQUIT=1500` (bez klawiszy): tryb „csgfx:320x240 8bit”, vsync 59,9 Hz, 0 nieobsłużonych odczytów,
  wyjście czyste, 0 procesów; Avail FLUSH przed / po: Chip 2 017 112 / 2 017 112, Fast 217 234 440 / 217 234 440 B.

## Wydanie 0.06 (5.12.2026, „pełne wydanie nowa wersja z nowymi dźwiękami i poprawką pause”)

- Zmiany: nowe nagrania (sekcja „Nagrania dźwięku przegrane”), jedna pauza (P / przycisk pauzy pada / Start:
  w walce pauza gry z PAUSE, poza walką pauza portu – wariant A zatwierdzony przez użytkownika), filtr błędnych
  odczytów pada CD32 (wszystkie przyciski naraz, przyciski CD32 przy innym typie; Start i pauza z dwóch odczytów).
  Przyczyna zgłoszenia „pauza sama się włączyła” (dwa pady CD32) nie potwierdzona na sprzęcie – licznik `[joy] pad
  CD32: odrzucone odczyty` w dzienniku.
- Historia wydań PL/EN/DE. Publiczny `releases/amiga/SoR2-0.06.zip` 184 KB, 21 plików (bez ROM-u i nagrań);
  pełny `private/SoR2-0.06-full.zip` 91,5 MB (134 nowe nagrania); 0.05 w `private/old/`. `check_release.py`:
  „21 files, all the same in git”.
- Test (Amiga 1): UnZip w `RAM:rel` 21 plików, `Version` 0.06 obu programów, bity E; gra z `AUTOQUIT=1500` i nowymi
  nagraniami z `Work:Games/SoR2-test/sounds`: vsync 59,9 Hz, 0 nieobsłużonych odczytów, wyjście czyste, 0 procesów;
  Avail FLUSH przed / po: Chip 2 023 848 / 2 023 848, Fast 173 273 768 / 173 273 768 B.

## Otwarte sprawy

- (zamknięte 4.12.2026) Przegranie nagrań dźwięku – niżej, „Nagrania dźwięku przegrane”.

## Nagrania dźwięku przegrane (4.12.2026, decyzja użytkownika)

- Przyczyna (3.12.2026): nagrywarka PC przy wywołaniach sterownika (`sor2_call`) przesuwała Z80 / YM o cykle 68k
  ponad pełną klatkę (961–971 zamiast 888 próbek NTSC na klatkę), nagłówek WAV 52 781 Hz zamiast 53 267 Hz – muzyka
  i efekty FM ok. 9 % za wolne, wysokość ok. 0,9 % za nisko. Nagrywarka poprawiona w commicie `2787595`.
- Przegranie: `tools/sor2_rec_all2.sh` (jak `sor2_rec_all.sh`, muzyka po 12 procesów), 18:17–19:00 (42 min: muzyka
  37 min, efekty i głosy 2,5 min, wybór efektów i konwersja 2,5 min). 134 nagrania (26 utworów, 010C / 0110 cisza).
- Sprawdzenie: 010A – 888,4 próbki na klatkę (stare 961,7), nagłówek 53 267 Hz. Tempo względem MAME 0.289 (intro,
  `tools/sor2_tempo_cmp.py`: obwiednie RMS, skala czasu i przesunięcie): nowe **1,000** (korelacja 0,85, początek
  muzyki we wzorcu 8,0 s), stare 0,974 (korelacja 0,51). Okresy pętli ok. 0,91 starych (0100: 98,5 → 89,7 s,
  0103: 39,5 → 36,0 s, 0109: 94,0 → 85,4 s).
- Pętle: 0108 i 010E bez pętli przy zwykłym szukaniu (także przy progu 0,4) – zapas `find_loop_env` w
  `snd_convert_sor2.py`: okres z obwiedni RMS, doprecyzowany co do próbki, wybór po średniej korelacji okien
  przez cały okres. 0108: 176,9–270,6 s (okres 93,7 s, korelacja 0,934); 010E: 119,6–292,6 s (173,0 s, 0,828).
  Wszystkie 24 utwory z pętlą (pozostałe bez zmian, 0,80–1,00).
- Rozmiary: surowe `private/sounds/raw` 1,5 GB, Amiga `private/sounds/amiga` 117 MB (było 154 MB – utwory krótsze).
  Stare: `private/sounds/old/20261203/` (raw 1,7 GB, raw100, cls100, cls160, sel, amiga 154 MB) i pośrednia konwersja
  bez dwóch pętli `old/20261203/amiga_new_noloop`. Nowa pełna paczka – przy następnym wydaniu.
- Na Amidze odtwarzania nowych nagrań nie sprawdzano.

## Decyzje

- D1 (2.12.2026, użytkownik): nazwa wydania **`SoR2`** (szuflada, ZIP, programy `SoR2` / `SoR2Native`,
  teksty `SoR2_release*.txt`), klucz WARP HUB `streetsofrage2`, repo `cizar-szymon/Amiga_Game_StreetsOfRage2`.
- D2 (2.12.2026, użytkownik): ROM USA, NTSC 60 Hz (VBlank z vsync ekranu Warpa), jak Ranger X / Contra.
- D3 (2.12.2026, użytkownik): **dźwięk drogą A** – nagrania + Paula; wywołania sterownika Mucom-MD
  (`$40000` / `$40004`) zastąpione odczytem komend i graniem nagrań.
- D4 (2.12.2026, użytkownik): **dwóch graczy: dwa joysticki** (port 1 + port 2) **albo joystick + klawiatura**;
  okno startowe z nazwami akcji gry i klawiszem / przyciskiem obok, dla gracza 1 i 2.
- D5 (2.12.2026, użytkownik): licencja **GPL 2**.
- D6 (2.12.2026, użytkownik): **nagrania dźwięków poza paczką publiczną** (tylko pełna paczka na RP4).
