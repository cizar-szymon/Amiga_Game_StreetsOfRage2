/* md/md.h – wspólny interfejs warstwy Mega Drive.
 *
 * Projekt zgodnie z D4: renderer wzorcowy całoklatkowy, bez pasów (gra nie
 * czyta licznika HV). Format pikseli 8-bit CLUT zgodnie z D3 (cała droga obrazu
 * pozostaje paletowa). VDP generuje klatkę jako bufor indeksów, SDL pokazuje go
 * z paletą CRAM.
 */
#ifndef MD_MD_H
#define MD_MD_H

#include <stdint.h>
#include <stddef.h>

/* --- stan VDP ---------------------------------------------------------- */

typedef struct {
    uint8_t  vram[0x10000];     /* 64 KB VRAM */
    uint8_t  cram[0x80];        /* 128 B – 64 kolorów × 2 bajty (format BGR 9-bit w 16) */
    uint8_t  vsram[0x50];       /* 80 B – scroll per column */

    uint8_t  regs[24];          /* $80..$97 */

    /* Maszyna stanu portu sterowania */
    uint32_t addr;              /* 17-bit adres z kodem (Megadrive używa 14-bit + code) */
    uint8_t  code;              /* code bits: $0 vram r, $1 vram w, $3 cram w, $4 vsram r, $5 vsram w, $8 cram r */
    int      pending_second;    /* 1 = czeka na drugie słowo komendy */
    uint16_t first_word;

    /* Status */
    uint16_t status;            /* bit 7 = VBlank, bit 6 = HBlank, ... */

    /* Licznik zmian stanu widocznego (VRAM/CRAM/VSRAM/rejestry): renderer
       pomija klatkę, gdy od ostatniej nic się nie zmieniło (30.11.2026). */
    uint32_t gen;
} md_vdp_t;


/* --- stan pada (3 przyciskowy; 6-przyciskowy dodamy jeśli potrzeba) --- */

typedef struct {
    /* Bity ustawione gdy przycisk WCIŚNIĘTY (odwracamy przy odczycie, MD używa
       logiki aktywnej niskiej na szynie pada). */
    uint8_t up, down, left, right;
    uint8_t a, b, c, start;
    /* Wewnętrzny stan TH (bit 6 pada) – pad 3-przycisk reaguje różnie na TH=0/1 */
    uint8_t th;
} md_pad_t;


/* --- globalny stan Mega Drive ----------------------------------------- */

typedef struct {
    md_vdp_t vdp;
    md_pad_t pad1;
    md_pad_t pad2;

    /* Stuby Z80 */
    uint8_t  z80_ram[0x2000];
    uint8_t *z80_mem;           /* RAM Z80 widziany przez 68k: z80_ram albo pamięć emulatora (PC) */
    int      z80_emu;           /* 1 = prawdziwa emulacja Z80 (PC, md_audio) – bez udawanej flagi $4F */
    int      ntsc;              /* 1 = konsola USA/NTSC 60 Hz (rejestr wersji, tempo) */
    int      z80_busreq;        /* 1 = BUSREQ asserted przez 68k (grant: zawsze OK) */
    int      z80_reset;         /* 1 = w resecie */

    /* Diagnostyka */
    uint64_t unhandled_reads;
    uint64_t unhandled_writes;
    uint64_t frame_count;       /* ile klatek VBlank-u gracz zobaczył (zwiększamy na irq) */

    /* ROM */
    const uint8_t *rom;
    size_t         rom_size;

    /* Model linii (Contra, 1.12.2026): bieżąca linia obrazu, licznik HBlank
       (R10), przerwania czekające na potwierdzenie (PC: Musashi). line_mode = 0
       – stary model (status bit 3 zawsze, licznik HV = 0). */
    int      line_mode;
    int      line;              /* 0..lines-1; 0..223 = obraz */
    int      lines;             /* 262 NTSC, 313 PAL */
    int      hint_cnt;
    uint8_t  vint_pending, hint_pending;
    int    (*line_cycle)(void);  /* cykle 68k od początku linii (licznik H) */
    uint32_t hv_reads;          /* diagnostyka: odczyty licznika HV */

    /* RAM gry $FF0000-$FFFFFF: wskaźnik, bo w sposobie C (natywnie na 060)
       to prawdziwa pamięć gry (gameRAM pod MMU), nie kopia. PC: md_init
       ustawia bufor statyczny. */
    uint8_t *ram;
} md_state_t;


extern md_state_t md;

/* Haki toru dźwięku (PC: md_audio; Amiga: NULL = ignoruj). */
extern void    (*md_ym_write_hook)(int port, uint8_t v);
extern uint8_t (*md_ym_read_hook)(int port);
extern void    (*md_psg_write_hook)(uint8_t v);
extern void    (*md_z80_ctrl_hook)(int busreq, int reset);
/* Log komend 68k→Z80 (kolejka w RAM Z80 $0C/$0D) i API $1135A na stdout. */
extern int md_sndlog;
extern uint64_t md_sndlog_frame;
extern uint32_t md_break_pc;     /* PC: hak instrukcji kończy przebieg Musashi (wstrzykiwanie) */
extern int      md_break_hit;

/* --- API ------------------------------------------------------------- */

void md_init(const uint8_t *rom, size_t rom_size);

