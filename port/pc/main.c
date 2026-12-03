/* RoboCop vs Terminator – PC mini-emulator wzorcowy (z Urban Strike).
 *
 * Wczytuje ROM gracza, uruchamia go w Musashi pod oryginalnymi adresami Mega Drive.
 * Warstwa md/ udaje sprzęt MD; obraz jeszcze nie jest rysowany (to 2.1c).
 *
 * Teraz dodane w 2.1b: pełna warstwa md/ (VDP, pady, Z80 stub, VBlank co 20 ms).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>


#include "m68k.h"
#include "../../md/md.h"
#include "md_audio.h"

/* Tor dźwięku (US_AUDIO=1 albo US_WAV=plik): Z80 + YM2612 + PSG przeplatane
   z 68k co ~1 linię obrazu (490 cykli 68k). */
static int g_audio_on = 0;
#define CYCLES_PER_LINE 490
/* Z dźwiękiem 68k w kawałkach po ~70 cykli: BUSREQ (68k zabiera Z80 szynę na
   kilkadziesiąt cykli w każdej klatce) zatrzymuje Z80 tylko na tyle, ile
   naprawdę trwa, a nie na całą linię. */
static int s_line_done = 0;                /* cykle 68k wykonane w bieżącej linii (licznik H) */
static int line_cycle_fn(void) { return s_line_done + m68k_cycles_run(); }
static int run68k(int cycles)
{
    if (!g_audio_on) { int d = m68k_execute(cycles); s_line_done += d; return d; }
    int total = 0;
    while (cycles > 0) {
        int chunk = cycles < 70 ? cycles : 70;
        int done = m68k_execute(chunk);
        if (done <= 0) break;
        s_line_done += done;
        md_audio_run(done);
        total += done; cycles -= done;
        if (md_break_hit) break;
    }
    return total;
}

#define ROM_MAX 0x200000u
#define SCR_W 320
#define SCR_H 224

/* Zapis klatki do BMP 24-bit – do weryfikacji renderera bez okna. */
static int dump_bmp(const char *path, const uint8_t *indexed, const uint32_t *palette)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 1;
    int w = SCR_W, h = SCR_H;
    int row = (w * 3 + 3) & ~3;
    int pix_size = row * h;
    int size = 54 + pix_size;
    uint8_t hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    hdr[2] = size & 0xFF; hdr[3] = (size >> 8) & 0xFF; hdr[4] = (size >> 16) & 0xFF; hdr[5] = (size >> 24) & 0xFF;
    hdr[10] = 54;
    hdr[14] = 40;
    hdr[18] = w & 0xFF; hdr[19] = (w >> 8) & 0xFF;
    hdr[22] = h & 0xFF; hdr[23] = (h >> 8) & 0xFF;
    hdr[26] = 1;
    hdr[28] = 24;
    hdr[34] = pix_size & 0xFF; hdr[35] = (pix_size >> 8) & 0xFF; hdr[36] = (pix_size >> 16) & 0xFF;
    fwrite(hdr, 1, 54, f);
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) {
            uint32_t c = palette[indexed[y * w + x] & 0x3F];
            uint8_t px[3] = { (uint8_t)(c & 0xFF), (uint8_t)((c >> 8) & 0xFF), (uint8_t)((c >> 16) & 0xFF) };
            fwrite(px, 1, 3, f);
        }
        uint8_t pad[3] = {0, 0, 0};
        int pad_n = row - w * 3;
        if (pad_n > 0) fwrite(pad, 1, pad_n, f);
    }
    fclose(f);
    return 0;
}

static uint8_t rom[ROM_MAX];
static size_t  rom_size = 0;

/* US_RWATCH=lo-hi (hex): kto spoza sterownika dźwięku ($40000-$43FFF) czyta ten obszar (SoR2: stan Mucom-MD $FFA000+) */
extern uint32_t md_cur_pc;
static uint32_t g_rw_lo = 1, g_rw_hi = 0, g_rw_pc[32], g_rw_addr[32], g_rw_cnt[32]; static int g_rw_n;
static inline void rw_note(unsigned int a)
{
    a &= 0xFFFFFF;
    if (a < g_rw_lo || a > g_rw_hi || (md_cur_pc >= 0x40000 && md_cur_pc < 0x44000)) return;
    for (int i = 0; i < g_rw_n; i++) if (g_rw_pc[i] == md_cur_pc) { g_rw_cnt[i]++; return; }
    if (g_rw_n < 32) { g_rw_pc[g_rw_n] = md_cur_pc; g_rw_addr[g_rw_n] = a; g_rw_cnt[g_rw_n++] = 1; }
}
/* US_IOHIST=1 (SoR2 faza 4, 2.12.2026): dostępy 68k do sprzętu MD ($A00000-$DFFFFF) według PC
   instrukcji, bez sterownika dźwięku ($40000-$43FFF, na Amidze wyłączony) – na Amidze każdy taki
   dostęp to pułapka MMU (bus error). Wynik na końcu: najczęstsze miejsca na klatkę. */
static int g_ioh_on = -1;
static uint32_t g_ioh_pc[512], g_ioh_addr[512], g_ioh_cnt[512]; static int g_ioh_n; static uint32_t g_ioh_total;
static inline void io_note(unsigned int a)
{
    if (g_ioh_on <= 0) { if (g_ioh_on < 0) g_ioh_on = getenv("US_IOHIST") ? 1 : 0; if (!g_ioh_on) return; }
    a &= 0xFFFFFF;
    if (a < 0xA00000 || a >= 0xE00000 || (md_cur_pc >= 0x40000 && md_cur_pc < 0x44000)) return;
    g_ioh_total++;
    for (int i = 0; i < g_ioh_n; i++) if (g_ioh_pc[i] == md_cur_pc) { g_ioh_cnt[i]++; return; }
    if (g_ioh_n < 512) { g_ioh_pc[g_ioh_n] = md_cur_pc; g_ioh_addr[g_ioh_n] = a; g_ioh_cnt[g_ioh_n++] = 1; }
}
void io_hist_print(uint64_t frames)
{
    if (g_ioh_on <= 0 || !frames) return;
    printf("[iohist] dostępów do sprzętu %u, na klatkę %.1f, miejsc %d" "\n", g_ioh_total, (double)g_ioh_total / frames, g_ioh_n);
    for (int k = 0; k < 40; k++) {
        int b = -1;
        for (int i = 0; i < g_ioh_n; i++) if (g_ioh_cnt[i] && (b < 0 || g_ioh_cnt[i] > g_ioh_cnt[b])) b = i;
        if (b < 0) break;
        printf("[iohist] PC $%06X adres $%06X: %u (%.2f na klatkę)" "\n", g_ioh_pc[b], g_ioh_addr[b], g_ioh_cnt[b], (double)g_ioh_cnt[b] / frames);
        g_ioh_cnt[b] = 0;
    }
}
unsigned int m68k_read_memory_8(unsigned int a)  { rw_note(a); io_note(a); return md_read8(a); }
unsigned int m68k_read_memory_16(unsigned int a) { rw_note(a); io_note(a); return md_read16(a); }
unsigned int m68k_read_memory_32(unsigned int a) { rw_note(a); io_note(a); return md_read32(a); }
unsigned int m68k_read_disassembler_8(unsigned int a)  { return md_read8(a); }
unsigned int m68k_read_disassembler_16(unsigned int a) { return md_read16(a); }
unsigned int m68k_read_disassembler_32(unsigned int a) { return md_read32(a); }

void m68k_write_memory_8(unsigned int a, unsigned int v)  { io_note(a); md_write8(a, v); }
void m68k_write_memory_16(unsigned int a, unsigned int v) { io_note(a); md_write16(a, v); }
void m68k_write_memory_32(unsigned int a, unsigned int v) { io_note(a); md_write32(a, v); }

/* Potwierdzenie przerwania: VDP kasuje oczekujące VINT/HINT (bez tego Musashi
   trzyma poziom 6 na zawsze, a Contra obniża maskę w środku VBlanku). */
static void irq_update(void)
{
    m68k_set_irq(md.vint_pending && (md.vdp.regs[1] & 0x20) ? 6 :
                 md.hint_pending && (md.vdp.regs[0] & 0x10) ? 4 : 0);
}
int m68k_irq_ack(int level)
{
    if (level == 6) md.vint_pending = 0;
    else if (level == 4) md.hint_pending = 0;
    irq_update();
    return M68K_INT_ACK_AUTOVECTOR;
}

static int load_rom(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 1; }
    rom_size = fread(rom, 1, ROM_MAX, f);
    fclose(f);
    printf("[rom] %zu bajtów z %s\n", rom_size, path);
    return 0;
}


/* --- Model linii: stan VDP na linię, zrzuty wzorcowe, statystyka efektów ------ */
static md_line_state_t g_ls[MD_LS_MAX];
static uint32_t g_hint_cnt_frame = 0;      /* przerwania HBlank w tej klatce */
static int g_shot_every = 0;
static const char *g_ref_dir = NULL;       /* US_REFSHOTS=katalog: zrzuty wzorcowe (PNG-y robi skrypt) */
/* Statystyka efektów w trakcie klatki: [0..23] rejestr różny od linii 0, 24 VSRAM,
   25 CRAM, 26 przewinięcie A, 27 przewinięcie B; liczba klatek i pierwsza klatka. */
static uint32_t g_fx_frames[28], g_fx_first[28];
static uint32_t g_hint_frames = 0, g_hint_total = 0;
static uint32_t g_slow_frames = 0, g_all_frames = 0, g_slow_why[6]; static uint8_t g_slow_r[24];
static uint32_t g_vscol_frames = 0, g_hsmode[4], g_sh_frames = 0, g_h32_frames = 0;
static uint32_t g_hint_vec_seen[16]; static int g_hint_vec_n = 0;

static void dump_bmp_rgb(const char *path, const uint32_t *rgb, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (!f) return;
    int row = (w * 3 + 3) & ~3, pix = row * h, size = 54 + pix;
    uint8_t hdr[54] = {0};
    hdr[0] = 'B'; hdr[1] = 'M';
    hdr[2] = size & 0xFF; hdr[3] = (size >> 8) & 0xFF; hdr[4] = (size >> 16) & 0xFF;
    hdr[10] = 54; hdr[14] = 40;
    hdr[18] = w & 0xFF; hdr[19] = (w >> 8) & 0xFF; hdr[22] = h & 0xFF; hdr[23] = (h >> 8) & 0xFF;
    hdr[26] = 1; hdr[28] = 24;
    fwrite(hdr, 1, 54, f);
    for (int y = h - 1; y >= 0; y--) {
        for (int x = 0; x < w; x++) {
            uint32_t c = rgb[y * w + x];
            uint8_t px[3] = { (uint8_t)c, (uint8_t)(c >> 8), (uint8_t)(c >> 16) };
            fwrite(px, 1, 3, f);
        }
        for (int k = w * 3; k < row; k++) fputc(0, f);
    }
    fclose(f);
}


/* US_CHECK_LINES=1: szybka droga linia po linii (md_render_frame_lines) porównana
   z rendererem wzorcowym linia po linii – bez sprite'ów (plany, okno, przewijanie
   na linię) i ze sprite'ami (różnice reguł sprite'ów: limity na linię, warstwa). */
