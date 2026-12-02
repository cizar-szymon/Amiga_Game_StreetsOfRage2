/* snd_paula.c – próbki + mikser + Paula (audio.device). Patrz snd_paula.h.
 *
 * Format .snd (snd_convert.py): "USND", flags u16 (bit0 stereo, bit1 pętla),
 * rate u16, samples u32, loop_start u32, potem dane 8-bit ze znakiem: kanał L,
 * (stereo) kanał R.
 *
 * Paula: dwa kanały (jeden lewy, jeden prawy), SND_BUFS buforów po SND_BUFLEN
 * bajtów w Chip RAM, każdy jako CMD_WRITE na oba kanały; zwrócony bufor jest
 * miksowany od nowa i wysyłany. Mikser: do SND_VOICES głosów, próbki 8-bit,
 * krok 16.16 (tempo d4: $100 = 1,0), głośność 0-127 (d3).
 */
#include "snd_paula.h"
#include <exec/exec.h>
#include <exec/memory.h>
#include <devices/audio.h>
#include <devices/ahi.h>
#include <proto/exec.h>
#include <clib/alib_protos.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SND_BUFS    3
#define SND_BUFLEN  440          /* 20 ms przy 22 030 Hz */
#define SND_VOICES  8
#define SND_MAX     256

typedef struct {
    int    set, id;
    int    stereo, has_loop;
    ULONG  samples, loop_start;
    BYTE  *data;                 /* L, potem R gdy stereo */
    ULONG  bytes;
    int    gain;                 /* 0..256: głośność względem najgłośniejszego nagrania */
    char  *path;                 /* Contra: muzyka wczytywana na żądanie (data == NULL do wczytania) */
    volatile ULONG used;         /* licznik użyć (zwalnianie najdawniej użytych utworów) */
} snd_sample_t;

typedef struct {
    volatile int active;
    const snd_sample_t *s;
    ULONG pos;                   /* próbka */
    ULONG frac;                  /* ułamek 0..65535 */
    ULONG step;                  /* 16.16 */
    int   vol;                   /* 0..127 */
    int   id;
    int   held;                  /* GEMS pauza (0C): głos wstrzymany, wraca po 0D */
} snd_voice_t;

static snd_sample_t g_samples[SND_MAX];
static int          g_nsamples = 0;
static snd_voice_t  g_voices[SND_VOICES];
ULONG snd_stat_play = 0, snd_stat_stop = 0, snd_stat_missing = 0, snd_stat_underrun = 0, snd_stat_ticks = 0;
ULONG snd_loaded_bytes = 0;
ULONG snd_stat_peak = 0, snd_stat_voiceblocks = 0, snd_stat_started = 0, snd_stat_open_err = 0;
int   snd_cur_set = 1;
UWORD snd_missing[32];
int   snd_missing_n = 0;

/* Komendy z kontekstu gry do tykacza (pierścień bez blokad: jeden pisarz,
   jeden czytelnik). */
typedef struct { UBYTE op; UBYTE id; UBYTE vol; UBYTE set; UWORD tempo; } snd_cmd_t;
enum { OP_PLAY = 1, OP_STOP = 2, OP_STOPALL = 3, OP_SET = 4, OP_ROTOR_ON = 5, OP_ROTOR_OFF = 6, OP_ROTOR_PP = 7,
       OP_PAUSEALL = 8, OP_RESUMEALL = 9, OP_FADE = 10, OP_STOPLOOPFX = 11 };
static int g_fade_left = 0;                    /* Contra $FA: wyciszanie wszystkich głosów (wywołania process_cmds) */

/* Wirnik: surowe komendy fn 10 na kanale F (tools/snd_rotor.py): 9F = włącz,
   8F = wyłącz, EF = wysokość pp ($43..$7F). Nagrania jako zestaw 9, id = pp,
   pętle tej samej długości; osobny głos poza SND_VOICES. */
#define ROTOR_SET snd_rotor_set
int   snd_rotor_set = 9;               /* 9 = wirnik z Mega Drive, 10 = prawdziwy (ROTOR=REAL) */
int   snd_rotor_vol = 400;            /* film YT: dźwięk w locie ok. 12 dB głośniej niż nasze nagranie */
ULONG snd_stat_rotor_on = 0, snd_stat_rotor_pp = 0;
static struct { int on, pp; const void *s, *s2; ULONG pos, frac; } g_rot;   /* s2: pełna moc (ROTOR=REAL) */
static int g_rot_pp_sent = -1;                 /* kontekst gry: ostatnio wysłane pp */
#define CMD_RING 64
static snd_cmd_t      g_cmd[CMD_RING];
static volatile ULONG g_cmd_w = 0, g_cmd_r = 0;

static void cmd_push(UBYTE op, UBYTE id, UBYTE vol, UWORD tempo)
{
    ULONG w = g_cmd_w;
    if (w - g_cmd_r >= CMD_RING) return;          /* pełny: zgub */
    snd_cmd_t *c = &g_cmd[w % CMD_RING];
    c->op = op; c->id = id; c->vol = vol; c->set = (UBYTE)snd_cur_set; c->tempo = tempo;
    g_cmd_w = w + 1;
}

/* ------------------------------------------------------------ wczytanie */
static int load_one_x(const char *path, snd_sample_t *s, int with_data)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    UBYTE h[20];
    if (fread(h, 1, 16, f) != 16) { fclose(f); return 0; }
    if (memcmp(h, "USN2", 4) == 0) {           /* +gain u16, pad u16 */
        if (fread(h + 16, 1, 4, f) != 4) { fclose(f); return 0; }
        s->gain = (h[16] << 8) | h[17];
    } else if (memcmp(h, "USND", 4) == 0) {
        s->gain = 256;
    } else { fclose(f); return 0; }
    s->stereo   = (h[5] & 1) != 0;
    s->has_loop = (h[5] & 2) != 0;
    s->samples  = ((ULONG)h[8] << 24) | ((ULONG)h[9] << 16) | ((ULONG)h[10] << 8) | h[11];
    s->loop_start = ((ULONG)h[12] << 24) | ((ULONG)h[13] << 16) | ((ULONG)h[14] << 8) | h[15];
    s->bytes = s->samples * (s->stereo ? 2 : 1);
    if (!with_data) { fclose(f); return 1; }
    BYTE *d = AllocMem(s->bytes + 4, MEMF_ANY | MEMF_PUBLIC);
    if (!d) { fclose(f); return 0; }
    ULONG got = fread(d, 1, s->bytes, f);
    fclose(f);
    if (got != s->bytes) { FreeMem(d, s->bytes + 4); return 0; }
    s->data = d;                               /* publikacja po wczytaniu całości */
    return 1;
}
static int load_one(const char *path, snd_sample_t *s) { return load_one_x(path, s, 1); }

/* --- Contra: muzyka na żądanie (1.12.2026) -----------------------------------
   Utwory (zestaw 1) to 3–10 MB każdy (razem ~120 MB) – w pamięci tylko nagłówek;
   dane wczytuje osobny proces przy pierwszym starcie utworu, w pamięci zostają
   najwyżej 2 utwory (bieżący i poprzedni). Mikser zaczyna utwór, gdy dane są gotowe. */
