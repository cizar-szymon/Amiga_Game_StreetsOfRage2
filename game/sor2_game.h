/* game/sor2_game.h – adresy i wzorce zależne od Streets of Rage 2 (USA), SHA-1 8b656eec…
 *
 * Wiedza o kodzie gry (bez bajtów ROM-u poza krótkimi wzorcami do sprawdzenia przed łatką,
 * każdy krótszy niż 14 B – find_rom_bytes.py szuka okien 16 B).
 * Ustalenia: docs/PORTING.md („Ustalenia z ROM-u”). Wspólne dla PC i Amigi.
 */
#ifndef SOR2_GAME_H
#define SOR2_GAME_H

/* Wektor resetu (PC z $4) = $208, SSP = 0 (gra nie zmienia A7 – na Amidze zostaje stos z HAL-u).
   Wszystkie wyjątki → $200 (`nop ; bra *-2`, pętla bez końca), TRAP → $206 (RTE). */
#define SOR2_RESET_PC    0x00000208UL
#define SOR2_EXC_LOOP    0x00000200UL

/* Suma kontrolna ROM-u: $320–$344 sumuje słowa od $200 do końca z nagłówka, $344 cmp.w $18E.w,d0 ;
   $348 beq.w $400 (dobra suma), inaczej czerwony ekran i pętla $34C. Łatka: beq.w → bra.w
   (w kopii ROM-u i w stronie-cieniu $0–$FFF). */
#define SOR2_CHK_SITE    0x000348UL
#define SOR2_CHK_PAT     { 0x67, 0x00, 0x00, 0xB6 }
#define SOR2_CHK_NEW     { 0x60, 0x00, 0x00, 0xB6 }

/* Czekanie na klatkę: $1A18 (d1 = liczba klatek − 1): ... $FC10 = 3, sf $FC4B, IPL 0,
   $1A4E `tst.b $FC10.w ; bne.b *-4` (6 B) – VBlank ($49A) kasuje bity $FC10, gdy $FC4B = 0.
   Wariant $1A5E ($FC10 = 2): ta sama pętla pod $1A6C. Na stosie w pętli: adres powrotu
   wywołującego $1A18 / $1A5E (d1 już zdjęte w $1A3A). Łatka: jsr HAL (6 B, bez nop-ów). */
#define SOR2_WAIT_SITE   0x001A4EUL
#define SOR2_WAIT2_SITE  0x001A6CUL
#define SOR2_WAIT_LEN    6
#define SOR2_WAIT_PAT    { 0x4A, 0x38, 0xFC, 0x10, 0x66, 0xFA }
#define SOR2_FLAG_FC10   0xFC10UL        /* przesunięcie w RAM-ie gry ($FFFC10) */
#define SOR2_BUSY_FC4B   0xFC4BUL        /* $FFFC4B: ≠ 0 – VBlank robi tylko dźwięk */

/* VBlank (wektor $78) = $49A; HBlank ($70) = $498 i EXT ($68) = $496: samo RTE. */
#define SOR2_VBLANK      0x0000049AUL

/* Sterownik dźwięku Mucom-MD (68000, $40000): $40000 / $40004 – co VBlank (z $794 / $7B6),
   $40008 – komenda (d0.w, wynik d0: 0 przyjęte, $FF nie), $4000C – inicjalizacja (z $460).
   Każde wejście to `bra.w` (4 B). Bez dźwięku: $40000/$40004/$4000C → rts, $40008 → moveq #0,d0 ; rts.
   Klasy komend: docs/PORTING.md („Dźwięk – API Mucom-MD”). */
#define SOR2_SND_PLAY    0x00040000UL
#define SOR2_SND_PLAY2   0x00040004UL
#define SOR2_SND_CMD     0x00040008UL
#define SOR2_SND_INIT    0x0004000CUL
#define SOR2_SND_CMD_H   0x00040192UL    /* właściwa procedura komendy (cel bra.w z $40008) */
#define SOR2_SND_ENT_PAT { 0x60, 0x00 }

/* Rozgrywka trwa – po miejscu czekania na klatkę (adres powrotu z jsr $1A18, PC US_CALLERS,
   2.12.2026): rozgrywka $7666 (d1 = 0: logika co klatkę, 60 kl./s; także dwóch graczy),
   pauza $7838. Menu $6778, tytuł $5A56, intro $22F4C, wybór postaci $6890 / $6C12 / $69D2,
   ekran STAGE $A51A / $A562, test dźwięku $FA8A / $FB12 / $FB8A. */
#define SOR2_RET_GAME    0x00007666UL
#define SOR2_RET_PAUSE   0x00007838UL

#endif