uint32_t g_cl_hibit_px;
static uint64_t g_cl_px, g_cl_diff_planes, g_cl_diff_spr; static uint32_t g_cl_frames, g_cl_bad, g_cl_first = 0xFFFFFFFF;
static uint32_t g_dbg_rgb[320 * 240];
extern uint32_t md_ref_masked_lines;
static void checklines(uint64_t f, int vis)
{
    static uint8_t a[320 * 240], b[320 * 240];
    { extern int md_render_pkeep; static int once = 0; if (!once) { once = 1; if (getenv("US_NOPKEEP")) md_render_pkeep = 0; if (getenv("US_HIBIT")) { extern int md_render_hibit; md_render_hibit = 1; } if (getenv("US_NOVCOL")) md_render_vcol = 0; if (getenv("US_NOCUSKIP")) { extern int md_render_cuskip; md_render_cuskip = 0; } } }
    for (int pass = 0; pass < 2; pass++) {
        md_render_nosprites = pass == 0;
        md_render_frame_lines(a, g_ls, vis);
        md_render_frame_ref(NULL, b, g_ls, vis);
        int d = 0;
        for (int i = 0; i < 320 * vis; i++) d += (a[i] & 0x7F) != (b[i] & 63);
        { extern uint32_t g_cl_hibit_px; for (int i = 0; i < 320 * vis; i++) g_cl_hibit_px += a[i] >> 7; }
        if (pass == 0) {
            g_cl_px += 320 * vis; g_cl_diff_planes += d; g_cl_frames++;
            if (d) { g_cl_bad++; if (g_cl_first == 0xFFFFFFFF) {
                g_cl_first = (uint32_t)f;
                for (int i = 0; i < 320 * vis; i++) if ((a[i] & 0x7F) != (b[i] & 63)) {
                    printf("[checklines] klatka %llu: pierwsza różnica (%d,%d) szybki %d wzorzec %d\n", (unsigned long long)f, i % 320, i / 320, a[i], b[i]);
                    break; } } }
        } else {
            g_cl_diff_spr += d;
            static int shown = 0;
            if (d && shown < 8) {
                shown++;
                int miny = 999, maxy = -1, n = 0;
                for (int i = 0; i < 320 * vis; i++) if ((a[i] & 0x7F) != (b[i] & 63)) { int yy = i / 320; if (yy < miny) miny = yy; if (yy > maxy) maxy = yy; n++; }
                printf("[checklines] sprite'y: klatka %llu, %d px, linie %d-%d\n", (unsigned long long)f, n, miny, maxy);
                if (shown == 1) {
                    md_render_frame_ref(g_dbg_rgb, NULL, g_ls, vis);
                    dump_bmp_rgb("build/cl_ref.bmp", g_dbg_rgb, 320, vis);
                    uint32_t pal[64]; md_render_palette(pal);
                    for (int i = 0; i < 320 * vis; i++) g_dbg_rgb[i] = pal[a[i] & 63];
                    dump_bmp_rgb("build/cl_fast.bmp", g_dbg_rgb, 320, vis);
                }
            }
        }
    }
    md_render_nosprites = 0;
}

static void hintcheck_compare(uint64_t f, int vis);

/* US_CALLERS=0xADR: kto woła procedurę ADR (adres powrotu ze stosu przy wejściu), w oknach
   po 100 klatek – rozpoznanie ekranu po miejscu czekania na klatkę (Ranger X: $B532). */
static uint32_t g_callers_pc = 0;
static uint64_t g_callers_frame = 0;
static uint32_t g_cl_ret[16], g_cl_cnt[16];
static int g_cl_n = 0;
/* US_SNDCMD=1: komendy dźwięku Ranger X – wejście do $75A (d0.b → Z80 $1FFF, d1.b → $1FFE) */
static int g_sndcmd = 0;
static uint64_t g_frame_now = 0;
static uint32_t g_sc_cnt[256];
static void callers_cb(unsigned int pc)
{
    if (g_sndcmd && pc == 0x75A) {
        unsigned d0 = m68k_get_reg(NULL, M68K_REG_D0) & 0xFF, d1 = m68k_get_reg(NULL, M68K_REG_D1) & 0xFF;
        uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
        uint32_t ret = ((uint32_t)md_read16(sp) << 16) | md_read16(sp + 2);
        if (g_sc_cnt[d0]++ < 3 || g_sndcmd > 1)
            printf("[sndcmd] f=%llu d0=%02X d1=%02X z $%06X\n", (unsigned long long)g_frame_now, d0, d1, (unsigned)ret);
    }
    if (pc != g_callers_pc) return;
    uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
    uint32_t ret = ((uint32_t)md_read16(sp) << 16) | md_read16(sp + 2);
    ret = (ret & 0xFFFFFF) | ((m68k_get_reg(NULL, M68K_REG_D1) & 0xFF) << 24);   /* starszy bajt = d1 (SoR2 $1A18) */
    if (g_callers_pc == 0x40008) {           /* SoR2: komenda sterownika Mucom-MD (d0.w) – pełny log */
        printf("[sndapi] f=%llu d0=%08X d1=%08X z $%06X\n", (unsigned long long)g_frame_now,
               (unsigned)m68k_get_reg(NULL, M68K_REG_D0), (unsigned)m68k_get_reg(NULL, M68K_REG_D1),
               (unsigned)(ret & 0xFFFFFF));
        return;
    }
    for (int i = 0; i < g_cl_n; i++) if (g_cl_ret[i] == ret) { g_cl_cnt[i]++; return; }
    if (g_cl_n < 16) { g_cl_ret[g_cl_n] = ret; g_cl_cnt[g_cl_n++] = 1; }
}
static void callers_flush(uint64_t f)
{
    if (!g_callers_pc || f % 100 != 99) return;
    printf("[callers] %05llu:", (unsigned long long)(f - 99));
    for (int i = 0; i < g_cl_n; i++) printf(" %06X×%u", (unsigned)g_cl_ret[i], (unsigned)g_cl_cnt[i]);
    printf("\n");
    g_cl_n = 0;
    (void)g_callers_frame;
}
static void frame_end_hook(uint64_t f, int vis)
{
    hintcheck_compare(f, vis);
    if (getenv("US_CHECK_LINES")) checklines(f, vis);
    const md_line_state_t *l0 = &g_ls[0];
    int any[28] = {0};
    for (int y = 1; y < vis; y++) {
        const md_line_state_t *l = &g_ls[y];
        for (int k = 0; k < 24; k++) if (l->regs[k] != l0->regs[k]) any[k] = 1;
        if (memcmp(l->vsram, l0->vsram, 0x50)) any[24] = 1;
        if (memcmp(l->cram, l0->cram, 0x80)) any[25] = 1;
        if (memcmp(l->hs, l0->hs, 2)) any[26] = 1;
        if (memcmp(l->hs + 2, l0->hs + 2, 2)) any[27] = 1;
    }
    for (int k = 0; k < 28; k++) if (any[k]) { if (!g_fx_frames[k]) g_fx_first[k] = (uint32_t)f; g_fx_frames[k]++; }
    if (any[1] && getenv("US_R1DIAG")) {      /* Ranger X: gdzie i jak zmienia się R1 w trakcie klatki */
        static int shown = 0;
        if (shown++ < 40) {
            printf("[r1] f=%llu:", (unsigned long long)f);
            uint8_t prev = l0->regs[1]; printf(" 0:%02X", prev);
            for (int y = 1; y < vis; y++) if (g_ls[y].regs[1] != prev) { prev = g_ls[y].regs[1]; printf(" %d:%02X", y, prev); }
            printf("\n");
        }
    }
    {   /* pasy linii o tym samym przewinięciu (A i B, poziomo i pionowo) */
        static uint64_t runs_sum = 0, runs_frames = 0; static int runs_max = 0, runs_hist[8];
        int runs = 1;
        for (int y = 1; y < vis; y++)
            if (memcmp(g_ls[y].hs, g_ls[y - 1].hs, 4) || memcmp(g_ls[y].vsram, g_ls[y - 1].vsram, 4)) runs++;
        runs_sum += runs; runs_frames++; if (runs > runs_max) runs_max = runs;
        runs_hist[runs <= 1 ? 0 : runs <= 4 ? 1 : runs <= 16 ? 2 : runs <= 32 ? 3 : runs <= 64 ? 4 : runs <= 128 ? 5 : 6]++;
        if ((f % 2000) == 1999) printf("[runs] pasy: średnio %.1f, maks %d; rozkład 1/≤4/≤16/≤32/≤64/≤128/więcej: %d %d %d %d %d %d %d\n",
            (double)runs_sum / runs_frames, runs_max, runs_hist[0], runs_hist[1], runs_hist[2], runs_hist[3], runs_hist[4], runs_hist[5], runs_hist[6]);
    }
    if (g_hint_cnt_frame) {
        g_hint_frames++; g_hint_total += g_hint_cnt_frame;
        /* adres handlera HBlank (wektor $70 → zwykle jmp w RAM; zapamiętaj cel) */
        uint32_t v = md_read32(0x70);
        uint32_t tgt = v;
        if (md_read16(v) == 0x4EF9) tgt = md_read32(v + 2);
        int k; for (k = 0; k < g_hint_vec_n; k++) if (g_hint_vec_seen[k] == tgt) break;
        if (k == g_hint_vec_n && g_hint_vec_n < 16) {
            g_hint_vec_seen[g_hint_vec_n++] = tgt;
            printf("[hint] klatka %llu: nowy handler HBlank $%06X (R10=%02X)\n", (unsigned long long)f, tgt, md.vdp.regs[10]);
        }
    }
    g_hint_cnt_frame = 0;
    if (l0->regs[11] & 4) g_vscol_frames++;
    g_hsmode[l0->regs[11] & 3]++;
    if (l0->regs[12] & 8) g_sh_frames++;
    {   /* drogą wzorcową (lines_slow) poszłaby ta klatka na Amidze? powód i odcinki klatek */
        int m = md_lines_slow_reason(g_ls, vis);
        static int prev_m = 0; static uint64_t seg0 = 0;
        if (m) { g_slow_frames++; for (int b = 0; b < 6; b++) if (m >> b & 1) g_slow_why[b]++; }
        if (m != prev_m) {
            if (prev_m) printf("[slowpath] klatki %llu-%llu (%llu): powód %02X R1=%02X R11=%02X R12=%02X R17=%02X R18=%02X\n",
                (unsigned long long)seg0, (unsigned long long)f - 1, (unsigned long long)(f - seg0), prev_m,
                g_slow_r[1], g_slow_r[11], g_slow_r[12], g_slow_r[17], g_slow_r[18]);
            prev_m = m; seg0 = f;
        }
        if (m) memcpy(g_slow_r, l0->regs, 24);
        g_all_frames++;
        if (m & 4) {   /* kolumny: który plan ma różne przewinięcie pionowe w kolumnach (VSRAM: A, B na przemian) */
            static uint32_t va, vb, vab; int a = 0, b = 0;
            for (int y = 0; y < vis && !(a && b); y++)
                for (int c = 1; c < 20; c++) {
                    const uint8_t *v = g_ls[y].vsram;
                    if (((v[c * 4] << 8 | v[c * 4 + 1]) & 0x3FF) != ((v[0] << 8 | v[1]) & 0x3FF)) a = 1;
                    if (((v[c * 4 + 2] << 8 | v[c * 4 + 3]) & 0x3FF) != ((v[2] << 8 | v[3]) & 0x3FF)) b = 1;
                }
            va += a && !b; vb += b && !a; vab += a && b;
            if (f % 200 == 0) printf("[vcol] f=%llu kolumny różne: tylko A %u, tylko B %u, A i B %u\n", (unsigned long long)f, va, vb, vab);
        }
    }
    if (!(l0->regs[12] & 0x81)) g_h32_frames++;

    if (g_shot_every > 0 && (f % (uint64_t)g_shot_every) == 0) {
        static uint32_t rgb[320 * MD_LS_MAX];
        char sp[96];
        md_render_frame_ref(rgb, NULL, g_ls, vis);
        snprintf(sp, sizeof sp, "%s/f%05llu.bmp", g_ref_dir ? g_ref_dir : "build/shots", (unsigned long long)f);
        dump_bmp_rgb(sp, rgb, 320, vis);
    }
}


/* US_HINTCHECK=1: symulacja HBlanku (md/hint_sim.c) uruchamiana na kopii stanu przy
   $46E (koniec części VDP handlera VBlank – tu na Amidze będzie migawka obrazu)
   i porównana ze stanem linii z prawdziwego przebiegu (model linii) w następnej klatce. */