int snd_lazy_music = 1;                        /* opcja SNDPRELOAD = 0 (wszystko z góry) */
ULONG snd_stat_lazy_loads = 0, snd_stat_lazy_frees = 0, snd_stat_lazy_ms_max = 0;
static struct Task *g_ld_task = NULL;
static ULONG        g_ld_sig = 0;
static volatile int g_ld_req = -1, g_ld_quit = 0, g_ld_done = 1;
static snd_cmd_t    g_ld_play;                 /* odłożony start utworu */
static volatile int g_ld_play_on = 0;
static ULONG        g_ld_use = 0;
static int          g_ld_voice_busy(const snd_sample_t *x);
#include <dos/dostags.h>
#include <proto/dos.h>
static void loader_entry(void)
{
    BYTE sig = AllocSignal(-1);
    if (sig < 0) { g_ld_done = 1; return; }
    g_ld_sig = 1UL << sig;
    g_ld_task = FindTask(NULL);
    while (!g_ld_quit) {
        Wait(g_ld_sig);
        int i = g_ld_req;
        if (g_ld_quit) break;
        if (i < 0) continue;
        g_ld_req = -1;
        snd_sample_t *x = &g_samples[i];
        if (x->data) continue;
        /* zwolnij utwory poza 2 najświeższymi, które nie grają (Forbid: mikser ma wyższy
           priorytet, więc gdy ten proces działa, mikser czeka – nie jest w trakcie miksu) */
        for (;;) {
            int cnt = 0, oldest = -1;
            for (int k = 0; k < g_nsamples; k++)
                if (g_samples[k].path && g_samples[k].data) {
                    cnt++;
                    if (oldest < 0 || g_samples[k].used < g_samples[oldest].used) oldest = k;
                }
            if (cnt < 2 || oldest < 0) break;
            Forbid();
            int busy = g_ld_voice_busy(&g_samples[oldest]);
            BYTE *d = busy ? NULL : g_samples[oldest].data;
            if (d) g_samples[oldest].data = NULL;
            Permit();
            if (!d) break;
            FreeMem(d, g_samples[oldest].bytes + 4);
            snd_stat_lazy_frees++;
        }
        ULONG t0 = snd_stat_ticks;
        if (load_one_x(x->path, x, 1)) snd_stat_lazy_loads++;
        ULONG ms = (snd_stat_ticks - t0) * 20;
        if (ms > snd_stat_lazy_ms_max) snd_stat_lazy_ms_max = ms;
    }
    g_ld_task = NULL;
    FreeSignal(sig);
    g_ld_done = 1;
}
static void lazy_request(int i)
{
    g_ld_req = i;
    if (g_ld_task) Signal(g_ld_task, g_ld_sig);
}

int snd_load(const char *dir)
{
    char path[300];
    snprintf(path, sizeof path, "%s/index.txt", dir);
    FILE *idx = fopen(path, "r");
    if (!idx) return 0;
    char line[200];
    while (fgets(line, sizeof line, idx) && g_nsamples < SND_MAX) {
        int set, id, stereo; long loop; unsigned long samples; char name[64];
        if (sscanf(line, "%d %x %d %ld %lu %63s", &set, &id, &stereo, &loop, &samples, name) != 6) continue;
        snprintf(path, sizeof path, "%s/%s", dir, name);
        snd_sample_t *s = &g_samples[g_nsamples];
        memset(s, 0, sizeof *s);
        s->set = set; s->id = id;
        if (snd_lazy_music && set == 1) {               /* Contra: muzyka na żądanie */
            if (load_one_x(path, s, 0)) { s->path = strdup(path); if (s->path) g_nsamples++; }
        } else if (load_one(path, s)) { snd_loaded_bytes += s->bytes; g_nsamples++; }
    }
    fclose(idx);
    int lazy = 0;
    for (int i = 0; i < g_nsamples; i++) if (g_samples[i].path) lazy++;
    if (lazy) {
        g_ld_done = 0;
        if (!CreateNewProcTags(NP_Entry, (ULONG)loader_entry, NP_Name, (ULONG)"sor2-sndload",
                               NP_StackSize, 16384, NP_Priority, 0, TAG_DONE)) g_ld_done = 1;
        else while (!g_ld_task && !g_ld_done) Delay(1);
    }
    return g_nsamples;
}

void snd_free(void)
{
    if (!g_ld_done) {
        g_ld_quit = 1;
        while (!g_ld_done) { if (g_ld_task) Signal(g_ld_task, g_ld_sig); Delay(1); }
    }
    for (int i = 0; i < g_nsamples; i++) if (g_samples[i].path) { free(g_samples[i].path); g_samples[i].path = NULL; }
    for (int i = 0; i < g_nsamples; i++)
        if (g_samples[i].data) { FreeMem(g_samples[i].data, g_samples[i].bytes + 4); g_samples[i].data = NULL; }
    g_nsamples = 0;
}

static const snd_sample_t *find_sample(int set, int id)
{
    const snd_sample_t *other = NULL;
    if (set == 0) {                                /* RoboCop (GEMS): id jednoznaczne, zestaw 1 = muzyka */
        for (int i = 0; i < g_nsamples; i++) if (g_samples[i].id == id) return &g_samples[i];
        return NULL;
    }
    /* SoR2: zestawy 1 muzyka, 2 efekty, 3 głosy mają wspólne numery – tylko ten sam zestaw */
    for (int i = 0; i < g_nsamples; i++)
        if (g_samples[i].id == id && g_samples[i].set == set) return &g_samples[i];
    (void)other;
    return NULL;
}

/* ------------------------------------------------------------ API gry */
/* Spis wywołań (diagnostyka): fn 4 jako (zestaw, id), fn 10 jako surowa komenda;
   różne wartości z licznikiem i tyknięciem pierwszego wystąpienia. */
snd_call_t snd_calls[SND_CALLS_MAX];
int        snd_calls_n = 0;
static void call_note(UWORD fn, ULONG v)
{
    int k;
    for (k = 0; k < snd_calls_n; k++)
        if (snd_calls[k].fn == fn && snd_calls[k].v == v) { snd_calls[k].count++; return; }
    if (snd_calls_n < SND_CALLS_MAX) {
        snd_calls[k].fn = fn; snd_calls[k].v = v; snd_calls[k].count = 1;
        snd_calls[k].first = snd_stat_ticks; snd_calls_n++;
    }
}

/* SoR2 (2.12.2026): komenda sterownika Mucom-MD (jsr $40008, d0.w) – thunk z $40192.
   Sprawdzone na PC (US_CALLERS=0x40008, nagrywarka US_MREC, docs/PORTING.md):
   - $0000 pauza gry / przed nową sceną: stop i wstrzymanie (głosy zatrzymane, wracają po $0002);
   - $0002 wznowienie (koniec pauzy); $0001 / $0003 wyciszanie; $0004-$0006, $00E0+ – bez skutku;
   - $01NN muzyka NN (zestaw 1) – sterownik sam zatrzymuje wszystko, także wstrzymane;
   - $02NN głos NN (zestaw 3, próbki PCM z Z80);
   - $03NN / $04NN / $06NN / $07NN efekt NN z tablicy $429CE (zestaw 2; klasa = grupa kanałów).
   Wynik d0 = 0 (przyjęte), jak sterownik dla poprawnej komendy. */
ULONG us_snd_api_c(ULONG fn, ULONG d1, ULONG d2, ULONG d3, ULONG d4)
{
    (void)d1; (void)d2; (void)d3; (void)d4;
    UWORD c = (UWORD)(fn & 0xFFFF);
    UBYTE cls = (UBYTE)(c >> 8), n = (UBYTE)c;
    call_note(cls, n);
    switch (cls) {
    case 0x00:
        if (n == 0x00) cmd_push(OP_PAUSEALL, 0, 0, 0);
        else if (n == 0x02) cmd_push(OP_RESUMEALL, 0, 0, 0);
        else if (n == 0x01 || n == 0x03) cmd_push(OP_FADE, 0, 0, 0);
        break;
    case 0x01: snd_cur_set = 1; cmd_push(OP_PLAY, n, 0x7F, 0x100); snd_stat_play++; break;
    case 0x02: snd_cur_set = 3; cmd_push(OP_PLAY, n, 0x7F, 0x100); snd_stat_play++; break;
    case 0x03: case 0x04: case 0x06: case 0x07:
               snd_cur_set = 2; cmd_push(OP_PLAY, n, 0x7F, 0x100); snd_stat_play++; break;
    default: break;
    }
    return 0;
}