/* Dostęp 68k do przestrzeni MD. 24-bit a przekazywany bez górnego bajtu. */
uint32_t md_read8(uint32_t a);
uint32_t md_read16(uint32_t a);
uint32_t md_read32(uint32_t a);
void md_write8(uint32_t a, uint32_t v);
void md_write16(uint32_t a, uint32_t v);
void md_write32(uint32_t a, uint32_t v);

/* Wywoływane raz na klatkę PAL (50 Hz) – realizuje VBlank:
   1. ustaw status bit 7, 2. jeśli reg1 bit 5 = vint_enable to IRQ L6.
   Powrót: 1 gdy wygenerowano IRQ, 0 wpp. */
int  md_vblank(void);

/* Zwolnienie flagi VBlank gdy CPU opuści handler (po pewnej liczbie cykli) */
void md_vblank_end(void);

/* Ustaw stan pada 1 z zewnątrz (SDL warstwa). */
void md_pad1_set(uint8_t up, uint8_t down, uint8_t left, uint8_t right,
                 uint8_t a, uint8_t b, uint8_t c, uint8_t start);
/* Pad 2 (gra na dwóch graczy, SoR2). */
void md_pad2_set(uint8_t up, uint8_t down, uint8_t left, uint8_t right,
                 uint8_t a, uint8_t b, uint8_t c, uint8_t start);

/* Render: paleta 64 kolorów w XRGB8888 + bufor pikseli 320×224 indeksowanych. */
void md_render_palette(uint32_t out[64]);
/* Tablica przekładu indeksów na wyjściu renderera (domyślnie identyczność).
   Amiga 8-bit CLUT: kolory 17-19 należą do wskaźnika Intuition → 16. */
extern uint8_t md_render_index_lut[64];
/* Sonda pomiarowa (NULL = brak): wołana po etapach 0=memset, 1=plan B,
   2=plan A, 3=sprite'y. Amiga: ReadEClock do podziału czasu klatki. */
extern void (*md_render_probe)(int stage);
void md_render_frame(uint8_t out[320 * 224]);

/* --- Stan VDP na linię i renderer wzorcowy linia po linii (Contra, 1.12.2026) ---
   Na początku każdej linii obrazu zapisywane są rejestry, VSRAM, CRAM i dwa słowa
   przewinięcia poziomego tej linii (z R13/R11). Renderer wzorcowy rysuje każdą
   linię z jej stanem (VRAM wspólna – z końca obrazu): efekty HBlank (przewijanie
   co linię, zmiany palety, rejestrów). Wynik RGB (paleta tej linii, cień /
   podświetlenie) i opcjonalnie indeksy: kolor 0..63 + 64 × tryb (1 cień, 2 podśw.). */
#define MD_LS_MAX 240
typedef struct {
    /* kolejność: najpierw pola czytane przez szybki renderer (32 B = 2 linie L1), potem reszta;
       240 B = 15 linii po 16 B (faza 4, 1.12.2026) */
    uint8_t regs[24];
    uint8_t hs[4];              /* przewinięcie poziome A (2 B), B (2 B) tej linii */
    uint8_t vsram[0x50];        /* pełne tylko przy przewijaniu co 2 kolumny (R11 bit 2), inaczej 4 B */
    uint8_t cram[0x80];         /* Amiga: tylko linia 0 (md_line_cram_all) */
    uint8_t pad[4];
} md_line_state_t;
void md_line_capture(md_line_state_t *ls, int line);
void md_render_pk_forget(const uint8_t *out);   /* nakładka narysowana w buforze klatki */
/* rgb: 320 × vis (może być NULL), idx: 320 × vis (może być NULL); ls[0..vis-1]
   albo NULL = bieżący stan dla wszystkich linii. Szerokość H32 = 256 (reszta tło). */
void md_render_frame_ref(uint32_t *rgb, uint8_t *idx, const md_line_state_t *ls, int vis);
uint32_t md_cram_rgb_sh(const uint8_t *cram, int idx);   /* idx 0..191 */

/* Symulacja HBlanku (md/hint_sim.c): handlery gry wykonywane interpreterem raz na
   linię z przerwaniem; ls (może być NULL) dostaje stan każdej linii. Zmienia md.vdp
   i RAM gry tak, jak zrobiłyby to prawdziwe przerwania. */
void md_hint_frame(md_line_state_t *ls, int vis);
/* Szybki renderer, droga linia po linii (md/vdp_lines.inc): wynik jak md_render_frame
   (indeksy po md_render_index_lut), 320 × 224; linie >= vis tłem. */
void md_render_frame_lines(uint8_t *out, const md_line_state_t *ls, int vis);
extern int md_render_h32fast;           /* H32 szybką drogą jako H40 bez okna (domyślnie 1) */
extern uint32_t md_stat_h32;
void md_h32_center(uint8_t *out, int vis, uint8_t bgpen);
extern int md_render_nosprites;          /* 1 = bez sprite'ów (porównanie planów) – też w vdp_ref.c */
extern uint32_t md_stat_lines_fast, md_stat_lines_slow;
extern int md_render_vcol;               /* kolumny planu A szybką drogą (NOVCOL = 0) */
extern uint32_t md_stat_vcol_frames, md_stat_vcol_uniform;
int md_lines_slow_reason(const md_line_state_t *ls, int vis);   /* 0 = szybka droga; bity: vdp_lines.inc */
extern uint32_t md_hint_unknown, md_hint_calls;
extern uint16_t md_hint_unknown_op;
/* Wzorcowy per-pixel 6-pass; do trybu check-render. */
void md_render_frame_slow(uint8_t out[320 * 224]);

#endif