static md_line_state_t g_ls_sim[MD_LS_MAX];
static int g_sim_ready = 0;
static uint32_t g_hc_frames = 0, g_hc_bad = 0, g_hc_first = 0;
extern void (*md_insn_cb)(unsigned int pc);
static void hintcheck_cb(unsigned int pc)
{
    /* US_HINTCHECK=1: migawka przy $46E; =2: przy pierwszym wejściu do pętli czekania $3E6 po $46E */
    static int armed = 0, mode = -1;
    if (mode < 0) mode = atoi(getenv("US_HINTCHECK"));
    if (mode == 3) {
        /* US_HINTCHECK=3: stan linii z $468 (symulacja HBlanku) renderowany z VRAM przy $468
           i z VRAM przy wejściu do pętli czekania $3E6 (jak na Amidze) – różnice pikseli */
        static md_line_state_t ls3[MD_LS_MAX];
        static uint8_t vram468[0x10000], ia[320 * 224], ib[320 * 224];
        static int vis3 = 224;
        static uint32_t frames3 = 0, bad3 = 0; static uint64_t px3 = 0;
        if (pc == 0x468) {
            static md_vdp_t bk; static uint8_t bkram[0x10000];
            memcpy(&bk, &md.vdp, sizeof bk); memcpy(bkram, md.ram, 0x10000);
            vis3 = (md.vdp.regs[1] & 0x08) ? 240 : 224;
            md_hint_frame(ls3, vis3);
            memcpy(&md.vdp, &bk, sizeof bk); memcpy(md.ram, bkram, 0x10000);
            memcpy(vram468, md.vdp.vram, 0x10000);
            armed = 1; return;
        }
        if (pc != 0x3E6 || !armed) return;
        armed = 0;
        md_render_frame_lines(ib, ls3, vis3);                 /* VRAM teraz (po logice) */
        static uint8_t cur[0x10000];
        memcpy(cur, md.vdp.vram, 0x10000); memcpy(md.vdp.vram, vram468, 0x10000);
        md_render_frame_lines(ia, ls3, vis3);                 /* VRAM z $468 */
        memcpy(md.vdp.vram, cur, 0x10000);
        int d = 0; for (int i = 0; i < 320 * 224; i++) d += ia[i] != ib[i];
        frames3++; px3 += (uint64_t)d; if (d) bad3++;
        if ((frames3 % 2000) == 0 || (d && bad3 <= 5))
            printf("[hintcheck3] klatek %u, z różnicą %u, pikseli %llu (ostatnia %d) f=%llu\n", frames3, bad3,
                   (unsigned long long)px3, d, (unsigned long long)md.frame_count);
        return;
    }
    if (mode == 2) {
        if (pc == 0x46E) { armed = 1; return; }
        if (pc != 0x3E6 || !armed) return;
        armed = 0;
    } else if (pc != 0x46E) return;
    static md_vdp_t bk_vdp;
    static uint8_t bk_ram[0x10000];
    memcpy(&bk_vdp, &md.vdp, sizeof bk_vdp);
    memcpy(bk_ram, md.ram, 0x10000);
    int vis = (md.vdp.regs[1] & 0x08) ? 240 : 224;
    md_hint_frame(g_ls_sim, vis);
    memcpy(&md.vdp, &bk_vdp, sizeof bk_vdp);
    memcpy(md.ram, bk_ram, 0x10000);
    g_sim_ready = 1;
}
static void hintcheck_compare(uint64_t f, int vis)
{
    if (!g_sim_ready) return;
    g_sim_ready = 0;
    g_hc_frames++;
    for (int y = 0; y < vis; y++) {
        const md_line_state_t *a = &g_ls[y], *b = &g_ls_sim[y];
        const char *what = NULL;
        if (memcmp(a->vsram, b->vsram, 0x50)) what = "VSRAM";
        else if (memcmp(a->hs, b->hs, 4)) what = "HS";
        else if (memcmp(a->cram, b->cram, 0x80)) what = "CRAM";
        else { for (int k = 0; k < 24; k++) if (k != 15 && a->regs[k] != b->regs[k]) { what = "REG"; break; } }
        if (what) {
            if (!g_hc_bad || g_hc_bad < 10)
                printf("[hintcheck] klatka %llu linia %d: różnica %s (vs0 %02X%02X/%02X%02X sim %02X%02X/%02X%02X R10 %02X/%02X)\n",
                       (unsigned long long)f, y, what, a->vsram[0], a->vsram[1], a->vsram[2], a->vsram[3],
                       b->vsram[0], b->vsram[1], b->vsram[2], b->vsram[3], a->regs[10], b->regs[10]);
            if (y > 0) {
                static int shown = 0;
                if (shown++ < 10) {
                    printf("[hintcheck] (linia > 0) klatka %llu linia %d %s:", (unsigned long long)f, y, what);
                    for (int k = y - 2; k <= y + 2 && k < vis; k++)
                        printf(" [%d] %02X%02X/%02X%02X sim %02X%02X/%02X%02X", k, g_ls[k].vsram[0], g_ls[k].vsram[1],
                               g_ls[k].vsram[2], g_ls[k].vsram[3], g_ls_sim[k].vsram[0], g_ls_sim[k].vsram[1],
                               g_ls_sim[k].vsram[2], g_ls_sim[k].vsram[3]);
                    printf(" RAM F604=%04X\n", (unsigned)md_read16(0xFFF604));
                }
            }
            if (!g_hc_bad) g_hc_first = (uint32_t)f;
            g_hc_bad++;
            break;
        }
    }
}

static void fx_report(void)
{
    static const char *nm[28] = { "R0","R1","R2","R3","R4","R5","R6","R7","R8","R9","R10","R11","R12","R13",
        "R14","R15","R16","R17","R18","R19","R20","R21","R22","R23","VSRAM","CRAM","HS-A","HS-B" };
    if (g_hc_frames) printf("[hintcheck] klatek %u, z różnicą %u (pierwsza %u); handler: wywołań %u, nieznanych rozkazów %u (ostatni %04X)\n", g_hc_frames, g_hc_bad, g_hc_first, md_hint_calls, md_hint_unknown, md_hint_unknown_op);
    { extern uint32_t md_dma_fills; printf("[vdp] wypełnień VRAM przez DMA: %u\n", md_dma_fills); }
    io_hist_print(g_cl_frames ? g_cl_frames : 1);
    { extern uint32_t md_stat_pk_direct, md_stat_pk_fill, md_stat_pk_copy, md_stat_pk_rest, md_stat_pk_chunks;
      if (g_cl_frames) printf("[pk] pikseli z bitem 7 (plany wysokie): %u\n", g_cl_hibit_px);
      if (g_cl_frames) printf("[pk] wprost %u, wypełnienie %u, kopia %u, przywrócenie %u (pól %u)\n", md_stat_pk_direct, md_stat_pk_fill, md_stat_pk_copy, md_stat_pk_rest, md_stat_pk_chunks);
        { extern uint32_t md_stat_cu_skip, md_stat_cu_run; if (g_cl_frames) printf("[cu] aktualizacja planu pominięta %u, wykonana %u\n", md_stat_cu_skip, md_stat_cu_run); } }
    if (g_cl_frames) printf("[checklines] linii z maskowaniem sprite'ów (X = 0): %u\n", md_ref_masked_lines);
    if (g_cl_frames) printf("[checklines] klatek %u, bez sprite'ow: różnych pikseli %llu / %llu w %u klatkach (pierwsza %d); ze sprite'ami: %llu; szybkie/wzorcowe klatki %u/%u\n", g_cl_frames, (unsigned long long)g_cl_diff_planes, (unsigned long long)g_cl_px, g_cl_bad, (int)g_cl_first, (unsigned long long)g_cl_diff_spr, md_stat_lines_fast, md_stat_lines_slow);
    printf("[vcol] szybką drogą: klatek z różnymi kolumnami A %u, kolumny równe %u\n", md_stat_vcol_frames, md_stat_vcol_uniform);
    printf("[slowpath] klatek %u, drogą wzorcową %u (struktura %u, H32 %u, VS co 2 kol. %u, cień %u, obraz wył. %u, okno w kol. %u)\n",
           g_all_frames, g_slow_frames, g_slow_why[0], g_slow_why[1], g_slow_why[2], g_slow_why[3], g_slow_why[4], g_slow_why[5]);
    printf("[fx] efekty w trakcie klatki (klatek, pierwsza):");
    for (int k = 0; k < 28; k++) if (g_fx_frames[k] && !(k >= 19 && k <= 23) && k != 15)
        printf(" %s=%u@%u", nm[k], g_fx_frames[k], g_fx_first[k]);
    printf("\n[fx] HBlank: klatek %u, przerwań %u; VS co 2 kol.: %u; HS tryb 0/1/2/3: %u/%u/%u/%u; cień: %u; H32: %u; odczyty HV: %u\n",
           g_hint_frames, g_hint_total, g_vscol_frames, g_hsmode[0], g_hsmode[1], g_hsmode[2], g_hsmode[3],
           g_sh_frames, g_h32_frames, md.hv_reads);
    { extern uint32_t md_hv_pc[32][2];
    {   extern uint32_t md_gap_addr[32], md_gap_pc[32], md_gap_n_hits; extern uint8_t md_gap_w[32]; extern int md_gap_n;
        printf("[gap] dostępów poza ROM i sprzętem MD: %u\n", (unsigned)md_gap_n_hits);
        { extern uint32_t md_ramexec_n, md_ramexec_pc[16]; extern int md_ramexec_used;
          printf("[ramexec] instrukcji spoza ROM-u: %u\n", (unsigned)md_ramexec_n);
          { extern uint32_t md_ww_pc[16], md_ww_cnt[16]; extern int md_ww_used;
            for (int k = 0; k < md_ww_used; k++) printf("[wwatch] zapis z PC=$%06X x%u\n", (unsigned)md_ww_pc[k], (unsigned)md_ww_cnt[k]); }
          for (int k = 0; k < md_ramexec_used; k++) printf("[ramexec] PC=$%06X\n", (unsigned)md_ramexec_pc[k]); }
        for (int k = 0; k < md_gap_n; k++) printf("[gap] %s $%06X z PC=$%06X\n", md_gap_w[k] ? "zapis" : "odczyt", (unsigned)md_gap_addr[k], (unsigned)md_gap_pc[k]); }
      for (int i = 0; i < 32 && md_hv_pc[i][1]; i++) printf("[hv] PC=%06X odczytów %u\n", (unsigned)md_hv_pc[i][0], (unsigned)md_hv_pc[i][1]); }
}

/* Mega Drive PAL: 50 Hz, 7.67 MHz CPU, czyli 7_670_453 / 50 ≈ 153_409 cykli na klatkę */
/* NTSC (US_NTSC=1): 7 670 453 / 60 ≈ 127 841 cykli na klatkę. */
static int g_cycles_per_frame = 152010;   /* PAL: 7 600 489 Hz / 50 */
#define CYCLES_PER_FRAME g_cycles_per_frame

/* Prosty skrypt wejść: lista "frame:button+/-" oddzielona spacjami z argv.
   Przyciski: up down left right a b c start. */
typedef struct { uint64_t frame; int btn; int down; } input_evt_t;
static input_evt_t events[65536];
static int event_count = 0;
static uint8_t pad[16];  /* [0]up [1]down [2]left [3]right [4]a [5]b [6]c [7]start; [8..15] pad 2 */

static int parse_button(const char *name)
{
    if (!strcmp(name,"up")) return 0;
    if (!strcmp(name,"down")) return 1;
    if (!strcmp(name,"left")) return 2;
    if (!strcmp(name,"right")) return 3;
    if (!strcmp(name,"a")) return 4;
    if (!strcmp(name,"b")) return 5;
    if (!strcmp(name,"c")) return 6;
    if (!strcmp(name,"start")) return 7;
    if (name[0] == '2' && name[1]) { int b = parse_button(name + 1); return b >= 0 && b < 8 ? b + 8 : -1; }   /* pad 2: 2up, 2start... */
    return -1;
}

static void parse_script(const char *s)
{
    char buf[256];
    int bi = 0;
    for (const char *p = s; ; p++) {
        if (*p == ' ' || *p == 0) {
            if (bi > 0) {
                buf[bi] = 0;
                char *colon = strchr(buf, ':');
                char *sign = buf + strlen(buf) - 1;
                if (colon && (*sign == '+' || *sign == '-')) {
                    int is_down = (*sign == '+') ? 1 : 0;
                    *colon = 0; *sign = 0;
                    int btn = parse_button(colon + 1);
                    if (btn >= 0 && event_count < 65536) {
                        events[event_count].frame = strtoull(buf, NULL, 0);
                        events[event_count].btn = btn;
                        events[event_count].down = is_down;
                        event_count++;
                    }
                }
                bi = 0;
            }
            if (*p == 0) break;
        } else if (bi < (int)sizeof(buf) - 1) {
            buf[bi++] = *p;
        }
    }
}