/* ------------------------------------------------------------ GEMS (RoboCop) */
/* Gra (biblioteka GEMS w ROM-ie, $1CA9xx) dopisuje komendy do bufora kołowego
   64 B w RAM-ie Z80 ($1B40) i przesuwa wskaźnik zapisu ($0036); każda komenda
   to FF <kod> <argumenty>. Na Amidze Z80 nie ma, a RAM Z80 to zwykła pamięć:
   tykacz czyta tu nowe bajty raz na tyknięcie (68k nie sprawdza wskaźnika
   odczytu Z80, więc nic więcej nie trzeba). Kody (port/pc, US_SNDLOG=2):
   0B + 12 B = inicjalizacja (banki), 10 nn = start sekwencji, 12 nn = stop,
   16 = stop wszystkiego, 0C / 0D = pauza / wznowienie wszystkiego. */
ULONG snd_stat_gems_cmds = 0, snd_stat_gems_unknown = 0;
static UBYTE g_gems_r = 0;                 /* nasz wskaźnik odczytu (0..63) */
static int   g_gems_state = 0;             /* 0 = czekam na FF, 1 = kod, 2 = argumenty */
static UBYTE g_gems_cmd = 0, g_gems_need = 0, g_gems_arg[16], g_gems_n = 0;
static int   g_gems_init = 0;

static void gems_exec(void)
{
    snd_stat_gems_cmds++;
    switch (g_gems_cmd) {
    case 0x10: snd_cur_set = 0;            /* zestaw 0 = wybór po samym id (GEMS) */
               cmd_push(OP_PLAY, g_gems_arg[0], 0x7F, 0x100); snd_stat_play++; break;
    case 0x12: cmd_push(OP_STOP, g_gems_arg[0], 0, 0); snd_stat_stop++; break;
    case 0x16: cmd_push(OP_STOPALL, 0, 0, 0); break;
    case 0x0C: cmd_push(OP_PAUSEALL, 0, 0, 0); break;
    case 0x0D: cmd_push(OP_RESUMEALL, 0, 0, 0); break;
    case 0x0B: break;
    default:   snd_stat_gems_unknown++; break;
    }
}

/* Contra (Konami, 1.12.2026): skrzynka komend Z80 $1E00. Gra ($A8098, co VBlank) wpisuje
   tam jeden bajt z kolejki, gdy skrzynka jest pusta; sterownik Z80 ją zeruje. Tu tykacz
   czyta i zeruje skrzynkę zamiast Z80. $01-$D9 = dźwięk / muzyka (nagranie kNN), $F4 pauza,
   $F5 wznowienie, $F1 / $F3 / $FA i inne $Fx = zatrzymanie wszystkiego (przejścia ekranów). */
ULONG snd_stat_konami_cmds = 0, snd_stat_konami_ctl = 0;
UBYTE snd_konami_last[16]; int snd_konami_last_n = 0;
void snd_konami_poll(volatile UBYTE *z80)
{
    if (!z80) return;
    UBYTE b = z80[0x1E00];
    if (!b) return;
    z80[0x1E00] = 0;
    snd_stat_konami_cmds++;
    snd_konami_last[snd_konami_last_n++ & 15] = b;
    snd_cur_set = 0;
    if (b <= 0xD9) { cmd_push(OP_PLAY, b, 0x7F, 0x100); snd_stat_play++; return; }
    snd_stat_konami_ctl++;
    /* znaczenie sprawdzone na PC (US_KSEQ, muzyka $BE): F1 cisza od razu, FA wyciszenie
       ok. 2,5 s, F4 pauza, F5 wznowienie; F2 / F3 muzyki nie zmieniają */
    if (b == 0xF4) cmd_push(OP_PAUSEALL, 0, 0, 0);
    else if (b == 0xF5) cmd_push(OP_RESUMEALL, 0, 0, 0);
    else if (b == 0xF1) cmd_push(OP_STOPALL, 0, 0, 0);
    else if (b == 0xFA) cmd_push(OP_FADE, 0, 0, 0);
}

/* Ranger X (2.12.2026): gra ($75A) zatrzymuje Z80 (BUSREQ) i wpisuje numer do $1FFF, parametr do
   $1FFE; sterownik Z80 zeruje $1FFF po odebraniu. Parametr nie zmienia nagrania (PC: $58 z $88 /
   $00 / $F0 – identyczne). Tu tykacz czyta i zeruje $1FFF zamiast Z80. $FF = cisza (pauza gry,
   przejścia ekranów), reszta = dźwięk / muzyka (nagranie kNN). */
void snd_sor2_poll(volatile UBYTE *z80)
{
    if (!z80) return;
    UBYTE b = z80[0x1FFF];
    if (!b) return;
    z80[0x1FFF] = 0;
    snd_stat_konami_cmds++;
    snd_konami_last[snd_konami_last_n++ & 15] = b;
    snd_cur_set = 0;
    /* sprawdzone na PC (US_KSEQ, 2.12.2026): $FF z parametrem $00 = cisza od razu (gra wysyła tylko z $00),
       $83 = cisza od razu, $FD = wyciszanie ok. 3,5 s, $54 = koniec zapętlonych efektów (niżej) */
    if (b == 0xFF || b == 0x83) { snd_stat_konami_ctl++; cmd_push(OP_STOPALL, 0, 0, 0); return; }
    if (b == 0xFD) { snd_stat_konami_ctl++; cmd_push(OP_FADE, 0, 0, 0); return; }
    /* $54: koniec zapętlonych efektów ($59 $5C $79 $7F; $55 gaśnie tylko od $FF) – PC 2.12.2026 */
    if (b == 0x54) { snd_stat_konami_ctl++; cmd_push(OP_STOPLOOPFX, 0, 0, 0); return; }
    /* efekty, które w sterowniku Z80 przerywają pętle (PC, tools/snd_loop_stops.sh, 2.12.2026):
       ciągły szum $55 gaśnie od $56 (gra: $58BC / $B05C, koniec sekwencji z $591C) i od $2A;
       ogony $59 / $5C od $2A, $57, $6F. Bez tego szum $55 grał do game over (zgłoszenie użytkownika). */
    if (b == 0x56 || b == 0x2A) cmd_push(OP_STOP, 0x55, 0, 0);
    if (b == 0x2A || b == 0x57 || b == 0x6F) { cmd_push(OP_STOP, 0x59, 0, 0); cmd_push(OP_STOP, 0x5C, 0, 0); }
    cmd_push(OP_PLAY, b, 0x7F, 0x100); snd_stat_play++;
}

void snd_gems_poll(const volatile UBYTE *z80)
{
    if (!z80) return;
    UBYTE w = z80[0x36] & 0x3F;
    if (!g_gems_init) { g_gems_init = 1; g_gems_r = 0; }
    while (g_gems_r != w) {
        UBYTE b = z80[0x1B40 + g_gems_r];
        g_gems_r = (UBYTE)((g_gems_r + 1) & 0x3F);
        if (b == 0xFF) { g_gems_state = 1; continue; }       /* FF zawsze zaczyna komendę */
        if (g_gems_state == 1) {
            g_gems_cmd = b; g_gems_n = 0;
            g_gems_need = b == 0x0B ? 12 : (b == 0x10 || b == 0x12) ? 1 : 0;
            if (b != 0x0B && b != 0x10 && b != 0x12 && b != 0x16 && b != 0x0C && b != 0x0D) g_gems_need = 0;
            g_gems_state = 2;
            if (g_gems_need == 0) { gems_exec(); g_gems_state = 0; }
            continue;
        }
        if (g_gems_state == 2) {
            if (g_gems_n < sizeof g_gems_arg) g_gems_arg[g_gems_n] = b;
            g_gems_n++;
            if (g_gems_n >= g_gems_need) { gems_exec(); g_gems_state = 0; }
        }
    }
}