/* Wstrzykiwanie wywołań API dźwięku gry (nagrywanie próbek):
   US_INJECT="frame:fn:d1[:d2:d3:d4] frame:fn:d1 ..." – na początku klatki
   wykonujemy synchronicznie `jsr $1135A` z podanymi rejestrami (reszta
   rejestrów zachowana), gra tego nie widzi. Domyślne d2/d3/d4 jak w grze
   dla fn 4: $FFFF, $7F, $100. */
typedef struct { uint64_t frame; uint32_t fn, d1, d2, d3, d4; } inject_t;
static inject_t injects[16384];
static int inject_count = 0;

static void parse_inject(const char *s)
{
    char buf[128]; int bi = 0;
    for (const char *p = s; ; p++) {
        if (*p == ' ' || *p == ',' || *p == 0) {
            if (bi > 0 && inject_count < 16384) {
                buf[bi] = 0;
                inject_t *in = &injects[inject_count];
                in->d2 = 0xFFFF; in->d3 = 0x7F; in->d4 = 0x100; in->d1 = 0;
                char *tok = strtok(buf, ":"); int k = 0;
                while (tok) {
                    uint32_t v = (uint32_t)strtoul(tok, NULL, 16);
                    switch (k) { case 0: in->frame = strtoull(tok, NULL, 10); break;
                                 case 1: in->fn = (uint32_t)strtoul(tok, NULL, 10); break; case 2: in->d1 = v; break;
                                 case 3: in->d2 = v; break; case 4: in->d3 = v; break;
                                 case 5: in->d4 = v; break; }
                    k++; tok = strtok(NULL, ":");
                }
                if (k >= 2) inject_count++;
                bi = 0;
            }
            if (*p == 0) break;
        } else if (bi < (int)sizeof(buf) - 1) buf[bi++] = *p;
    }
}

static void inject_call(const inject_t *in)
{
    static const int regs[] = { M68K_REG_D0, M68K_REG_D1, M68K_REG_D2, M68K_REG_D3, M68K_REG_D4,
        M68K_REG_D5, M68K_REG_D6, M68K_REG_D7, M68K_REG_A0, M68K_REG_A1, M68K_REG_A2, M68K_REG_A3,
        M68K_REG_A4, M68K_REG_A5, M68K_REG_A6 };
    uint32_t saved[15];
    for (int i = 0; i < 15; i++) saved[i] = m68k_get_reg(NULL, regs[i]);
    uint32_t sr = m68k_get_reg(NULL, M68K_REG_SR);
    uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC);
    uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
    /* Adres powrotu = `nop` w ROM ($9AA6); hak instrukcji zatrzymuje Musashi
       przed nim (md_break_pc), nop wykonuje się raz bez skutków. */
    const uint32_t ret = 0x9AA6;
    sp -= 4; m68k_write_memory_32(sp, ret); m68k_set_reg(M68K_REG_SP, sp);
    m68k_set_reg(M68K_REG_D0, in->fn); m68k_set_reg(M68K_REG_D1, in->d1);
    m68k_set_reg(M68K_REG_D2, in->d2); m68k_set_reg(M68K_REG_D3, in->d3);
    m68k_set_reg(M68K_REG_D4, in->d4);
    m68k_set_reg(M68K_REG_PC, 0x1135A);
    md_break_pc = ret; md_break_hit = 0;
    int budget = 2000000;
    while (budget > 0 && !md_break_hit) { int d = run68k(200); if (d <= 0) break; budget -= d; }
    md_break_pc = 0;
    uint32_t rc = m68k_get_reg(NULL, M68K_REG_D0) & 0xFFFF;
    printf("[inject] f=%llu fn=%u d1=%X d2=%X d3=%X d4=%X -> rc=%u%s PC=$%X\n", (unsigned long long)in->frame,
           in->fn, in->d1, in->d2, in->d3, in->d4, rc, budget <= 0 ? " (LIMIT CYKLI!)" : "",
           m68k_get_reg(NULL, M68K_REG_PC));
    for (int i = 0; i < 15; i++) m68k_set_reg(regs[i], saved[i]);
    m68k_set_reg(M68K_REG_SR, sr);
    m68k_set_reg(M68K_REG_PC, pc);
}

/* --- Nagrania sekwencji GEMS (RoboCop, 1.12.2026) -------------------------
   US_GEMSREC=katalog [US_GEMSREC_IDS=00-54] [US_GEMSREC_MAX=sekundy]: po 120
   klatkach gry (GEMS zainicjowany komendą FF 0B w klatce 1) 68k stoi, a do bufora
   komend Z80 ($1B40, wskaźnik zapisu $36) wpisujemy FF 16 (stop wszystkiego),
   potem FF 10 nn (start sekwencji nn). Z80 + YM2612 + PSG grają same; WAV do
   ciszy (1,5 s poniżej progu) albo limitu. Nagrania są własnością Virgin – tylko
   w private/. */
/* --- Nagrania komend sterownika Konami (Contra, 1.12.2026) -----------------
   US_KREC=katalog [US_KREC_IDS=01-D9] [US_KREC_MAX=s] [US_KREC_STOP=F1]: po klatce
   400 (sterownik Z80 wgrany w klatce 149) 68k stoi; do skrzynki Z80 $1E00 wpisujemy
   komendę stopu, czekamy 0,5 s, potem numer dźwięku; WAV do ciszy albo limitu.
   Nagrania są własnością Konami – tylko w private/. */
static void gems_run_frame(void);
/* Ranger X (2.12.2026): skrzynka Z80 $1FFF = numer (d0 z $75A), $1FFE = parametr (d1).
   Parametr: US_KREC_PARAM (hex, domyślnie 80) albo „numer.parametr” w US_KSEQ. */
static unsigned g_krec_param = 0x80;
static uint32_t g_krec_busy = 0;           /* ile razy skrzynka nie opustoszała */
static void krec_send(uint8_t b)
{
    int k;
    for (k = 0; k < 120 && md.z80_mem[0x1FFF]; k++) gems_run_frame();   /* Z80 zdejmuje poprzednią */
    if (k == 120) g_krec_busy++;
    md.z80_mem[0x1FFE] = (uint8_t)g_krec_param;
    md.z80_mem[0x1FFF] = b;
}

/* US_KSEQ="BE@0,F1@180" (klatki): jedna sekwencja komend do US_KSEQ_WAV, 10 s – badanie
   komend sterujących sterownika Konami. */
static void konami_seq(void)
{
    char buf[256]; strncpy(buf, getenv("US_KSEQ"), sizeof buf - 1); buf[sizeof buf - 1] = 0;
    unsigned cmd[16], at[16]; int n = 0;
    for (char *t = strtok(buf, ","); t && n < 16; t = strtok(NULL, ",")) {
        unsigned pr = 0x80;
        if (sscanf(t, "%x.%x@%u", &cmd[n], &pr, &at[n]) == 3) { cmd[n] |= pr << 8; n++; }
        else if (sscanf(t, "%x@%u", &cmd[n], &at[n]) == 2) { cmd[n] |= 0x80u << 8; n++; }
    }
    if (md_audio_wav_open(getenv("US_KSEQ_WAV"))) return;
    for (unsigned f = 0; f < 600; f++) {
        for (int i = 0; i < n; i++) if (at[i] == f) { g_krec_param = cmd[i] >> 8; krec_send((uint8_t)cmd[i]); }
        if (f % 30 == 0) printf("[kseq] f=%u skrzynka %02X %02X\n", f, md.z80_mem[0x1FFF], md.z80_mem[0x1FFE]);
        md_audio_wmin = 0x7FFFFFFF; md_audio_wmax = -0x7FFFFFFF;
        gems_run_frame();
        if (f % 30 == 0) printf("[kseq] f=%u rozpiętość %d\n", f, md_audio_wmax - md_audio_wmin);
    }
    md_audio_wav_close();
}

static void konami_record(void)
{
    if (getenv("US_KSEQ")) { konami_seq(); return; }
    const char *dir = getenv("US_KREC");
    int maxs = getenv("US_KREC_MAX") ? atoi(getenv("US_KREC_MAX")) : 200;
    unsigned id0 = 1, id1 = 0xD9, stop = 0xF1;
    if (getenv("US_KREC_PARAM")) g_krec_param = (unsigned)strtoul(getenv("US_KREC_PARAM"), NULL, 16);
    if (getenv("US_KREC_IDS")) sscanf(getenv("US_KREC_IDS"), "%x-%x", &id0, &id1);
    if (getenv("US_KREC_STOP")) stop = (unsigned)strtoul(getenv("US_KREC_STOP"), NULL, 16);
    /* US_KREC_LIST="01,02,41": lista numerów zamiast zakresu (Ranger X: tablice testu dźwięku) */
    unsigned list[256]; int nlist = 0;
    if (getenv("US_KREC_LIST")) {
        char lb[1024]; strncpy(lb, getenv("US_KREC_LIST"), sizeof lb - 1); lb[sizeof lb - 1] = 0;
        for (char *t = strtok(lb, ", "); t && nlist < 256; t = strtok(NULL, ", ")) list[nlist++] = (unsigned)strtoul(t, NULL, 16);
    } else for (unsigned id = id0; id <= id1 && nlist < 256; id++) list[nlist++] = id;
    for (int li = 0; li < nlist; li++) {
        unsigned id = list[li];
        /* Ranger X: stop $FF działa tylko z parametrem $00 (tak wysyła gra); $FF z $80 nie
           zatrzymuje zapętlonego $79 – nagrania $7A+ miały w tle $79 (2.12.2026) */
        { unsigned pr = g_krec_param; g_krec_param = 0; krec_send((uint8_t)stop); g_krec_param = pr; }
        for (int k = 0; k < 30; k++) gems_run_frame();
        char path[512];
        snprintf(path, sizeof path, "%s/k%02X.wav", dir, id);
        if (md_audio_wav_open(path)) { perror(path); return; }
        krec_send((uint8_t)id);
        int quiet = 0, total = 0, loud = 0, fr = 0;
        while (1) {
            md_audio_wmin = 0x7FFFFFFF; md_audio_wmax = -0x7FFFFFFF;
            gems_run_frame();
            fr++; total = fr * 1000 / (md.ntsc ? 60 : 50);
            if (md_audio_wmax - md_audio_wmin < 96) quiet += 1000 / (md.ntsc ? 60 : 50); else { quiet = 0; loud = 1; }
            if ((loud || total > 3000) && quiet >= 1500) break;
            if (total >= maxs * 1000) break;
        }
        md_audio_wav_close();
        printf("[krec] %02X %d ms%s%s\n", id, total, total >= maxs * 1000 ? " (LIMIT)" : "", loud ? "" : " (cisza)");
        fflush(stdout);
    }
}

static void gems_send(const uint8_t *b, int n)
{
    uint8_t w = md.z80_mem[0x36] & 0x3F;
    for (int i = 0; i < n; i++) { md.z80_mem[0x1B40 + w] = b[i]; w = (uint8_t)((w + 1) & 0x3F); }
    md.z80_mem[0x36] = w;
}

/* Cykle 68k wykonane w sor2_call (sterownik dźwięku SoR2 w nagrywarce) – run68k przesuwa przy nich
   także Z80 / YM, więc następna klatka nagrywarki ma o tyle mniej (3.12.2026: bez tego klatka nagrania
   trwała ok. 971 zamiast 888 próbek NTSC – muzyka w nagraniach ok. 9 % za wolna). */
static int g_call_cyc_debt = 0;
static void gems_run_frame(void)
{
    int left = g_cycles_per_frame - g_call_cyc_debt;
    g_call_cyc_debt = 0;
    while (left > 0) { int c = left < 70 ? left : 70; md_audio_run(c); left -= c; }
    md_audio_vblank();
}