/* ------------------------------------------------------------ mikser */
static void voice_start(const snd_cmd_t *c)
{
    const snd_sample_t *s = find_sample(c->set, c->id);
    if (!s || (c->set != 0 && s->set != c->set)) {    /* zestaw 0 (GEMS): wybór po samym id */
        /* zapamiętaj brakującą parę (zestaw, id) do logu */
        UWORD key = (UWORD)((c->set << 8) | c->id);
        int k;
        for (k = 0; k < snd_missing_n; k++) if (snd_missing[k] == key) break;
        if (k == snd_missing_n && snd_missing_n < 32) snd_missing[snd_missing_n++] = key;
    }
    if (!s) { snd_stat_missing++; return; }
    ((snd_sample_t *)s)->used = ++g_ld_use;
    if (g_fade_left && s->set == 1) {               /* nowy utwór w trakcie wyciszania: stary znika */
        for (int v = 0; v < SND_VOICES; v++) g_voices[v].active = 0;
        g_fade_left = 0;
    }
    if (!s->data) {                                /* utwór jeszcze nie wczytany: start po wczytaniu */
        if (s->path) { g_ld_play = *c; g_ld_play_on = 1; lazy_request((int)(s - g_samples)); }
        return;
    }
    int slot = -1;
    /* muzyka: jeden głos, zastępuje poprzednią. Urban Strike: id < $20; RoboCop
       (zestaw 0 w komendzie): nagranie z zestawu 1 w index.txt */
    int music = s->set == 1;                       /* SoR2: zestaw 1 = muzyka (głosy też mają id < $20) */
    if (c->set == 0)                               /* GEMS: ten sam id jeszcze gra – zacznij od nowa */
        for (int v = 0; v < SND_VOICES; v++) if (g_voices[v].active && g_voices[v].id == c->id) g_voices[v].active = 0;
    if (music) {
        for (int v = 0; v < SND_VOICES; v++)
            if (g_voices[v].active && g_voices[v].s->set == 1) g_voices[v].active = 0;
        /* SoR2: komenda muzyki zatrzymuje w sterowniku wszystko – także głosy wstrzymane przez $0000 */
        for (int v = 0; v < SND_VOICES; v++) g_voices[v].held = 0;
    }
    for (int v = 0; v < SND_VOICES; v++) if (!g_voices[v].active) { slot = v; break; }
    if (slot < 0) {                                /* brak: zastąp najstarszy efekt */
        for (int v = 0; v < SND_VOICES; v++)
            if (g_voices[v].s->set != 1) { slot = v; break; }
        if (slot < 0) return;
    }
    snd_voice_t *vc = &g_voices[slot];
    vc->s = s; vc->pos = 0; vc->frac = 0; vc->id = c->id; vc->held = 0;
    vc->vol = (c->vol ? c->vol : 0x7F) * s->gain;      /* 0..127×256 */
    vc->step = c->tempo ? ((ULONG)c->tempo << 8) : 0x10000;   /* $100 → 1.0 */
    vc->active = 1;
    snd_stat_started++;
}

static void process_cmds(void)
{
    if (g_fade_left > 0) {                         /* ok. 2,5 s przy ~50 wywołaniach na sekundę */
        for (int v = 0; v < SND_VOICES; v++)
            if (g_voices[v].active) g_voices[v].vol = g_voices[v].vol * (g_fade_left - 1) / g_fade_left;
        if (--g_fade_left == 0) for (int v = 0; v < SND_VOICES; v++) g_voices[v].active = 0;
    }
    if (g_ld_play_on) {                            /* odłożony utwór wczytany? */
        const snd_sample_t *ps = find_sample(g_ld_play.set, g_ld_play.id);
        if (!ps || !ps->path) g_ld_play_on = 0;
        else if (ps->data) { g_ld_play_on = 0; voice_start(&g_ld_play); }
    }
    while (g_cmd_r != g_cmd_w) {
        const snd_cmd_t *c = &g_cmd[g_cmd_r % CMD_RING];
        switch (c->op) {
        case OP_PLAY:    voice_start(c); break;
        case OP_STOP:    for (int v = 0; v < SND_VOICES; v++) if (g_voices[v].active && g_voices[v].id == c->id) g_voices[v].active = 0; break;
        case OP_STOPLOOPFX:
            for (int v = 0; v < SND_VOICES; v++)
                if (g_voices[v].active && g_voices[v].s->set == 2 && g_voices[v].s->has_loop && g_voices[v].id != 0x55)
                    g_voices[v].active = 0;
            break;
        case OP_FADE:    g_fade_left = 175; g_ld_play_on = 0; break;   /* Ranger X $FD: ok. 3,5 s */
        case OP_STOPALL: g_fade_left = 0; g_ld_play_on = 0; for (int v = 0; v < SND_VOICES; v++) { g_voices[v].active = 0; g_voices[v].held = 0; }
                         g_rot.on = 0; break;           /* reset sterownika MD wycisza też wirnik */
        case OP_ROTOR_ON:  g_rot.on = 1; g_rot.pos = 0; g_rot.frac = 0; snd_stat_rotor_on++;
                           if (!g_rot.pp) g_rot.pp = 0x43;
                           if (snd_rotor_set == 10) {   /* dwie długie pętle, mieszane w mikserze */
                               g_rot.s = find_sample(10, 1); g_rot.s2 = find_sample(10, 2);
                           } else g_rot.s = find_sample(ROTOR_SET, g_rot.pp);
                           break;
        case OP_ROTOR_OFF: g_rot.on = 0; break;
        case OP_PAUSEALL:  for (int v = 0; v < SND_VOICES; v++) if (g_voices[v].active) { g_voices[v].active = 0; g_voices[v].held = 1; } break;
        case OP_RESUMEALL: for (int v = 0; v < SND_VOICES; v++) if (g_voices[v].held) { g_voices[v].held = 0; g_voices[v].active = 1; } break;
        case OP_ROTOR_PP:  g_rot.pp = c->id; snd_stat_rotor_pp++;
                           if (snd_rotor_set != 10) {
                               const snd_sample_t *s = find_sample(ROTOR_SET, c->id); if (s) g_rot.s = s;
                           }
                           break;
        default: break;
        }
        g_cmd_r++;
    }
}

static LONG g_mixl[SND_BUFLEN], g_mixr[SND_BUFLEN], g_mixm[SND_BUFLEN];
ULONG snd_stat_mix_us = 0, snd_stat_mix_max_us = 0, snd_stat_mix_n = 0;

/* Dodanie odcinka próbki o kroku 1,0 (najczęstszy przypadek: tempo $100):
   bez ułamka i bez sprawdzania końca na każdej próbce. */
static void add_run(LONG *d, const BYTE *p, ULONG run, LONG vol)
{
    while (run >= 4) {
        d[0] += (p[0] * vol) >> 9; d[1] += (p[1] * vol) >> 9;
        d[2] += (p[2] * vol) >> 9; d[3] += (p[3] * vol) >> 9;
        d += 4; p += 4; run -= 4;
    }
    while (run--) *d++ += (*p++ * vol) >> 9;
}

/* Mikser 14-bitowy: próbka ±127 × vol (0..127×256) >> 9 → ±8128 dla pełnej
   głośności; suma głosów obcięta do ±8191 (14 bitów ze znakiem). Wyniki
   w g_mixl/g_mixr. Głosy mono (efekty, wirnik) liczone raz do g_mixm i dodane
   do obu kanałów na końcu (30.11.2026: wcześniej każdy efekt liczony 2×). */