static void gems_record(void)
{
    const char *dir = getenv("US_GEMSREC");
    int maxs = getenv("US_GEMSREC_MAX") ? atoi(getenv("US_GEMSREC_MAX")) : 200;
    unsigned id0 = 0, id1 = 0x54;
    if (getenv("US_GEMSREC_IDS")) sscanf(getenv("US_GEMSREC_IDS"), "%x-%x", &id0, &id1);
    for (unsigned id = id0; id <= id1; id++) {
        static const uint8_t stop_all[2] = { 0xFF, 0x16 };
        gems_send(stop_all, 2);
        for (int k = 0; k < 25; k++) gems_run_frame();          /* 0,5 s na wyciszenie */
        char path[512];
        snprintf(path, sizeof path, "%s/g%02X.wav", dir, id);
        if (md_audio_wav_open(path)) { perror(path); return; }
        uint8_t start[3] = { 0xFF, 0x10, (uint8_t)id };
        gems_send(start, 3);
        int quiet = 0, total = 0, loud = 0;
        while (1) {
            md_audio_wmin = 0x7FFFFFFF; md_audio_wmax = -0x7FFFFFFF;
            gems_run_frame();
            total += 20;
            if (md_audio_wmax - md_audio_wmin < 96) quiet += 20; else { quiet = 0; loud = 1; }
            if ((loud || total > 3000) && quiet >= 1500) break;
            if (total >= maxs * 1000) break;
        }
        md_audio_wav_close();
        printf("[gemsrec] %02X %d ms%s\n", id, total, total >= maxs * 1000 ? " (LIMIT)" : "");
        fflush(stdout);
    }
}

/* --- SoR2: nagrania komend sterownika Mucom-MD (68000, 2.12.2026) -----------
   US_MREC=katalog US_MREC_LIST="0101,0420,0200" [US_MREC_AT=klatka] [US_MREC_MAX=s]:
   w klatce US_MREC_AT gra staje; nagrywarka sama woła sterownik jak VBlank ($794):
   co klatkę Z80 + YM + PSG, potem jsr $40000 i jsr $40004. Przed każdym nagraniem
   komenda $0000 (stop wszystkiego) i 0,5 s; potem jsr $40008 z d0 = komenda, WAV do
   ciszy (1,5 s) albo limitu. Każde nagranie w osobnym procesie (tools/sor2_rec.sh).
   Nagrania są własnością Segi – tylko w private/. */
static uint32_t sor2_call(uint32_t target, uint32_t d0)
{
    static const int regs[] = { M68K_REG_D0, M68K_REG_D1, M68K_REG_D2, M68K_REG_D3, M68K_REG_D4,
        M68K_REG_D5, M68K_REG_D6, M68K_REG_D7, M68K_REG_A0, M68K_REG_A1, M68K_REG_A2, M68K_REG_A3,
        M68K_REG_A4, M68K_REG_A5, M68K_REG_A6 };
    uint32_t saved[15];
    for (int i = 0; i < 15; i++) saved[i] = m68k_get_reg(NULL, regs[i]);
    uint32_t sr = m68k_get_reg(NULL, M68K_REG_SR);
    uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC);
    uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
    const uint32_t ret = 0x200;               /* `nop` pętli wyjątków – hak zatrzymuje przed nim */
    uint32_t nsp = sp - 4; m68k_write_memory_32(nsp, ret); m68k_set_reg(M68K_REG_SP, nsp);
    m68k_set_reg(M68K_REG_D0, d0);
    m68k_set_reg(M68K_REG_D1, 0);              /* efekty: d1 = grupa kanałów (gra zawsze 0) */
    m68k_set_reg(M68K_REG_SR, 0x2700);
    m68k_set_reg(M68K_REG_PC, target);
    md_break_pc = ret; md_break_hit = 0;
    int budget = 4000000;
    while (budget > 0 && !md_break_hit) { int d = run68k(200); if (d <= 0) break; budget -= d; g_call_cyc_debt += d; }
    md_break_pc = 0;
    uint32_t rc = m68k_get_reg(NULL, M68K_REG_D0);
    if (budget <= 0) printf("[mrec] LIMIT CYKLI w $%X (PC=$%X)\n", target, m68k_get_reg(NULL, M68K_REG_PC));
    for (int i = 0; i < 15; i++) m68k_set_reg(regs[i], saved[i]);
    m68k_set_reg(M68K_REG_SR, sr);
    m68k_set_reg(M68K_REG_SP, sp);
    m68k_set_reg(M68K_REG_PC, pc);
    return rc;
}

static void gems_run_frame(void);
static void mrec_frame(void)
{
    gems_run_frame();
    sor2_call(0x40000, 0);
    sor2_call(0x40004, 0);
}

static void sor2_record(void)
{
    const char *dir = getenv("US_MREC");
    int maxs = getenv("US_MREC_MAX") ? atoi(getenv("US_MREC_MAX")) : 200;
    unsigned list[256]; int nlist = 0;
    char lb[2048]; strncpy(lb, getenv("US_MREC_LIST") ? getenv("US_MREC_LIST") : "", sizeof lb - 1); lb[sizeof lb - 1] = 0;
    for (char *t = strtok(lb, ", "); t && nlist < 256; t = strtok(NULL, ", ")) list[nlist++] = (unsigned)strtoul(t, NULL, 16);
    const int fms = 1000 / (md.ntsc ? 60 : 50);
    for (int li = 0; li < nlist; li++) {
        unsigned id = list[li];
        /* $0000 = stop wszystkiego i wstrzymanie sterownika (bit 0 $FFA00C), $0002 = wznowienie –
           ale wznawia też przerwaną muzykę. Dlatego domyślnie bez stopu: jedno nagranie na proces,
           US_MREC_AT=100 (sterownik po $4000C, gra jeszcze nic nie zleciła; pierwsza komenda f=147). */
        if (getenv("US_MREC_STOP")) { sor2_call(0x40008, 0x0000); sor2_call(0x40008, 0x0002); }
        if (getenv("US_MREC_PRE")) {             /* komendy przed nagraniem, np. "0002" (wznowienie po $4000C) */
            char pb[256]; strncpy(pb, getenv("US_MREC_PRE"), sizeof pb - 1); pb[sizeof pb - 1] = 0;
            for (char *t = strtok(pb, ", "); t; t = strtok(NULL, ", ")) sor2_call(0x40008, (uint32_t)strtoul(t, NULL, 16));
        }
        /* Sterownik stoi po $0000 (gra, f=147) i po wyciszeniu $0001 (bit 0 $FFA00C): efekty FM
           wtedy nie grają, także w grze. Komenda muzyki robi `sf $C(a5)` ($4050C) – to samo tutaj,
           bez muzyki. */
        m68k_write_memory_8(0xFFA00C, 0);
        for (int k = 0; k < 30; k++) mrec_frame();
        char path[512];
        snprintf(path, sizeof path, "%s/m%04X.wav", dir, id);
        if (md_audio_wav_open(path)) { perror(path); return; }
        uint32_t rc = sor2_call(0x40008, id) & 0xFF;
        if (getenv("US_MREC_DBG")) for (int dk = 0; dk < 3; dk++) {
            printf("[mrecdbg] k=%d A000:", dk);
            for (int i = 0; i < 0x20; i++) printf(" %02X", m68k_read_memory_8(0xFFA000 + i));
            printf(" | A0B4+A0:");
            for (int i = 0; i < 0x10; i++) printf(" %02X", m68k_read_memory_8(0xFFA154 + i));
            printf("\n");
            for (int k = 0; k < 5; k++) mrec_frame();
        }
        int quiet = 0, total = 0, loud = 0, fr = 0;
        while (1) {
            md_audio_wmin = 0x7FFFFFFF; md_audio_wmax = -0x7FFFFFFF;
            mrec_frame();
            fr++; total = fr * 1000 / (md.ntsc ? 60 : 50);
            if (md_audio_wmax - md_audio_wmin < 96) quiet += fms; else { quiet = 0; loud = 1; }
            if ((loud || total > 3000) && quiet >= 1500) break;
            if (total >= maxs * 1000) break;
        }
        md_audio_wav_close();
        printf("[mrec] %04X rc=%02X %d ms%s%s\n", id, (unsigned)rc, total, total >= maxs * 1000 ? " (LIMIT)" : "", loud ? "" : " (cisza)");
        fflush(stdout);
    }
}