volatile int snd_paused = 0;          /* pauza gry (P): cisza, głosy stoją */
static void mix_block14(int n)
{
    if (snd_paused) {
        memset(g_mixl, 0, n * sizeof(LONG));
        memset(g_mixr, 0, n * sizeof(LONG));
        return;
    }
    int any_mono = 0;
    memset(g_mixl, 0, n * sizeof(LONG));
    memset(g_mixr, 0, n * sizeof(LONG));
    memset(g_mixm, 0, n * sizeof(LONG));
    for (int v = 0; v < SND_VOICES; v++) {
        snd_voice_t *vc = &g_voices[v];
        if (!vc->active) continue;
        const snd_sample_t *s = vc->s;
        const int st = s->stereo;
        const BYTE *L = s->data, *R = st ? s->data + s->samples : s->data;
        LONG *dl = st ? g_mixl : g_mixm, *dr = g_mixr;
        if (!st) any_mono = 1;
        /* Pozycja: część całkowita k (próbki, do 2^32) + ułamek 16 bitów.
           Wcześniej 16.16 w jednym ULONG – przepełnienie po 65 536 próbkach
           (3 s), muzyka milkła (Amiga 1, 30.11.2026). */
        ULONG k = vc->pos, frac = vc->frac, step = vc->step, end = s->samples;
        LONG vol = vc->vol;
        if (step == 0x10000) {
            int i = 0;
            while (i < n) {
                if (k >= end) {
                    if (s->has_loop && end > s->loop_start) k = s->loop_start + (k - end) % (end - s->loop_start);
                    else { vc->active = 0; break; }
                }
                ULONG run = end - k;
                if (run > (ULONG)(n - i)) run = n - i;
                add_run(dl + i, L + k, run, vol);
                if (st) add_run(dr + i, R + k, run, vol);
                i += run; k += run;
            }
        } else {
            for (int i = 0; i < n; i++) {
                if (k >= end) {
                    if (s->has_loop && end > s->loop_start) k = s->loop_start + (k - end) % (end - s->loop_start);
                    else { vc->active = 0; break; }
                }
                dl[i] += (L[k] * vol) >> 9;
                if (st) dr[i] += (R[k] * vol) >> 9;
                frac += step;
                k += frac >> 16;
                frac &= 0xFFFF;
            }
        }
        vc->pos = k; vc->frac = frac;
        snd_stat_voiceblocks++;
    }
    if (g_rot.on && g_rot.s && g_rot.s2 && snd_rotor_set == 10 && snd_rotor_vol > 0) {
        /* Prawdziwy wirnik: dwie pętle 4 s (wolny lot / pełna moc) mieszane
           według pp ($43..$7F), ton podnoszony krokiem odtwarzania do +15 %.
           Płynnie, bez przełączania plików (krótkie pętle było słychać). */
        const snd_sample_t *a = (const snd_sample_t *)g_rot.s, *b = (const snd_sample_t *)g_rot.s2;
        ULONG end = a->samples < b->samples ? a->samples : b->samples;
        LONG w = (g_rot.pp - 0x43) * 256 / (0x7F - 0x43);
        if (w < 0) w = 0; if (w > 256) w = 256;
        LONG va = ((0x7F * a->gain * snd_rotor_vol) / 100) * (256 - w) >> 8;
        LONG vb = ((0x7F * b->gain * snd_rotor_vol) / 100) * w >> 8;
        ULONG step = 0x10000UL + (ULONG)(9830L * w / 256);      /* 1,0 .. 1,15 */
        ULONG k = g_rot.pos, frac = g_rot.frac;
        if (k >= end) k %= end;
        const BYTE *A = a->data, *B = b->data;
        for (int i = 0; i < n; i++) {
            g_mixm[i] += (A[k] * va + B[k] * vb) >> 9;
            frac += step;
            k += frac >> 16;
            frac &= 0xFFFF;
            if (k >= end) k -= end;
        }
        g_rot.pos = k; g_rot.frac = frac;
        any_mono = 1;
    } else if (g_rot.on && g_rot.s && snd_rotor_vol > 0) {        /* wirnik MD: pętla mono */
        const snd_sample_t *s = (const snd_sample_t *)g_rot.s;
        ULONG k = g_rot.pos, end = s->samples;
        if (k >= end) k %= end;                              /* inna długość po zmianie pp */
        LONG vol = (0x7F * s->gain * snd_rotor_vol) / 100;
        int i = 0;
        while (i < n) {
            ULONG run = end - k;
            if (run > (ULONG)(n - i)) run = n - i;
            add_run(g_mixm + i, s->data + k, run, vol);
            i += run; k += run;
            if (k >= end) k = 0;
        }
        g_rot.pos = k;
        any_mono = 1;
    }
    ULONG peak = snd_stat_peak;
    for (int i = 0; i < n; i++) {
        LONG l = g_mixl[i], r = g_mixr[i];
        if (any_mono) { LONG m = g_mixm[i]; l += m; r += m; }
        if (l > 8191) l = 8191; else if (l < -8192) l = -8192;
        if (r > 8191) r = 8191; else if (r < -8192) r = -8192;
        g_mixl[i] = l; g_mixr[i] = r;
        if (l < 0) l = -l;
        if ((ULONG)l > peak) peak = l;
    }
    snd_stat_peak = peak;
}

/* 8 bitów (AHI, audio.device): górne bity wyniku 14-bitowego. */
static void mix_block(BYTE *outl, BYTE *outr, int n)
{
    mix_block14(n);
    for (int i = 0; i < n; i++) { outl[i] = (BYTE)(g_mixl[i] >> 6); outr[i] = (BYTE)(g_mixr[i] >> 6); }
}

/* 14 bitów Pauli: kanał „hi” = bity 13..6 (głośność 64), kanał „lo” = bity
   5..0 jako 0..63 (głośność 1). Razem 64×hi + lo = wartość 14-bitowa. */
/* Składanie w Fast RAM i kopia długimi słowami do Chip RAM (bez cache, CI):
   4× mniej dostępów do wolnej szyny Chip niż zapis bajt po bajcie. */
static ULONG g_stage[4][SND_BUFLEN / 4];
static void copy_chip(BYTE *dst, const ULONG *src, int n)
{
    volatile ULONG *d = (volatile ULONG *)dst;
    for (int i = n / 4; i > 0; i--) *d++ = *src++;
}
static void mix_block_paula14(BYTE *lh, BYTE *ll, BYTE *rh, BYTE *rl, int n)
{
    mix_block14(n);
    UBYTE *slh = (UBYTE *)g_stage[0], *sll = (UBYTE *)g_stage[1];
    UBYTE *srh = (UBYTE *)g_stage[2], *srl = (UBYTE *)g_stage[3];
    for (int i = 0; i < n; i++) {
        LONG l = g_mixl[i], r = g_mixr[i];
        slh[i] = (UBYTE)(l >> 6); sll[i] = (UBYTE)(l & 63);
        srh[i] = (UBYTE)(r >> 6); srl[i] = (UBYTE)(r & 63);
    }
    copy_chip(lh, g_stage[0], n); copy_chip(ll, g_stage[1], n);
    copy_chip(rh, g_stage[2], n); copy_chip(rl, g_stage[3], n);
}

/* ------------------------------------------------ Paula: rejestry wprost ----
   Wzór: ZOD port/amiga/musik_ausgabe.c (z ADooma). audio.device tylko
   przydziela i blokuje 4 kanały (maska 0x0F, ADCMD_LOCK); dalej DMA Pauli i
   własny handler przerwania AUD0 (SetIntVector – AUD0-3 nie mają łańcucha
   serwerów). Kanały 0+3 lewy, 1+2 prawy, ta sama długość, więc wystarcza
   przerwanie jednego. Przerwanie przychodzi, gdy Paula załadowała wskaźnik
   bieżącego bufora – wtedy wpisujemy następny. Na Amidze 1 CMD_WRITE przez
   audio.device nie dawał dźwięku (bufory wracały, cisza), rejestry wprost tak
   jak w ZOD – do sprawdzenia przez użytkownika. */
#include <hardware/custom.h>
#include <hardware/intbits.h>
#include <hardware/dmabits.h>
extern struct Custom custom;

/* SNDDUMP: kopia lewego kanału wszystkiego, co poszło do Pauli (diagnostyka). */
BYTE *snd_dump_buf = NULL;
ULONG snd_dump_len = 0, snd_dump_max = 0;

#define PB_N 4
enum { PB_EMPTY = 0, PB_FILLED = 1, PB_BUSY = 2 };
/* 14 bitów: lewy = kanał 0 (hi, vol 64) + kanał 3 (lo, vol 1),
            prawy = kanał 1 (hi, vol 64) + kanał 2 (lo, vol 1). */
static BYTE  *pb_lh[PB_N], *pb_ll[PB_N], *pb_rh[PB_N], *pb_rl[PB_N];
static BYTE  *pb_silence = NULL;
static volatile UBYTE pb_state[PB_N];
static volatile int pb_playing = -1, pb_queued = -1, pb_last = PB_N - 1;
static int    pb_fill_next = 0;
static UWORD  pb_per = 161;
static struct Interrupt pb_int;
static struct Interrupt *pb_old_int = NULL;
static struct MsgPort *pd_port = NULL;
static struct IOAudio *pd_req = NULL;
static int    pd_open = 0, pb_int_set = 0;
static UBYTE  pd_mask[1] = { 0x0F };

static void pb_set_ch(int c, BYTE *p, UWORD vol)
{
    custom.aud[c].ac_ptr = (UWORD *)p; custom.aud[c].ac_len = SND_BUFLEN / 2;
    custom.aud[c].ac_per = pb_per;     custom.aud[c].ac_vol = vol;
}

static void pb_set_slot(int n)
{
    if (n < 0) { for (int c = 0; c < 4; c++) pb_set_ch(c, pb_silence, 0); return; }
    pb_set_ch(0, pb_lh[n], 64); pb_set_ch(3, pb_ll[n], 1);
    pb_set_ch(1, pb_rh[n], 64); pb_set_ch(2, pb_rl[n], 1);
}

/* Handler przerwania AUD0 (supervisor). Bufor „queued” właśnie zaczął grać. */
ULONG snd_stat_irq = 0, snd_stat_queued = 0;
static struct Task *volatile snd_wake_task = NULL;   /* proces dźwięku: budzony po każdym buforze */
static volatile ULONG snd_wake_mask = 0;
void snd_set_wake(struct Task *t, ULONG mask)
{
    Disable();
    snd_wake_task = t; snd_wake_mask = mask;
    Enable();
}
/* Diagnostyka przerw (30.11.2026): czy proces dźwięku zdążył się uruchomić
   od poprzedniego przerwania (spóźniony = system nie przełączał zadań), oraz
   tyknięcie tykacza przy każdej przerwie (do porównania z przestojami). */
volatile ULONG snd_irq_seq = 0, snd_proc_seen_seq = 0, snd_now_tick = 0;
ULONG snd_ur_late = 0, snd_ur_ontime = 0;
ULONG snd_ur_ring[32];
int   snd_ur_n = 0;
static void pb_handler(void)
{
    custom.intreq = INTF_AUD0;
    snd_stat_irq++;
    int proc_ran = (snd_proc_seen_seq == snd_irq_seq);   /* widział poprzednie przerwanie */
    snd_irq_seq++;
    if (snd_wake_task) Signal(snd_wake_task, snd_wake_mask);
    if (pb_playing >= 0) pb_state[pb_playing] = PB_EMPTY;
    pb_playing = pb_queued;
    int n = (pb_last + 1) % PB_N;
    if (pb_state[n] == PB_FILLED) {
        pb_state[n] = PB_BUSY;
        pb_set_slot(n);
        pb_queued = n; pb_last = n;
        snd_stat_queued++;
    } else {
        pb_set_slot(-1);
        pb_queued = -1;
        snd_stat_underrun++;
        if (proc_ran) snd_ur_ontime++; else snd_ur_late++;
        if (snd_ur_n < 32) snd_ur_ring[snd_ur_n++] = snd_now_tick;
    }
}

static int pd_paula_open(void)
{
    pd_port = CreateMsgPort();
    pd_req = pd_port ? (struct IOAudio *)CreateIORequest(pd_port, sizeof(struct IOAudio)) : NULL;
    if (!pd_req) return 0;
    pd_req->ioa_Request.io_Message.mn_Node.ln_Pri = 10;
    pd_req->ioa_AllocKey = 0;
    pd_req->ioa_Data = pd_mask;
    pd_req->ioa_Length = 1;
    if (OpenDevice((STRPTR)AUDIONAME, 0, (struct IORequest *)pd_req, 0)) return 0;
    pd_open = 1;
    pd_req->ioa_Request.io_Command = ADCMD_LOCK;
    pd_req->ioa_Request.io_Flags = IOF_QUICK;
    BeginIO((struct IORequest *)pd_req);

    pb_silence = AllocMem(SND_BUFLEN, MEMF_CHIP | MEMF_CLEAR);
    if (!pb_silence) return 0;
    for (int b = 0; b < PB_N; b++) {
        pb_lh[b] = AllocMem(SND_BUFLEN, MEMF_CHIP | MEMF_CLEAR);
        pb_ll[b] = AllocMem(SND_BUFLEN, MEMF_CHIP | MEMF_CLEAR);
        pb_rh[b] = AllocMem(SND_BUFLEN, MEMF_CHIP | MEMF_CLEAR);
        pb_rl[b] = AllocMem(SND_BUFLEN, MEMF_CHIP | MEMF_CLEAR);
        if (!pb_lh[b] || !pb_ll[b] || !pb_rh[b] || !pb_rl[b]) return 0;
        pb_state[b] = PB_FILLED;                /* cisza na start */
    }
    pb_playing = pb_queued = -1; pb_last = PB_N - 1; pb_fill_next = 0;

    custom.intena = INTF_AUD0 | INTF_AUD1 | INTF_AUD2 | INTF_AUD3;
    custom.intreq = INTF_AUD0 | INTF_AUD1 | INTF_AUD2 | INTF_AUD3;
    custom.adkcon = 0x00FF;                     /* bez modulacji */
    custom.dmacon = DMAF_AUDIO;                 /* DMA audio wył. */
    pb_int.is_Node.ln_Type = NT_INTERRUPT;
    pb_int.is_Node.ln_Pri = 0;
    pb_int.is_Node.ln_Name = (char *)"UrbanStrike Paula";
    pb_int.is_Data = NULL;
    pb_int.is_Code = (void (*)())pb_handler;
    pb_old_int = SetIntVector(INTB_AUD0, &pb_int);
    pb_int_set = 1;

    for (int k = 0; k < 4; k++) {
        custom.aud[k].ac_ptr = (UWORD *)pb_silence; custom.aud[k].ac_len = SND_BUFLEN / 2;
        custom.aud[k].ac_per = pb_per; custom.aud[k].ac_vol = 0;
    }
    Disable();
    custom.intena = INTF_SETCLR | INTF_AUD0;
    custom.dmacon = DMAF_SETCLR | DMAF_AUDIO;
    pb_handler();                               /* pierwszy bufor jak w ZOD/ADoom */
    Enable();
    return 1;
}

static void pd_paula_tick(void)
{
    process_cmds();
    int k = pb_fill_next;
    for (int i = 0; i < PB_N && pb_state[k] == PB_EMPTY; i++) {
        mix_block_paula14(pb_lh[k], pb_ll[k], pb_rh[k], pb_rl[k], SND_BUFLEN);
        if (snd_dump_buf && snd_dump_len + SND_BUFLEN <= snd_dump_max) {
            memcpy(snd_dump_buf + snd_dump_len, pb_lh[k], SND_BUFLEN);
            snd_dump_len += SND_BUFLEN;
        }
        /* Chip RAM jest w MMU bez cache (CI, sprawdzone 30.11.2026) – bez CacheClearE. */
        pb_state[k] = PB_FILLED;
        k = (k + 1) % PB_N;
    }
    pb_fill_next = k;
}