static uint32_t *g_pchist;                   /* US_PCHIST: licznik PC/2, ostatni = PC poza ROM-em */
static uint64_t g_pchist_f0, g_pchist_f1;

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s <rom.md> [frames] [script]\n", argv[0]);
        return 2;
    }
    if (load_rom(argv[1])) return 1;

    /* US_SKIP_ROM_CHECKSUM=1: patch procedury weryfikacji sumy ROM-u in-memory
       (moveq #0,D0; rts). Dla ROM-u zrelokowanego robi to patch_rom.py pod
       zmapowanym adresem; tutaj ta sama łatka dla oryginalnego ROM-u, żeby
       lockstep orig vs reloc nie rozjeżdżał się na tej procedurze.
       Adres domyślny $1FF0D4; US_SKIP_ROM_CHECKSUM_ADDR=0xNN pozwala zmienić. */
    if (getenv("US_SKIP_ROM_CHECKSUM")) {
        const char *as = getenv("US_SKIP_ROM_CHECKSUM_ADDR");
        uint32_t addr = as ? (uint32_t)strtoul(as, NULL, 0) : 0x1FF0D4;
        if (addr + 4 <= rom_size) {
            rom[addr + 0] = 0x70;  /* moveq #0,D0 */
            rom[addr + 1] = 0x00;
            rom[addr + 2] = 0x4E;  /* rts */
            rom[addr + 3] = 0x75;
            printf("[skip_rom_checksum] patch moveq/rts @ $%06X\n", addr);
        } else {
            fprintf(stderr, "[skip_rom_checksum] adres $%06X poza ROM (%zu B)\n",
                    addr, rom_size);
        }
    }

    uint64_t target_frames = (argc >= 3) ? strtoull(argv[2], NULL, 0) : 60;
    if (argc >= 4) parse_script(argv[3]);
    if (getenv("US_SCRIPT_FILE")) {          /* długi skrypt wejść z pliku (ten sam format) */
        FILE *sf = fopen(getenv("US_SCRIPT_FILE"), "rb");
        if (sf) {
            static char sbuf[256 * 1024];
            size_t n = fread(sbuf, 1, sizeof sbuf - 1, sf); sbuf[n] = 0; fclose(sf);
            for (size_t q = 0; q < n; q++) if (sbuf[q] == '\n' || sbuf[q] == '\r') sbuf[q] = ' ';
            parse_script(sbuf);
        }
    }
    printf("[input] %d zdarzen w skrypcie\n", event_count);
    /* US_POKE="klatka:adres:wartość:rozmiar ..." (hex adres/wartość, rozmiar 1/2/4):
       zapis do RAM gry na początku klatki – np. numer kampanii $FF10C0 (long). */
    struct { uint64_t f; uint32_t a, v; int sz; } pokes[32];
    int n_pokes = 0;
    if (getenv("US_POKE")) {
        char pb[512]; strncpy(pb, getenv("US_POKE"), sizeof pb - 1); pb[sizeof pb - 1] = 0;
        for (char *tok = strtok(pb, " "); tok && n_pokes < 32; tok = strtok(NULL, " ")) {
            unsigned long long ff; unsigned aa, vv; int ss = 4;
            if (sscanf(tok, "%llu:%x:%x:%d", &ff, &aa, &vv, &ss) >= 3) {
                pokes[n_pokes].f = ff; pokes[n_pokes].a = aa; pokes[n_pokes].v = vv; pokes[n_pokes].sz = ss; n_pokes++;
            }
        }
    }
    /* US_SHOT_EVERY=N: zrzut ekranu (BMP) co N klatek do build/shots/ */
    int shot_every = getenv("US_SHOT_EVERY") ? atoi(getenv("US_SHOT_EVERY")) : 0;
    g_shot_every = shot_every;
    if (shot_every > 0) { int rcs = system("cmd /c \"mkdir build\\shots 2>nul\""); (void)rcs; }

    /* US_DUMP_FRAMES=lista klatek – zrzuć RAM 68k/Z80 w tych momentach */
    const char *dump_env = getenv("US_DUMP_FRAMES");
    uint64_t dump_at[32] = {0};
    int n_dumps = 0;
    if (dump_env) {
        const char *p = dump_env;
        while (*p && n_dumps < 32) {
            while (*p == ' ') p++;
            if (!*p) break;
            dump_at[n_dumps++] = strtoull(p, (char**)&p, 0);
        }
    }

    md_init(rom, rom_size);
    if (getenv("US_NTSC")) {
        md.ntsc = 1;
        g_cycles_per_frame = 127841;
        printf("[ntsc] 60 Hz, %d cykli 68k na klatkę\n", g_cycles_per_frame);
    }
    md.line_mode = getenv("US_OLDFRAME") ? 0 : 1;
    md.lines = md.ntsc ? 262 : 313;
    md.line_cycle = line_cycle_fn;
    if (getenv("US_HINTCHECK")) md_insn_cb = hintcheck_cb;
    if (getenv("US_SNDCMD")) { g_sndcmd = atoi(getenv("US_SNDCMD")); md_insn_cb = callers_cb; }
    if (getenv("US_CALLERS")) { g_callers_pc = (uint32_t)strtoul(getenv("US_CALLERS"), NULL, 0); md_insn_cb = callers_cb; }
    { extern int md_ref_nolimits; if (getenv("US_REF_NOLIMITS")) md_ref_nolimits = 1; }
    g_ref_dir = getenv("US_REFSHOTS");
    if (g_ref_dir) { char c[256]; snprintf(c, sizeof c, "cmd /c \"mkdir %s 2>nul\"", g_ref_dir); int rr = system(c); (void)rr; }
    printf("[lines] model linii: %s, %d linii, %d cykli na linię\n", md.line_mode ? "tak" : "nie",
           md.lines, CYCLES_PER_FRAME / md.lines);
    if (getenv("US_AUDIO") || getenv("US_WAV")) {
        md_audio_init(rom, rom_size);
        g_audio_on = 1;
        if (getenv("US_WAV")) {
            if (md_audio_wav_open(getenv("US_WAV"))) perror(getenv("US_WAV"));
            else printf("[audio] WAV → %s\n", getenv("US_WAV"));
        }
    }
    if (getenv("US_SNDLOG")) { md_sndlog = atoi(getenv("US_SNDLOG")); if (md_sndlog < 1 || md_sndlog > 3) md_sndlog = 1; }   /* 2 = GEMS (RoboCop), 3 = zapisy 68k → Z80 (Contra) */
    if (getenv("US_INJECT")) { parse_inject(getenv("US_INJECT")); printf("[inject] %d wywołań\n", inject_count); }
    if (getenv("US_INJECT_FILE")) {          /* długie listy (zmienna środowiska Windows: 32 KB) */
        FILE *jf = fopen(getenv("US_INJECT_FILE"), "rb");
        if (jf) {
            fseek(jf, 0, SEEK_END); long jn = ftell(jf); fseek(jf, 0, SEEK_SET);
            char *js = (char *)malloc((size_t)jn + 1);
            if (js) {
                size_t got = fread(js, 1, (size_t)jn, jf); js[got] = 0;
                for (size_t q = 0; q < got; q++) if (js[q] == '\n' || js[q] == '\r') js[q] = ' ';
                parse_inject(js); free(js);
            }
            fclose(jf);
            printf("[inject] %d wywołań (plik)\n", inject_count);
        }
    }

    if (getenv("US_VDPLOAD")) {               /* stan VDP z VDPDUMP (Amiga) → build/vdpload_{fast,slow}.bmp */
        FILE *vf = fopen(getenv("US_VDPLOAD"), "rb");
        if (!vf) { perror("US_VDPLOAD"); return 1; }
        md_init(rom, rom_size);
        if (fread(md.vdp.regs, 1, 24, vf) != 24 || fread(md.vdp.vsram, 1, 0x50, vf) != 0x50 ||
            fread(md.vdp.cram, 1, 0x80, vf) != 0x80 || fread(md.vdp.vram, 1, 0x10000, vf) != 0x10000) { fclose(vf); return 1; }
        fclose(vf);
        static uint8_t fi[SCR_W * SCR_H], si[SCR_W * SCR_H];
        uint32_t pal[64];
        md_render_palette(pal);
        md_render_frame(fi);
        md_render_frame_slow(si);
        int diff = 0;
        for (int i = 0; i < SCR_W * SCR_H; i++) diff += fi[i] != si[i];
        dump_bmp("build/vdpload_fast.bmp", fi, pal);
        dump_bmp("build/vdpload_slow.bmp", si, pal);
        printf("[vdpload] różnic fast/slow: %d\n", diff);
        FILE *rf = fopen("build/vdpload.raw", "wb");
        if (rf) { fwrite(fi, 1, sizeof fi, rf); fwrite(si, 1, sizeof si, rf); fclose(rf); }
        return 0;
    }
    extern uint8_t *md_pccov;
    if (getenv("US_WWATCH")) { extern uint32_t md_ww_lo, md_ww_hi; md_ww_lo = 0xFF7800; md_ww_hi = 0xFF7FFF; }
    if (getenv("US_PCCOV")) md_pccov = (uint8_t *)calloc(0x200000, 1);
    if (getenv("US_RWATCH")) { unsigned lo, hi; if (sscanf(getenv("US_RWATCH"), "%x-%x", &lo, &hi) == 2) { g_rw_lo = lo; g_rw_hi = hi; } }
    if (getenv("US_PCHIST")) {
        unsigned long long a = 0, b = ~0ULL;
        sscanf(getenv("US_PCHIST"), "%llu-%llu", &a, &b);
        g_pchist_f0 = a; g_pchist_f1 = b;
        g_pchist = (uint32_t *)calloc(0x100001, sizeof(uint32_t));
    }
    m68k_init();
    m68k_set_cpu_type(M68K_CPU_TYPE_68000);
    m68k_set_int_ack_callback(m68k_irq_ack);
    m68k_pulse_reset();

    printf("[cpu] reset: PC=$%06X  SP=$%08X  SR=$%04X\n",
           m68k_get_reg(NULL, M68K_REG_PC),
           m68k_get_reg(NULL, M68K_REG_SP),
           (unsigned)m68k_get_reg(NULL, M68K_REG_SR));

    /* US_PC_SET_FILE=path, US_PC_SET_INSN=N – single-step i zapisz unikalny
       zestaw PC-ów wykonanych. Służy do rozszerzenia codemap o bloki kodu
       pominięte przez Ghidra static-analizę (ryzyko R3). */
    const char *pc_set_file = getenv("US_PC_SET_FILE");
    if (pc_set_file) {
        uint64_t n = strtoull(getenv("US_PC_SET_INSN") ? getenv("US_PC_SET_INSN") : "1000000", NULL, 0);
        /* Hashset-set przez bytearray ROM-rozmiaru */
        static uint8_t seen[0x200000];
        memset(seen, 0, sizeof(seen));
        for (uint64_t i = 0; i < n; i++) {
            uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC) & 0x1FFFFF;
            seen[pc] = 1;
            m68k_execute(1);
        }
        FILE *pf = fopen(pc_set_file, "w");
        if (!pf) { perror(pc_set_file); return 1; }
        fprintf(pf, "# unikalny zbiór PC wykonanych w %llu krokach\n", (unsigned long long)n);
        int cnt = 0;
        for (uint32_t p = 0; p < 0x200000; p++) {
            if (seen[p]) {
                fprintf(pf, "0x%06X\n", p);
                cnt++;
            }
        }
        fclose(pf);
        printf("[pc_set] zapisano %d unikalnych PC do %s\n", cnt, pc_set_file);
        return 0;
    }

    /* US_TRACE_FILE=path, US_TRACE_INSN=N – tryb single-step: po każdej
       instrukcji zapisz PC + rejestry do pliku. Umożliwia lockstep
       z inną wersją ROM-u (debug relokatora). */
    const char *trace_file = getenv("US_TRACE_FILE");
    if (trace_file) {
        uint64_t trace_n = strtoull(getenv("US_TRACE_INSN") ? getenv("US_TRACE_INSN") : "10000", NULL, 0);
        FILE *tf = fopen(trace_file, "w");
        if (!tf) { perror(trace_file); return 1; }
        fprintf(tf, "# step PC D0 D1 D2 D3 D4 D5 D6 D7 A0 A1 A2 A3 A4 A5 A6 SP SR\n");
        for (uint64_t i = 0; i < trace_n; i++) {
            fprintf(tf, "%llu %06X", (unsigned long long)i,
                    m68k_get_reg(NULL, M68K_REG_PC));
            static const int regs[] = {
                M68K_REG_D0, M68K_REG_D1, M68K_REG_D2, M68K_REG_D3,
                M68K_REG_D4, M68K_REG_D5, M68K_REG_D6, M68K_REG_D7,
                M68K_REG_A0, M68K_REG_A1, M68K_REG_A2, M68K_REG_A3,
                M68K_REG_A4, M68K_REG_A5, M68K_REG_A6, M68K_REG_SP
            };
            for (int r = 0; r < 16; r++)
                fprintf(tf, " %08X", m68k_get_reg(NULL, regs[r]));
            fprintf(tf, " %04X\n", (unsigned)m68k_get_reg(NULL, M68K_REG_SR));
            m68k_execute(1);   /* single-step: zazwyczaj wykona 1 instrukcję */
        }
        fclose(tf);
        printf("[trace] zapisano %llu kroków do %s\n", (unsigned long long)trace_n, trace_file);
        return 0;
    }

    /* US_COOP_VBLANK=1 – model kooperacyjny: zamiast m68k_set_irq(6) ręcznie
       wpychamy sztuczną ramkę przerwania na stos i skaczemy do handlera VBlank
       (adres z wektora $78). Handler kończy przez RTE, które poprawnie zdejmuje
       ramkę i wraca do przerwanej pętli. Dokładnie taki model będzie na Amidze
       natywnej (Krok 4c): timer.device wywołuje tę samą sekwencję z Amiga ISR,
       zamiast Musashi'ego m68k_set_irq. Nie używamy IRQ systemu Musashi w ogóle. */
    int coop_vblank = getenv("US_COOP_VBLANK") ? 1 : 0;
    uint32_t vbl_handler_addr = 0;
    if (coop_vblank) {
        /* Wektor $78 = IRQ6 wektor. Adres handlera. Można nadpisać przez
           US_VBL_HANDLER=0xADDR – używane gdy ROM jest zrelokowany i wektor
           pokazuje stary adres $7D30, a kod przeniesiono gdzie indziej. */
        const char *override = getenv("US_VBL_HANDLER");
        if (override) {
            vbl_handler_addr = (uint32_t)strtoul(override, NULL, 0);
            printf("[coop_vblank] handler z US_VBL_HANDLER = $%08X\n", vbl_handler_addr);
        } else {
            vbl_handler_addr = (rom[0x78]<<24) | (rom[0x79]<<16) | (rom[0x7A]<<8) | rom[0x7B];
            printf("[coop_vblank] handler z wektora $78 = $%08X\n", vbl_handler_addr);
        }
    }

    for (uint64_t f = 0; f < target_frames; f++) {
        g_frame_now = f;
        if (f) callers_flush(f - 1);
        if (f == 120 && getenv("US_GEMSREC") && g_audio_on) { gems_record(); break; }
        if (f == (getenv("US_MREC_AT") ? (uint64_t)atoi(getenv("US_MREC_AT")) : 600) && getenv("US_MREC") && g_audio_on) { sor2_record(); break; }
        if (f == (getenv("US_KREC_AT") ? (uint64_t)atoi(getenv("US_KREC_AT")) : 400) && getenv("US_KREC") && g_audio_on) { konami_record(); break; }
        md_sndlog_frame = f;
        for (int i = 0; i < inject_count; i++) if (injects[i].frame == f) inject_call(&injects[i]);
        /* Zastosuj zdarzenia wejścia zaplanowane na tę klatkę */
        for (int i = 0; i < event_count; i++) {
            if (events[i].frame == f) {
                pad[events[i].btn] = events[i].down;
            }
        }
        /* US_SOR2_BOT=klatka[,2] (diagnostyka, 2.12.2026): od tej klatki pad 1 (i pad 2 z ",2")
           steruje prosty bot – idzie do najbliższego przeciwnika (obiekty jak w US_SOR2_GOD,
           +$00 stan ≠ 0, +$02 x, +$06 y) i bije; bez przeciwników idzie w prawo. */
        if (getenv("US_SOR2_BOT")) {
            uint64_t b0 = strtoull(getenv("US_SOR2_BOT"), NULL, 0);
            int npl = strstr(getenv("US_SOR2_BOT"), ",2") ? 2 : 1;
            for (int pl = 0; pl < npl && f >= b0; pl++) {
                uint32_t po = 0xFFEF00 + 0x100 * pl;
                uint8_t *pp = pad + 8 * pl;
                int px = (int16_t)md_read16(po + 2), py = (int16_t)md_read16(po + 6);
                int best = 1 << 30, ex = 0, ey = 0, bk = -1;
                static uint64_t ign[2][16], since[2]; static int tgt[2] = { -1, -1 }; static uint16_t thp[2];
                for (uint32_t o = 0xFFF100, k = 0; o < 0xFFFC00; o += 0x100, k++) {
                    uint16_t st = md_read16(o), hp = md_read16(o + 0x80);
                    if (!st || !hp || hp >= 0x200 || f < ign[pl][k]) continue;
                    int x = (int16_t)md_read16(o + 2), y = (int16_t)md_read16(o + 6);
                    int d = abs(x - px) + 2 * abs(y - py);
                    if (abs(x - px) < 150 && d < best) { best = d; ex = x; ey = y; bk = (int)k; }
                }
                /* cel nieosiągalny (przedmiot za krawędzią, na półce): 4 s bez trafienia -> pomiń na 15 s */
                if (bk != tgt[pl]) { tgt[pl] = bk; since[pl] = f; if (bk >= 0) thp[pl] = md_read16(0xFFF180 + 0x100 * bk); }
                else if (bk >= 0) {
                    uint16_t hp = md_read16(0xFFF180 + 0x100 * bk);
                    if (hp != thp[pl]) { thp[pl] = hp; since[pl] = f; }
                    else if (f - since[pl] > 240) { ign[pl][bk] = f + 900; tgt[pl] = -1; }
                }
                if (getenv("US_SOR2_BOTDBG") && f % 300 == 0) {
                    printf("[bot] f=%llu P%d x=%d y=%d cel %d,%d:", (unsigned long long)f, pl + 1, px, py, ex, ey);
                    for (uint32_t o = 0xFFF100; o < 0xFFFC00; o += 0x100)
                        if (md_read16(o)) printf(" %X:%04X/%d,%d/%X", (unsigned)(o >> 8) & 0xFF, md_read16(o), (int16_t)md_read16(o + 2), (int16_t)md_read16(o + 6), md_read16(o + 0x80));
                    printf("\n");
                }
                memset(pp, 0, 7);                         /* bez Start */
                int ph = (int)(f % 12);
                if (best == 1 << 30) {
                    pp[3] = 1;                            /* w prawo */
                    int w = (int)((f / 90) % 6);
                    if (w == 1) pp[0] = 1; else if (w == 4) pp[1] = 1;
                    if ((f % 240) < 6) pp[6] = 1;         /* skok co 4 s (przeszkody) */
                    if ((f % 600) < 40 && ph < 4) pp[5] = 1;   /* czasem ciosy (beczki, skrzynie) */
                } else {
                    int dx = ex - px, dy = ey - py;
                    if (dy < -3) pp[0] = 1; else if (dy > 3) pp[1] = 1;
                    if (dx > 34) pp[3] = 1; else if (dx < -34) pp[2] = 1;
                    else {
                        if (ph == 0) { if (dx >= 0) pp[3] = 1; else pp[2] = 1; }   /* zwrot */
                        if (abs(dy) <= 6 && ph >= 2 && ph < 6) pp[5] = 1;            /* cios B */
                    }
                }
            }
        }
        md_pad1_set(pad[0], pad[1], pad[2], pad[3], pad[4], pad[5], pad[6], pad[7]);
        md_pad2_set(pad[8], pad[9], pad[10], pad[11], pad[12], pad[13], pad[14], pad[15]);
        /* US_CTDUMP=przedrostek US_CTDUMP_FROM=klatka (z Contry, 3.12.2026): 40 kolejnych klatek
           w formacie DUMPEVERY Amigi – stała scena dla `SoR2Native <rom> renderbench`. */
        if (getenv("US_CTDUMP")) {
            uint64_t f0 = getenv("US_CTDUMP_FROM") ? strtoull(getenv("US_CTDUMP_FROM"), NULL, 0) : 0;
            if (f >= f0 && f < f0 + 40) {
                char q[300]; snprintf(q, sizeof q, "%s_%02u.bin", getenv("US_CTDUMP"), (unsigned)(f - f0));
                FILE *g = fopen(q, "wb");
                if (g) {
                    static const uint8_t zf[320 * 224];
                    uint32_t t = (uint32_t)f;
                    fwrite(md.vdp.regs, 1, 24, g); fwrite(md.vdp.vsram, 1, 0x50, g);
                    fwrite(md.vdp.cram, 1, 0x80, g); fwrite(md.vdp.vram, 1, 0x10000, g);
                    fwrite(zf, 1, sizeof zf, g); fwrite(md.ram, 1, 0x10000, g); fwrite(&t, 1, 4, g);
                    fclose(g);
                }
            }
        }
        /* US_SOR2_DMG=klatka (diagnostyka poziomu trudności, 3.12.2026): od tej klatki liczy trafienia
           i utracone zdrowie gracza 1 ($FFEF80) i co 600 klatek wypisuje [dmg]; na końcu suma. Poziom
           z menu: $FFFD04 (słowo 0/2/…/10 = Very Easy…Mania), kopia na etap $FFFC6A. */
        if (getenv("US_SOR2_DMG")) {
            static uint64_t d0f = 0; static int init = 0; static uint16_t php; static uint32_t hits, lost, seg_h, seg_l;
            if (!init) { d0f = strtoull(getenv("US_SOR2_DMG"), NULL, 0); init = 1; }
            if (f >= d0f) {
                uint16_t hp = md_read16(0xFFEF80);
                if (f > d0f && hp < php && php - hp < 0x68) { hits++; lost += php - hp; seg_h++; seg_l += php - hp; }
                php = getenv("US_SOR2_GOD") ? 0x68 : hp;      /* GOD: zdrowie wraca do pełnego po tym odczycie */
                if ((f - d0f) % 600 == 599)
                    { printf("[dmg] f=%llu poziom $FC6A=%u: trafień %u, zdrowia -%u (razem %u / %u)\n", (unsigned long long)f,
                             md_read16(0xFFFC6A), seg_h, seg_l, hits, lost); seg_h = seg_l = 0; }
                if (f + 1 == target_frames) printf("[dmg] razem: trafień %u, zdrowia -%u, poziom $FD04=%u $FC6A=%u\n", hits, lost, md_read16(0xFFFD04), md_read16(0xFFFC6A));
            }
        }
        /* US_SOR2_GOD=1 (diagnostyka, 2.12.2026): obiekty po $100 od $FFEF00 (gracz 1, gracz 2,
           przeciwnicy od $FFF100), zdrowie słowo +$80 (pełne $68), życia bajt +$83. Gracze
           nieśmiertelni, przeciwnicy padają od jednego ciosu – skrypt dochodzi do bossów. */
        if (getenv("US_SOR2_GOD")) {
            for (uint32_t o = 0xFFEF00; o <= 0xFFF000; o += 0x100) {
                md_write16(o + 0x80, 0x68);
                if (md_read8(o + 0x83) < 5) md_write8(o + 0x83, 5);
            }
            static uint16_t prev_hp[16];
            for (uint32_t o = 0xFFF100, k = 0; o < 0xFFFC00; o += 0x100, k++) {
                uint16_t hp = md_read16(o + 0x80);
                if (hp > 1 && hp < prev_hp[k] && hp < 0x200) { md_write16(o + 0x80, 1); hp = 1; }   /* trafiony: następny cios kończy */
                prev_hp[k] = hp;
            }
        }
        for (int i = 0; i < n_pokes; i++) {
            if (pokes[i].f != f) continue;
            if (pokes[i].sz == 1) md_write8(pokes[i].a, pokes[i].v);
            else if (pokes[i].sz == 2) md_write16(pokes[i].a, pokes[i].v);
            else md_write32(pokes[i].a, pokes[i].v);
            printf("[poke] f=%llu $%06X = $%X (%d B)\n", (unsigned long long)f, pokes[i].a, pokes[i].v, pokes[i].sz);
        }

        /* Czy zrzut na tej klatce? (przed krokiem – stan po poprzedniej klatce) */
        for (int i = 0; i < n_dumps; i++) {
            if (dump_at[i] == f) {
                /* mkdir -p przez cmd (backslashe!) */
                char cmd1[200];
                snprintf(cmd1, sizeof(cmd1), "cmd /c \"mkdir build\\port_dumps\\frame_%05llu 2>nul\"",
                         (unsigned long long)f);
                int rc1 = system(cmd1);
                char q[200];
                int ok68 = 0, okz = 0;
                snprintf(q, sizeof(q), "build/port_dumps/frame_%05llu/ram_68k.bin",
                         (unsigned long long)f);
                FILE *g = fopen(q, "wb");
                if (g) { fwrite(md.ram, 1, 0x10000, g); fclose(g); ok68 = 1; }
                snprintf(q, sizeof(q), "build/port_dumps/frame_%05llu/ram_z80.bin",
                         (unsigned long long)f);
                g = fopen(q, "wb");
                if (g) { fwrite(md.z80_ram, 1, 0x2000, g); fclose(g); okz = 1; }
                printf("[dump] frame %05llu: mkdir_rc=%d ram68=%s z80=%s\n",
                       (unsigned long long)f, rc1,
                       ok68 ? "OK" : "FAIL",
                       okz ? "OK" : "FAIL");
            }
        }

        if (md.line_mode) {
            /* Model linii (Contra): linie obrazu, przerwanie HBlank z licznika R10 na
               końcu linii, VBlank na początku linii `vis`. Stan VDP (rejestry, VSRAM,
               CRAM, przewinięcie poziome tej linii) zapisany na początku każdej linii
               obrazu – renderer wzorcowy linia po linii (efekty HBlank). */
            int cpl = CYCLES_PER_FRAME / md.lines;
            int vis = (md.vdp.regs[1] & 0x08) ? 240 : 224;
            for (int ln = 0; ln < md.lines; ln++) {
                md.line = ln;
                s_line_done = 0;
                if (ln < vis && ln < MD_LS_MAX) md_line_capture(&g_ls[ln], ln);
                if (ln == vis) {
                    if (g_audio_on) md_audio_vblank();
                    frame_end_hook(f, vis);
                    md.frame_count++;
                    md.vdp.status |= 0x0080;
                    md.vint_pending = 1;
                }
                irq_update();
                int left = cpl;
                while (left > 0) {
                    int done = run68k(left);
                    if (done <= 0) break;
                    left -= done;
                }
                if (g_pchist && f >= g_pchist_f0 && f <= g_pchist_f1) {   /* US_PCHIST: próbka PC co linię */
                    uint32_t pc = m68k_get_reg(NULL, M68K_REG_PC) & 0xFFFFFF;
                    g_pchist[pc < 0x200000 ? pc >> 1 : 0x100000]++;
                }
                if (ln <= vis) {
                    if (md.hint_cnt == 0) {
                        md.hint_cnt = md.vdp.regs[10];
                        md.hint_pending = 1;
                        g_hint_cnt_frame++;
                    } else md.hint_cnt--;
                } else md.hint_cnt = md.vdp.regs[10];
            }
            md.vdp.status &= ~0x0080;
        } else {
        /* Zasymuluj VBlank co klatkę: active display, potem VBlank interrupt */
            int left = CYCLES_PER_FRAME - 3420;   /* ok. 3420 cykli to okres VBlank */
            while (left > 0) {
                int done = run68k(left < CYCLES_PER_LINE ? left : CYCLES_PER_LINE);
                if (done <= 0) break;
                left -= done;
            }
            if (g_audio_on) md_audio_vblank();
            if (coop_vblank) {
                /* Model kooperacyjny: ustaw bit 7 statusu VDP (bez IRQ), potem
                   wpychamy ramkę przerwania i wywołujemy handler ale TYLKO gdy
                   gra jest już zainicjowana (SP w RAM, VINT włączony, interrupt
                   mask poniżej 6). Inaczej to byłoby pisanie do ROM-u / vector table. */
                md.vdp.status |= 0x0080;
                md.frame_count++;
                uint32_t sp = m68k_get_reg(NULL, M68K_REG_SP);
                uint32_t saved_sr = m68k_get_reg(NULL, M68K_REG_SR);
                int sp_in_ram = (sp >= 0xFF0000 && sp <= 0x1000000);
                int vint_on = (md.vdp.regs[1] & 0x20) != 0;
                int irq_mask = (saved_sr >> 8) & 7;
                if (sp_in_ram && vint_on && irq_mask < 6) {
                    uint32_t saved_pc = m68k_get_reg(NULL, M68K_REG_PC);
                    /* 68000 ramka: PC (long) + SR (word), 6 bajtów */
                    sp -= 4;
                    m68k_write_memory_32(sp, saved_pc);
                    sp -= 2;
                    m68k_write_memory_16(sp, saved_sr);
                    m68k_set_reg(M68K_REG_SP, sp);
                    /* Supervisor + IRQ level 6: bit 13 = S, bits 10-8 = 110 */
                    m68k_set_reg(M68K_REG_SR, (saved_sr & 0xF8FF) | 0x2600);
                    m68k_set_reg(M68K_REG_PC, vbl_handler_addr);
                    /* Wykonuj aż RTE zdejmie ramkę i wróci do saved_pc. Maksymalnie
                       3500 cykli budżetu VBlank (jak w IRQ6 mode). */
                    int vb_left = 3500;
                    while (vb_left > 0) {
                        int done = run68k(200);
                        if (done <= 0) break;
                        vb_left -= done;
                        if (m68k_get_reg(NULL, M68K_REG_PC) == saved_pc) break;
                    }
                }
                md.vdp.status &= ~0x0080;
            } else {
                md_vblank();  /* bit 7 status + IRQ6 jeśli włączone */
                /* ~3420 cykli w VBlank – gra odbiera IRQ i wraca */
                int vb_left = 3420;
                while (vb_left > 0) {
                    int done = run68k(vb_left < CYCLES_PER_LINE ? vb_left : CYCLES_PER_LINE);
                    if (done <= 0) break;
                    vb_left -= done;
                }
                md_vblank_end();
            }
        }
        if (!md.line_mode && shot_every > 0 && (f % (uint64_t)shot_every) == 0) {
            static uint8_t sidx[SCR_W * SCR_H];
            uint32_t spal[64];
            char sp[64];
            md_render_palette(spal);
            md_render_frame(sidx);
            snprintf(sp, sizeof sp, "build/shots/f%05llu.bmp", (unsigned long long)f);
            dump_bmp(sp, sidx, spal);
        }

        /* US_CHECK_RENDER=1 – porównaj szybki renderer z wzorcowym per klatkę */
        if (getenv("US_CHECK_RENDER")) {
            #define SCRW_R 320
            #define SCRH_R 224
            static uint8_t fast_idx[SCRW_R * SCRH_R];
            static uint8_t slow_idx[SCRW_R * SCRH_R];
            static uint64_t total_pix_tested = 0;
            static uint64_t total_pix_diff = 0;
            static int first_diff_frame = -1;
            md_render_frame(fast_idx);
            md_render_frame_slow(slow_idx);
            int diff_this_frame = 0;
            for (int i = 0; i < SCRW_R * SCRH_R; i++) {
                if (fast_idx[i] != slow_idx[i]) {
                    if (diff_this_frame < 3 && first_diff_frame == -1) {
                        printf("[checkrender] klatka %llu px=%d (%d,%d): "
                               "fast=%d slow=%d\n",
                               (unsigned long long)f, i,
                               i % SCRW_R, i / SCRW_R,
                               fast_idx[i], slow_idx[i]);
                    }
                    diff_this_frame++;
                    total_pix_diff++;
                }
                total_pix_tested++;
            }
            if (diff_this_frame > 0 && first_diff_frame == -1) first_diff_frame = (int)f;
            if ((f + 1) % 50 == 0 || f + 1 == target_frames) {
                printf("[checkrender] klatek %llu  roznic %llu/%llu  (%.4f%%)  pierwsza_klatka=%d\n",
                       (unsigned long long)(f + 1),
                       (unsigned long long)total_pix_diff,
                       (unsigned long long)total_pix_tested,
                       (double)total_pix_diff * 100.0 / total_pix_tested,
                       first_diff_frame);
            }
        }

        /* US_VDPSTATS=1: które wartości rejestrów trybu VDP pojawiają się w grze (na koniec klatki)
           – rozstrzyga, czy renderer potrzebuje V30, okna, przewijania co linię, cienia, H32. */
        if (getenv("US_VDPSTATS")) {
            static const int rr[] = { 0, 1, 2, 3, 4, 5, 7, 10, 11, 12, 13, 16, 17, 18 };
            static uint8_t seen[24][256];
            static uint32_t first[24][256];
            for (int k = 0; k < (int)(sizeof rr / sizeof rr[0]); k++) {
                uint8_t v = md.vdp.regs[rr[k]];
                if (!seen[rr[k]][v]) { seen[rr[k]][v] = 1; first[rr[k]][v] = (uint32_t)f; }
            }
            if (f + 1 == target_frames) {
                for (int k = 0; k < (int)(sizeof rr / sizeof rr[0]); k++) {
                    printf("[vdpstats] R%-2d:", rr[k]);
                    for (int v = 0; v < 256; v++) if (seen[rr[k]][v]) printf(" %02X@%u", v, first[rr[k]][v]);
                    printf("\n");
                }
            }
        }

        if ((f + 1) % 100 == 0 || f + 1 == target_frames) {
            uint32_t game_frame = md_read32(0xFF2EF8);
            printf("[frame %4llu] PC=$%06X  SR=$%04X  gra VBlank-cnt=%u  "
                   "VDP[1]=$%02X  unhandled rd/wr=%llu/%llu\n",
                   (unsigned long long)(f + 1),
                   m68k_get_reg(NULL, M68K_REG_PC),
                   (unsigned)m68k_get_reg(NULL, M68K_REG_SR),
                   game_frame,
                   md.vdp.regs[1],
                   (unsigned long long)md.unhandled_reads,
                   (unsigned long long)md.unhandled_writes);
        }
    }

    fx_report();
    for (int i = 0; i < g_rw_n; i++)
        printf("[rwatch] PC=$%06X czyta $%06X ×%u\n", (unsigned)g_rw_pc[i], (unsigned)g_rw_addr[i], (unsigned)g_rw_cnt[i]);
    if (g_pchist) {                          /* US_PCHIST=f0-f1: najczęstsze PC (próbka co linię) */
        uint64_t tot = 0; for (int i = 0; i <= 0x100000; i++) tot += g_pchist[i];
        printf("[pchist] klatki %llu-%llu, próbek %llu (PC >= $200000: %u)\n", (unsigned long long)g_pchist_f0,
               (unsigned long long)g_pchist_f1, (unsigned long long)tot, g_pchist[0x100000]);
        for (int k = 0; k < 30; k++) {
            int best = -1; uint32_t bv = 0;
            for (int i = 0; i < 0x100000; i++) if (g_pchist[i] > bv) { bv = g_pchist[i]; best = i; }
            if (best < 0) break;
            printf("[pchist] $%06X %8u %5.1f%%\n", best * 2, bv, tot ? 100.0 * bv / tot : 0.0);
            g_pchist[best] = 0;
        }
    }
    if (md_pccov) {                          /* US_PCCOV=plik: lista adresów wykonanych instrukcji */
        FILE *cf = fopen(getenv("US_PCCOV"), "w");
        int cnt = 0;
        if (cf) {
            for (uint32_t p = 0; p < 0x200000; p++) if (md_pccov[p]) { fprintf(cf, "%06X\n", p); cnt++; }
            fclose(cf);
        }
        printf("[pccov] %d adresów instrukcji -> %s\n", cnt, getenv("US_PCCOV"));
    }
    if (getenv("US_VDPDUMP")) {               /* jak VDPDUMP= na Amidze: regs, VSRAM, CRAM, VRAM */
        FILE *vf = fopen(getenv("US_VDPDUMP"), "wb");
        if (vf) {
            fwrite(md.vdp.regs, 1, 24, vf); fwrite(md.vdp.vsram, 1, 0x50, vf);
            fwrite(md.vdp.cram, 1, 0x80, vf); fwrite(md.vdp.vram, 1, 0x10000, vf);
            fclose(vf);
        }
    }
    {
        extern uint32_t md_r18_log[64][3]; extern int md_r18_n;
        for (int i = 0; i < md_r18_n; i++)
            printf("[r18] klatka %u PC=$%06X -> $%02X\n", md_r18_log[i][2], md_r18_log[i][0], md_r18_log[i][1]);
    }
    printf("[end] VDP regs:");
    for (int i = 0; i < 24; i++) printf(" %02X", md.vdp.regs[i]);
    printf("\n");
    if (g_audio_on) {
        md_audio_wav_close();
        printf("[audio] Z80 instrukcji=%u zapisów YM=%u PSG=%u próbek=%u (%.1f s) szczyt=%d\n",
               md_audio_z80_insns, md_audio_ym_writes, md_audio_psg_writes, md_audio_ym_samples,
               md_audio_ym_samples / 52781.0, md_audio_peak);
        printf("[audio] DAC: zapisów $2A=%u, $2B=%02X\n", md_audio_dac_writes, md_audio_dac_enable);
        md_audio_prof_dump();
    }

    /* Diagnostyka pamięci graficznej */
    int nonzero_vram = 0, nonzero_cram = 0;
    for (int i = 0; i < 0x10000; i++) if (md.vdp.vram[i]) nonzero_vram++;
    for (int i = 0; i < 0x80; i++)    if (md.vdp.cram[i]) nonzero_cram++;
    printf("[vdp] VRAM niezerowych bajtow: %d / 65536  (%.1f%%)\n",
           nonzero_vram, nonzero_vram * 100.0 / 65536);
    printf("[vdp] CRAM niezerowych bajtow: %d / 128\n", nonzero_cram);
    printf("[vdp] CRAM (16 pierwszych kolorow): ");
    for (int i = 0; i < 16; i++) {
        uint16_t c = ((uint16_t)md.vdp.cram[i*2] << 8) | md.vdp.cram[i*2+1];
        printf("%04X ", c);
    }
    printf("\n");
    /* Pokaż początek nametable A */
    uint32_t nta = ((uint32_t)(md.vdp.regs[2] & 0x38)) << 10;
    printf("[vdp] Nametable A @ $%X: ", nta);
    for (int i = 0; i < 8; i++) {
        uint16_t e = ((uint16_t)md.vdp.vram[nta + i*2] << 8) | md.vdp.vram[nta + i*2 + 1];
        printf("%04X ", e);
    }
    printf("\n");

    /* Dump klatki do BMP – ośmiesza wariant headless, ale pozwala zobaczyć co widzi gra. */
    static uint8_t indexed[SCR_W * SCR_H];
    uint32_t palette[64];
    md_render_palette(palette);
    md_render_frame(indexed);
    const char *bmp_path = "build/frame.bmp";
    if (dump_bmp(bmp_path, indexed, palette) == 0) {
        printf("[bmp] zapisano %s\n", bmp_path);
    } else {
        printf("[bmp] FAIL zapisu %s\n", bmp_path);
    }

    return 0;
}