static void pd_paula_close(void)
{
    if (pb_int_set) {
        custom.intena = INTF_AUD0 | INTF_AUD1 | INTF_AUD2 | INTF_AUD3;
        custom.dmacon = DMAF_AUDIO;
        custom.intreq = INTF_AUD0 | INTF_AUD1 | INTF_AUD2 | INTF_AUD3;
        for (int k = 0; k < 4; k++) custom.aud[k].ac_vol = 0;
        SetIntVector(INTB_AUD0, pb_old_int);
        pb_int_set = 0;
    }
    if (pd_open) { CloseDevice((struct IORequest *)pd_req); pd_open = 0; }
    if (pd_req) { DeleteIORequest((struct IORequest *)pd_req); pd_req = NULL; }
    if (pd_port) { DeleteMsgPort(pd_port); pd_port = NULL; }
    for (int b = 0; b < PB_N; b++) {
        if (pb_lh[b]) { FreeMem(pb_lh[b], SND_BUFLEN); pb_lh[b] = NULL; }
        if (pb_ll[b]) { FreeMem(pb_ll[b], SND_BUFLEN); pb_ll[b] = NULL; }
        if (pb_rh[b]) { FreeMem(pb_rh[b], SND_BUFLEN); pb_rh[b] = NULL; }
        if (pb_rl[b]) { FreeMem(pb_rl[b], SND_BUFLEN); pb_rl[b] = NULL; }
    }
    if (pb_silence) { FreeMem(pb_silence, SND_BUFLEN); pb_silence = NULL; }
}

/* ------------------------------------------------------------ Paula */
static struct MsgPort *aud_port = NULL;
static struct IOAudio *aud_alloc = NULL;
static struct IOAudio *aud_io[SND_BUFS][2];
static BYTE  *aud_buf[SND_BUFS][2];
static UBYTE  aud_busy[SND_BUFS];
static int    g_paula_ok = 0;

static void paula_send(int b)
{
    for (int c = 0; c < 2; c++) {
        aud_io[b][c]->ioa_Request.io_Command = CMD_WRITE;
        aud_io[b][c]->ioa_Request.io_Flags = ADIOF_PERVOL;
        aud_io[b][c]->ioa_Data = (UBYTE *)aud_buf[b][c];
        aud_io[b][c]->ioa_Length = SND_BUFLEN;
        BeginIO((struct IORequest *)aud_io[b][c]);
    }
    aud_busy[b] = 2;
}

/* ------------------------------------------------------------ AHI ----
   Interfejs biblioteczny ahi.device (AHI_AllocAudio + SoundFunc), jak
   w działających portach (Settlers port/amiga_audio.c, Vastar, ZOD).
   Wcześniej CMD_WRITE z ahir_Link: w grze AHI oddał 2 bufory na starcie
   i potem żadnego (Amiga 2, 30.11.2026); w Settlers CMD_WRITE ze sterownikiem
   Warp grał z przerwą po każdym buforze. Dwa kanały (lewy w lewo, prawy
   w prawo – jeden kanał stereo gubił stronę w trybie Warp „HiFi 16 bit
   stereo”), każdy z pierścieniem AHI_RING dźwięków 16-bit mono. SoundFunc na
   każdym kanale kolejkuje następny dźwięk; lewy kanał liczy starty i budzi
   proces dźwięku, który wypełnia pierścień 2 dźwięki do przodu. */
int snd_use_ahi = 0;                       /* 0 Paula wprost (domyślnie), 1 AHI, 2 audio.device CMD_WRITE */
#include <utility/hooks.h>
#include <proto/ahi.h>
struct Library *AHIBase = NULL;
#define AHI_RING 4
static struct MsgPort    *ahi_port = NULL;
static struct AHIRequest *ahi_io = NULL;
static struct AHIAudioCtrl *ahi_ac = NULL;
static WORD              *ahi_buf[2 * AHI_RING];
static struct Task       *ahi_task = NULL;
static BYTE               ahi_sig = -1;
static volatile UWORD     ahi_pos[2];
static volatile ULONG     ahi_started = 0;
static ULONG              ahi_filled = 0;
static int                ahi_playing = 0;
static struct Hook        ahi_hook;
extern ULONG HookEntry();                   /* amiga.lib */

static ULONG ahi_sound_func(struct Hook *hook, struct AHIAudioCtrl *ac, struct AHISoundMessage *msg)
{
    UWORD ch = msg->ahism_Channel;
    (void)hook;
    if (ch > 1) return 0;
    UWORD pos = (UWORD)((ahi_pos[ch] + 1) % AHI_RING);
    ahi_pos[ch] = pos;
    AHI_SetSound(ch, (UWORD)(ch * AHI_RING + (pos + 1) % AHI_RING), 0, 0, ac, 0);
    if (ch == 0) {
        ahi_started++;
        if (ahi_task) Signal(ahi_task, 1UL << ahi_sig);
    }
    return 0;
}

/* Dźwięk s obu pierścieni z miksera (14 bitów → 16). */
static void ahi_fill(int s)
{
    mix_block14(SND_BUFLEN);
    WORD *l = ahi_buf[s], *r = ahi_buf[AHI_RING + s];
    for (int i = 0; i < SND_BUFLEN; i++) { l[i] = (WORD)(g_mixl[i] << 2); r[i] = (WORD)(g_mixr[i] << 2); }
    snd_stat_queued++;
}

static void ahi_close(void);
static int ahi_open(void)
{
    ahi_task = FindTask(NULL);
    ahi_sig = AllocSignal(-1);
    ahi_port = CreateMsgPort();
    if (ahi_sig < 0 || !ahi_port) return 0;
    ahi_io = (struct AHIRequest *)CreateIORequest(ahi_port, sizeof(struct AHIRequest));
    if (!ahi_io) return 0;
    ahi_io->ahir_Version = 4;
    if (OpenDevice((STRPTR)AHINAME, AHI_NO_UNIT, (struct IORequest *)ahi_io, 0)) {
        DeleteIORequest((struct IORequest *)ahi_io); ahi_io = NULL;
        return 0;
    }
    AHIBase = (struct Library *)ahi_io->ahir_Std.io_Device;
    for (int b = 0; b < 2 * AHI_RING; b++) {
        ahi_buf[b] = AllocMem(SND_BUFLEN * 2, MEMF_PUBLIC | MEMF_CLEAR);
        if (!ahi_buf[b]) return 0;
    }
    ahi_hook.h_Entry = (HOOKFUNC)HookEntry;
    ahi_hook.h_SubEntry = (HOOKFUNC)ahi_sound_func;
    ahi_hook.h_Data = NULL;
    ahi_ac = AHI_AllocAudio(AHIA_AudioID, AHI_DEFAULT_ID, AHIA_MixFreq, AHI_DEFAULT_FREQ,
                            AHIA_Channels, 2, AHIA_Sounds, 2 * AHI_RING,
                            AHIA_SoundFunc, (ULONG)&ahi_hook, TAG_DONE);
    if (!ahi_ac) return 0;
    for (int b = 0; b < 2 * AHI_RING; b++) {
        struct AHISampleInfo info;
        info.ahisi_Type = AHIST_M16S;
        info.ahisi_Address = ahi_buf[b];
        info.ahisi_Length = SND_BUFLEN;
        if (AHI_LoadSound((UWORD)b, AHIST_DYNAMICSAMPLE, &info, ahi_ac) != AHIE_OK) return 0;
    }
    /* dwa pierwsze dźwięki teraz; SoundFunc przyjdzie też dla pierwszego, więc
       pierścienie startują od ostatniej pozycji (zrobi z niej 0) */
    ahi_fill(0); ahi_fill(1);
    ahi_filled = 2;
    ahi_pos[0] = ahi_pos[1] = AHI_RING - 1;
    ahi_started = 0;
    if (AHI_ControlAudio(ahi_ac, AHIC_Play, TRUE, TAG_DONE) != AHIE_OK) return 0;
    ahi_playing = 1;
    AHI_Play(ahi_ac,
             AHIP_BeginChannel, 0UL, AHIP_Freq, 22030UL, AHIP_Vol, 0x10000UL, AHIP_Pan, 0UL,
             AHIP_Sound, 0UL, AHIP_EndChannel, 0UL,
             AHIP_BeginChannel, 1UL, AHIP_Freq, 22030UL, AHIP_Vol, 0x10000UL, AHIP_Pan, 0x10000UL,
             AHIP_Sound, (ULONG)AHI_RING, AHIP_EndChannel, 0UL,
             TAG_DONE);
    g_paula_ok = 2;
    return 1;
}

static void ahi_close(void)
{
    if (ahi_ac) {
        if (ahi_playing) AHI_ControlAudio(ahi_ac, AHIC_Play, FALSE, TAG_DONE);
        AHI_FreeAudio(ahi_ac); ahi_ac = NULL;
    }
    ahi_playing = 0;
    ahi_task = NULL;
    for (int b = 0; b < 2 * AHI_RING; b++)
        if (ahi_buf[b]) { FreeMem(ahi_buf[b], SND_BUFLEN * 2); ahi_buf[b] = NULL; }
    if (ahi_io) { CloseDevice((struct IORequest *)ahi_io); DeleteIORequest((struct IORequest *)ahi_io); ahi_io = NULL; }
    AHIBase = NULL;
    if (ahi_port) { DeleteMsgPort(ahi_port); ahi_port = NULL; }
    if (ahi_sig >= 0) { FreeSignal(ahi_sig); ahi_sig = -1; }
}


ULONG snd_stat_ahi_done = 0, snd_stat_ahi_first = 0, snd_stat_ahi_last = 0;   /* starty dźwięków AHI, tyknięcia */

/* Sygnał SoundFunc: proces dźwięku czeka też na niego. */
ULONG snd_wait_mask(void)
{
    return (g_paula_ok == 2 && ahi_sig >= 0) ? (1UL << ahi_sig) : 0;
}

static void ahi_tick(void)
{
    process_cmds();
    ULONG st = ahi_started;
    if (st != snd_stat_ahi_done) {
        snd_stat_ahi_done = st; snd_stat_ahi_last = snd_now_tick;
        if (!snd_stat_ahi_first) snd_stat_ahi_first = snd_now_tick + 1;
    }
    ULONG want = st + 2;                        /* 2 dźwięki przed grającym */
    if (want > ahi_filled + 1) snd_stat_underrun++;
    while (ahi_filled < want) { ahi_fill((int)(ahi_filled % AHI_RING)); ahi_filled++; }
}

int snd_paula_open(int pal)
{
    if (snd_use_ahi == 1) {
        if (ahi_open()) return 2;
        ahi_close();                           /* brak AHI: Paula */
    }
    if (snd_use_ahi != 2) {                    /* domyślnie: rejestry Pauli wprost */
        pb_per = (UWORD)((pal ? 3546895UL : 3579545UL) / 22030);
        if (pd_paula_open()) { g_paula_ok = 3; return 3; }
        pd_paula_close();
        return 0;
    }
    /* SNDOUT=AUDIODEV: CMD_WRITE przez audio.device */
    static UBYTE channels[] = { 3, 5, 10, 12 };    /* jeden lewy (0,3) + jeden prawy (1,2) */
    const ULONG clock = pal ? 3546895UL : 3579545UL;
    const ULONG period = (clock + 22030 - 1) / 22030;
    aud_port = CreateMsgPort();
    if (!aud_port) return 0;
    aud_alloc = (struct IOAudio *)CreateIORequest(aud_port, sizeof(struct IOAudio));
    if (!aud_alloc) return 0;
    aud_alloc->ioa_Request.io_Message.mn_Node.ln_Pri = 1;
    aud_alloc->ioa_Request.io_Flags = ADIOF_NOWAIT;
    aud_alloc->ioa_Data = channels;
    aud_alloc->ioa_Length = sizeof channels;
    if (OpenDevice((STRPTR)AUDIONAME, 0, (struct IORequest *)aud_alloc, 0)) {
        DeleteIORequest((struct IORequest *)aud_alloc); aud_alloc = NULL;
        return 0;
    }
    ULONG units = (ULONG)aud_alloc->ioa_Request.io_Unit;
    for (int b = 0; b < SND_BUFS; b++) {
        for (int c = 0; c < 2; c++) {
            aud_buf[b][c] = AllocMem(SND_BUFLEN, MEMF_CHIP | MEMF_CLEAR);
            struct IOAudio *io = AllocMem(sizeof *io, MEMF_PUBLIC);
            if (!aud_buf[b][c] || !io) return 0;
            *io = *aud_alloc;
            io->ioa_Request.io_Unit = (struct Unit *)(units & (c ? 0x06 : 0x09));
            io->ioa_Period = (UWORD)period;
            io->ioa_Volume = 64;
            io->ioa_Cycles = 1;
            aud_io[b][c] = io;
        }
    }
    for (int b = 0; b < SND_BUFS; b++) paula_send(b);   /* cisza na start */
    g_paula_ok = 1;
    return 1;
}

void snd_tick(void)
{
    if (!g_paula_ok) return;
    snd_stat_ticks++;
    if (g_paula_ok == 2) { ahi_tick(); return; }
    if (g_paula_ok == 3) { pd_paula_tick(); return; }
    struct IOAudio *io;
    while ((io = (struct IOAudio *)GetMsg(aud_port)))
        for (int b = 0; b < SND_BUFS; b++)
            for (int c = 0; c < 2; c++)
                if (aud_io[b][c] == io && aud_busy[b]) aud_busy[b]--;
    int all_free = 1;
    for (int b = 0; b < SND_BUFS; b++) if (aud_busy[b]) all_free = 0;
    if (all_free) snd_stat_underrun++;
    process_cmds();
    for (int b = 0; b < SND_BUFS; b++) {
        if (aud_busy[b]) continue;
        mix_block(aud_buf[b][0], aud_buf[b][1], SND_BUFLEN);
        paula_send(b);
    }
}

void snd_paula_close(void)
{
    if (g_paula_ok == 2) { ahi_close(); g_paula_ok = 0; return; }
    if (g_paula_ok == 3) { pd_paula_close(); g_paula_ok = 0; return; }
    for (int b = 0; b < SND_BUFS; b++)
        for (int c = 0; c < 2; c++)
            if (aud_io[b][c]) {
                if (aud_busy[b]) { AbortIO((struct IORequest *)aud_io[b][c]); WaitIO((struct IORequest *)aud_io[b][c]); }
                FreeMem(aud_io[b][c], sizeof(struct IOAudio)); aud_io[b][c] = NULL;
            }
    if (aud_alloc) { CloseDevice((struct IORequest *)aud_alloc); DeleteIORequest((struct IORequest *)aud_alloc); aud_alloc = NULL; }
    for (int b = 0; b < SND_BUFS; b++)
        for (int c = 0; c < 2; c++)
            if (aud_buf[b][c]) { FreeMem(aud_buf[b][c], SND_BUFLEN); aud_buf[b][c] = NULL; }
    if (aud_port) { DeleteMsgPort(aud_port); aud_port = NULL; }
    g_paula_ok = 0;
}

/* Contra: czy któryś głos gra tę próbkę (proces ładujący, pod Forbid). */
static int g_ld_voice_busy(const snd_sample_t *x)
{
    for (int v = 0; v < SND_VOICES; v++) if (g_voices[v].active && g_voices[v].s == x) return 1;
    return 0;
}
