/* md/vdp_render.c – renderer wzorcowy VDP (faza 2.1c, minimalny).
 *
 * Wejście: stan md.vdp (VRAM/CRAM/VSRAM + rejestry).
 * Wyjście: bufor 320×224 bajtów (indeksy palety 0..63) + paleta 64 × uint32_t
 *          (format XRGB8888).
 *
 * Zakres:
 *  ✅ Plane A (reg 2, skrzynka ze scroll horizontal i vertical wspólnym)
 *  ✅ Plane B (reg 4)
 *  ✅ Sprites (reg 5)
 *  ✅ Window (reg 3, 17, 18) – linie szybko, kolumny drogą wzorcową (1.12.2026)
 *  ❌ Shadow/highlight – później (D3: 8-bit CLUT z 64 kolorów wystarcza)
 *  ❌ Per-line / per-cell scroll – na razie whole-plane
 *
 * Zgodnie z D4 „cała klatka naraz" – nie emulujemy stanu mid-klatka.
 */
#include "md.h"
#include <string.h>
#include <stdlib.h>

#define W 320
#define H 224

uint8_t md_render_index_lut[64] = {
     0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,15,
    16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,
    32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,
    48,49,50,51,52,53,54,55,56,57,58,59,60,61,62,63 };
#define LUT(v) md_render_index_lut[(v)]
void (*md_render_probe)(int stage) = 0;
#define PROBE(s) do { if (md_render_probe) md_render_probe(s); } while (0)

/* Wyciągnij kolor z CRAM (9-bit BGR) do 24-bit XRGB. */
static uint32_t cram_to_rgb(int idx)
{
    uint16_t w = ((uint16_t)md.vdp.cram[idx * 2] << 8) | md.vdp.cram[idx * 2 + 1];
    int r = (w >> 1) & 0x7;
    int g = (w >> 5) & 0x7;
    int b = (w >> 9) & 0x7;
    /* mapowanie 3 bitów (0..7) na 8 bitów (0..255): val * 36 + (val > 0 ? 3 : 0) */
    static const uint8_t lut[8] = { 0, 52, 87, 116, 144, 172, 206, 255 };
    return (lut[r] << 16) | (lut[g] << 8) | lut[b];
}

void md_render_palette(uint32_t out[64])
{
    for (int i = 0; i < 64; i++) out[i] = cram_to_rgb(i);
}

/* Rozkoduj piksel kafelka (8×8, 4 bpp, 32 B per kafelek) z VRAM na offset
   bajtowy w kafelku, uwzględniając flip. */
static inline int tile_pixel(uint32_t tile_addr, int x, int y, int hflip, int vflip)
{
    if (vflip) y = 7 - y;
    if (hflip) x = 7 - x;
    /* 4 bpp: 4 bajty na wiersz, 2 piksele na bajt, lewy = górne 4 bity */
    uint8_t byte = md.vdp.vram[(tile_addr + y * 4 + (x >> 1)) & 0xFFFF];
    return (x & 1) ? (byte & 0xF) : (byte >> 4);
}

/* Rozmiar nametable z reg 16 */
static void plane_size(int *w_cells, int *h_cells)
{
    int hs = md.vdp.regs[16] & 0x03;
    int vs = (md.vdp.regs[16] >> 4) & 0x03;
    *w_cells = (hs == 0) ? 32 : (hs == 1) ? 64 : 128;
    *h_cells = (vs == 0) ? 32 : (vs == 1) ? 64 : 128;
}

/* Tablice 2-pikselowe: bajt VRAM (2 piksele 4 bpp) → 16 bitów wyjścia
 * (2 indeksy po LUT) dla każdej z 4 palet. Wersja „opaque" zamienia piksel 0
 * na kolor tła (plan B rysowany bez warunków i bez memsetu), wersja „masked"
 * daje 0 dla przezroczystych + maskę bitową (plan A przez and/or na longach).
 * Przebudowywane, gdy zmieni się LUT albo kolor tła (rzadko). */
static uint16_t s_opq[4][256], s_opq_f[4][256];     /* opaque, normal / hflip */
static uint16_t s_msk_px[4][256], s_msk_px_f[4][256];
static uint8_t  s_tab_lut[64];
static int      s_tab_bg = -1;

/* Wartości tablic i longi są w KOLEJNOŚCI PAMIĘCI (pierwszy piksel = niższy
   adres): na 68k (big-endian) to (a<<8)|b, na x86 (PC, check-render) odwrotnie. */
#if defined(__m68k__) || defined(__BIG_ENDIAN__) || \
    (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
#define PAIR16(first, second) ((uint16_t)(((first) << 8) | (second)))
#define PAIR32(first16, second16) ((((uint32_t)(first16)) << 16) | (second16))
#else
#define PAIR16(first, second) ((uint16_t)(((second) << 8) | (first)))
#define PAIR32(first16, second16) ((((uint32_t)(second16)) << 16) | (first16))
#endif

static uint32_t s_tab_gen = 0;    /* rośnie przy każdej przebudowie tablic (unieważnia pamięci podręczne planów) */
static void build_tables(uint8_t bg)
{
    if (s_tab_bg == bg && memcmp(s_tab_lut, md_render_index_lut, 64) == 0) return;
    memcpy(s_tab_lut, md_render_index_lut, 64);
    s_tab_bg = bg;
    s_tab_gen++;
    for (int pal = 0; pal < 4; pal++) {
        for (int b = 0; b < 256; b++) {
            int hi = b >> 4, lo = b & 0xF;           /* hi = lewy piksel */
            uint8_t chi = hi ? LUT(pal * 16 + hi) : 0;
            uint8_t clo = lo ? LUT(pal * 16 + lo) : 0;
            uint8_t ohi = hi ? chi : bg, olo = lo ? clo : bg;
            s_opq[pal][b]      = PAIR16(ohi, olo);
            s_opq_f[pal][b]    = PAIR16(olo, ohi);
            s_msk_px[pal][b]   = PAIR16(chi, clo);
            s_msk_px_f[pal][b] = PAIR16(clo, chi);
        }
    }
}

/* Zapis/odczyt longa pod dowolny adres: 68020+ i x86 obsługują niewyrównane
   dostępy sprzętowo. NIE przez memcpy – gcc m68k robi z niego zapis na stos
   i 8 kopii bajtowych na wiersz (asm sprawdzony 29.11.2026). may_alias:
   bez konfliktu z regułami aliasowania dla bufora uint8_t. */
typedef uint32_t __attribute__((may_alias)) u32_alias;
static inline void put32(uint8_t *p, uint32_t v)
{
    *(u32_alias *)p = v;
}
static inline uint32_t get32(const uint8_t *p)
{
    return *(const u32_alias *)p;
}

/* Render jednej warstwy (A albo B) do wybranego bufora – wersja per-cell.
 *
 * Optymalizacja: zewnętrzna pętla po komórkach 8×8 (40×28 = 1120), wewnętrzna
 * 8 pikseli przez tablice 2-pikselowe: 4 odczyty + 2 zapisy longów, bez
 * rozgałęzień. opaque=1 (plan B): przezroczyste = kolor tła, bez memsetu.
 * opaque=0 (plan A): maska and/or. priority_want ≥ 0 tylko w ścieżce wolnej.
 */
/* Jeden wiersz kafelka (4 bajty VRAM) → 8 pikseli wyjścia. Dwie wersje
   (opaque / maska), obie wymuszone inline: gcc -O2 zrobił z poprzedniej
   wspólnej funkcji `jsr cell_row.part.0` na każdy wiersz (29.11.2026). */
#define ALWAYS_INLINE static inline __attribute__((always_inline))

ALWAYS_INLINE void cell_row_opq(uint8_t *dst, const uint8_t *row, const uint16_t *t, int hflip)
{
    uint32_t v0, v1;
    if (hflip) {
        v0 = PAIR32(t[row[3]], t[row[2]]);
        v1 = PAIR32(t[row[1]], t[row[0]]);
    } else {
        v0 = PAIR32(t[row[0]], t[row[1]]);
        v1 = PAIR32(t[row[2]], t[row[3]]);
    }
    put32(dst, v0); put32(dst + 4, v1);
}

/* Maska z wartości (indeks 0 = przezroczysty): bajt ≠ 0 → 0xFF. Indeksy są
   6-bitowe (0..63) po LUT, więc OR 6 przesunięć + mnożenie przez 0xFF daje
   maskę bajtową bez tablic. */
ALWAYS_INLINE void cell_row_msk(uint8_t *dst, const uint8_t *row, const uint16_t *t, int hflip)
{
    uint32_t v0, v1;
    if (hflip) {
        v0 = PAIR32(t[row[3]], t[row[2]]);
        v1 = PAIR32(t[row[1]], t[row[0]]);
    } else {
        v0 = PAIR32(t[row[0]], t[row[1]]);
        v1 = PAIR32(t[row[2]], t[row[3]]);
    }
    if (v0) {
        uint32_t b = v0 | (v0 >> 1) | (v0 >> 2) | (v0 >> 3) | (v0 >> 4) | (v0 >> 5) | (v0 >> 6);
        uint32_t m0 = (b & 0x01010101UL) * 0xFFU;
        put32(dst, (get32(dst) & ~m0) | v0);
    }
    if (v1) {
        uint32_t b = v1 | (v1 >> 1) | (v1 >> 2) | (v1 >> 3) | (v1 >> 4) | (v1 >> 5) | (v1 >> 6);
        uint32_t m1 = (b & 0x01010101UL) * 0xFFU;
        put32(dst + 4, (get32(dst + 4) & ~m1) | v1);
    }
}

/* Kolejność pasami 8 linii × komórka: wpis nametable i 32 B kafelka czytane
 * raz na komórkę (nie 8× jak linia po linii) – na 060 liczy się dotykanie
 * pamięci (VRAM 64 KB + bufor 72 KB ≫ L1 8 KB), nie arytmetyka. */
/* Render linii [py_start, py_end) warstwy do bufora `out`, którego wiersz 0
 * odpowiada linii ekranu py_start (pas w L1 albo cała klatka). */
static uint32_t s_high_cells;   /* ile komórek „high" widział ostatni przebieg prio_want=-1/0 */
/* Statystyka (diagnostyka wydajności): pełne komórki i puste kafelki planów
   B (0) i A (1) w pierwszych przebiegach; s_cnt = -1 → nie licz. */
uint32_t md_stat_cells[2], md_stat_empty[2], md_stat_unaligned[2], md_stat_frames;
static int s_cnt = -1;
int md_render_emptyskip = 1;   /* 0 = jak przed 30.11.2026 (opcja NOEMPTYSKIP, porównanie) */

/* Kafelek cały przezroczysty (32 B zer)? Tańsze niż 8 wierszy z tablicami. */
ALWAYS_INLINE int tile_empty(const uint8_t *t)
{
    return (get32(t) | get32(t + 4) | get32(t + 8) | get32(t + 12) |
            get32(t + 16) | get32(t + 20) | get32(t + 24) | get32(t + 28)) == 0;
}

/* Siatka „coś narysowano tu po planie B” (bloki 8×8 ekranu, 30.11.2026).
   Komórki „high” planu B są już narysowane w przebiegu 1 (plan B cały);
   drugi raz trzeba je rysować tylko tam, gdzie potem rysował plan A (niski)
   albo niski sprite. W kasynie (ściany „high”) drugi przebieg kosztował
   1,7 ms na klatkę. s_touch_mode: 1 = zaznaczaj (A-low, S-low), 2 = sprawdzaj
   (B-high), 0 = nic. */
#define TB_W (W / 8)
#define TB_H (H / 8)
static uint8_t s_touch[TB_H][TB_W];
static int     s_touch_mode = 0;
int            md_render_touchskip = 1;     /* 0 = jak wcześniej (porównanie) */
uint32_t       md_stat_bhigh_drawn, md_stat_bhigh_skipped;

static inline void touch_mark(int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 > W - 1) x1 = W - 1; if (y1 > H - 1) y1 = H - 1;
    if (x0 > x1 || y0 > y1) return;
    for (int by = y0 >> 3; by <= (y1 >> 3); by++)
        for (int bx = x0 >> 3; bx <= (x1 >> 3); bx++) s_touch[by][bx] = 1;
}
static inline int touch_any(int x0, int y0, int x1, int y1)
{
    if (x0 < 0) x0 = 0; if (y0 < 0) y0 = 0;
    if (x1 > W - 1) x1 = W - 1; if (y1 > H - 1) y1 = H - 1;
    for (int by = y0 >> 3; by <= (y1 >> 3); by++)
        for (int bx = x0 >> 3; bx <= (x1 >> 3); bx++) if (s_touch[by][bx]) return 1;
    return 0;
}

static void render_plane_fast(uint8_t *out, int py_start, int py_end, uint32_t nt_base,
                              int scroll_x, int scroll_y, int opaque, int prio_want)
{
    int wc, hc;
    plane_size(&wc, &hc);
    int mask_x = wc * 8 - 1;
    int mask_y = hc * 8 - 1;
    const uint8_t *vram = md.vdp.vram;

    int sx_start = (-scroll_x) & mask_x;
    int left_partial = (8 - (sx_start & 7)) & 7;   /* 0..7 pikseli przed pierwszą pełną komórką */
    int full_cells = (W - left_partial) / 8;
    int right_partial = W - left_partial - full_cells * 8;

    for (int py = py_start; py < py_end; ) {
        int sy = (py + scroll_y) & mask_y;
        int cy = sy >> 3;
        int ty0 = sy & 7;
        int lines = 8 - ty0;
        if (py + lines > py_end) lines = py_end - py;
        uint32_t row_base = nt_base + cy * wc * 2;

        /* Krawędzie (≤ 7 px z każdej strony) – per piksel, per linia; przy
           zaznaczaniu krawędzie zaznaczamy całe (zachowawczo) */
        if (s_touch_mode == 1) {
            if (left_partial)  touch_mark(0, py, left_partial - 1, py + lines - 1);
            if (right_partial) touch_mark(W - right_partial, py, W - 1, py + lines - 1);
        }
        for (int l = 0; l < lines; l++) {
            int ty = ty0 + l;
            uint8_t *line_out = out + (py - py_start + l) * W;
            for (int px = 0; px < left_partial; px++) {
                int sx = (px - scroll_x) & mask_x;
                uint32_t nt_off = row_base + ((sx >> 3) * 2);
                uint16_t ent = ((uint16_t)vram[nt_off & 0xFFFF] << 8) | vram[(nt_off + 1) & 0xFFFF];
                if (prio_want >= 0 && ((ent >> 15) & 1) != prio_want) continue;
                int pix = tile_pixel((ent & 0x7FF) * 32, sx & 7, ty, (ent >> 11) & 1, (ent >> 12) & 1);
                if (pix) line_out[px] = LUT(((ent >> 13) & 3) * 16 + pix);
                else if (opaque) line_out[px] = (uint8_t)s_tab_bg;
            }
            for (int px = W - right_partial; px < W; px++) {
                int sx = (px - scroll_x) & mask_x;
                uint32_t nt_off = row_base + ((sx >> 3) * 2);
                uint16_t ent = ((uint16_t)vram[nt_off & 0xFFFF] << 8) | vram[(nt_off + 1) & 0xFFFF];
                if (prio_want >= 0 && ((ent >> 15) & 1) != prio_want) continue;
                int pix = tile_pixel((ent & 0x7FF) * 32, sx & 7, ty, (ent >> 11) & 1, (ent >> 12) & 1);
                if (pix) line_out[px] = LUT(((ent >> 13) & 3) * 16 + pix);
                else if (opaque) line_out[px] = (uint8_t)s_tab_bg;
            }
        }

        /* Pełne komórki: wpis raz, kafelek raz, `lines` wierszy wyjścia */
        uint8_t *band_out = out + (py - py_start) * W + left_partial;
        int sx = (left_partial - scroll_x) & mask_x;
        for (int c = 0; c < full_cells; c++) {
            uint32_t nt_off = row_base + ((sx >> 3) * 2);
            uint16_t ent = ((uint16_t)vram[nt_off & 0xFFFF] << 8) | vram[(nt_off + 1) & 0xFFFF];
            s_high_cells += ent >> 15;
            if (prio_want >= 0 && ((ent >> 15) & 1) != prio_want) { sx = (sx + 8) & mask_x; continue; }
            int pal = (ent >> 13) & 3;
            int hflip = (ent & 0x0800) != 0;
            const uint8_t *tile = vram + ((ent & 0x7FF) * 32);
            uint8_t *dst = band_out + c * 8;
            if (s_cnt >= 0) md_stat_cells[s_cnt]++;
            if (md_render_emptyskip && tile_empty(tile)) {   /* pusty kafelek: tło albo nic */
                if (s_cnt >= 0) md_stat_empty[s_cnt]++;
                if (opaque) {
                    uint32_t bgl = (uint32_t)s_tab_bg * 0x01010101UL;
                    for (int l = 0; l < lines; l++, dst += W) { put32(dst, bgl); put32(dst + 4, bgl); }
                }
                sx = (sx + 8) & mask_x;
                continue;
            }
            if (s_touch_mode) {
                int x0 = left_partial + c * 8;
                if (s_touch_mode == 1) touch_mark(x0, py, x0 + 7, py + lines - 1);
                else if (!touch_any(x0, py, x0 + 7, py + lines - 1)) {   /* B-high: nic nie przykryło */
                    md_stat_bhigh_skipped++;
                    sx = (sx + 8) & mask_x;
                    continue;
                } else md_stat_bhigh_drawn++;
            }
            const uint8_t *row = (ent & 0x1000) ? tile + (7 - ty0) * 4 : tile + ty0 * 4;
            int step = (ent & 0x1000) ? -4 : 4;    /* vflip: wiersze od 7-ty0 w dół */
            if (opaque) {
                const uint16_t *t = hflip ? s_opq_f[pal] : s_opq[pal];
                if (hflip) for (int l = 0; l < lines; l++, row += step, dst += W) cell_row_opq(dst, row, t, 1);
                else       for (int l = 0; l < lines; l++, row += step, dst += W) cell_row_opq(dst, row, t, 0);
            } else {
                const uint16_t *t = hflip ? s_msk_px_f[pal] : s_msk_px[pal];
                if (hflip) for (int l = 0; l < lines; l++, row += step, dst += W) cell_row_msk(dst, row, t, 1);
                else       for (int l = 0; l < lines; l++, row += step, dst += W) cell_row_msk(dst, row, t, 0);
            }
            sx = (sx + 8) & mask_x;
        }
        py += lines;
    }
}

/* Stara wersja per-cell z rozgałęzieniem na piksel (zostaje dla priority_want). */
static void render_plane(uint8_t *out, uint32_t nt_base,
                         int scroll_x, int scroll_y, int priority_want) __attribute__((unused));
static void render_plane(uint8_t *out, uint32_t nt_base,
                         int scroll_x, int scroll_y, int priority_want)
{
    int wc, hc;
    plane_size(&wc, &hc);
    int mask_x = wc * 8 - 1;
    int mask_y = hc * 8 - 1;

    /* Iteracja per linia (dla scroll_y per-pixel), ale wewnątrz linii per-cell */
    for (int py = 0; py < H; py++) {
        int sy = (py + scroll_y) & mask_y;
        int cy = sy >> 3;
        int ty = sy & 7;

        uint8_t *line_out = out + py * W;

        /* Zaczyna od lewego piksela (po ewentualnym szarpnięciu scroll_x),
         * potem iteruje cell po cell. Pierwsza i ostatnia cell mogą być
         * częściowe. Dla uproszczenia iterujemy per piksel na krawędziach,
         * a środek szybką pętlą. */
        int sx_start = (-scroll_x) & mask_x;
        int left_partial = 8 - (sx_start & 7);
        if (left_partial == 8) left_partial = 0;

        int px = 0;

        /* Lewa częściowa cell (jeśli scroll nie wyrównany) */
        while (px < W && left_partial > 0) {
            int sx = (px - scroll_x) & mask_x;
            int cx = sx >> 3;
            int tx = sx & 7;
            uint32_t nt_off = nt_base + ((cy * wc + cx) * 2);
            uint16_t ent = ((uint16_t)md.vdp.vram[nt_off & 0xFFFF] << 8) |
                           md.vdp.vram[(nt_off + 1) & 0xFFFF];
            int prio   = (ent >> 15) & 1;
            int pal    = (ent >> 13) & 3;
            int vflip  = (ent >> 12) & 1;
            int hflip  = (ent >> 11) & 1;
            int tile_i = ent & 0x7FF;
            uint32_t tile_addr = tile_i * 32;
            int pix = tile_pixel(tile_addr, tx, ty, hflip, vflip);
            if (pix != 0 && (priority_want < 0 || prio == priority_want)) {
                line_out[px] = LUT(pal * 16 + pix);
            }
            px++;
            left_partial--;
        }

        /* Główna pętla: per cell, 8 pikseli każda */
        while (px + 8 <= W) {
            int sx = (px - scroll_x) & mask_x;
            int cx = sx >> 3;
            uint32_t nt_off = nt_base + ((cy * wc + cx) * 2);
            uint16_t ent = ((uint16_t)md.vdp.vram[nt_off & 0xFFFF] << 8) |
                           md.vdp.vram[(nt_off + 1) & 0xFFFF];
            int prio   = (ent >> 15) & 1;
            uint8_t pal16 = (uint8_t)(((ent >> 13) & 3) * 16);
            int vflip  = (ent >> 12) & 1;
            int hflip  = (ent >> 11) & 1;
            int tile_i = ent & 0x7FF;
            uint32_t tile_addr = tile_i * 32;

            if (priority_want >= 0 && prio != priority_want) {
                px += 8;
                continue;
            }

            /* Rozkład pikseli w jednym wierszu kafelka (zapisane w 4 bajtach) */
            int yy = vflip ? (7 - ty) : ty;
            uint32_t row_addr = (tile_addr + yy * 4) & 0xFFFC;
            uint8_t b0 = md.vdp.vram[row_addr];
            uint8_t b1 = md.vdp.vram[row_addr + 1];
            uint8_t b2 = md.vdp.vram[row_addr + 2];
            uint8_t b3 = md.vdp.vram[row_addr + 3];

            uint8_t p[8];
            if (hflip) {
                p[7] = b0 >> 4; p[6] = b0 & 0xF;
                p[5] = b1 >> 4; p[4] = b1 & 0xF;
                p[3] = b2 >> 4; p[2] = b2 & 0xF;
                p[1] = b3 >> 4; p[0] = b3 & 0xF;
            } else {
                p[0] = b0 >> 4; p[1] = b0 & 0xF;
                p[2] = b1 >> 4; p[3] = b1 & 0xF;
                p[4] = b2 >> 4; p[5] = b2 & 0xF;
                p[6] = b3 >> 4; p[7] = b3 & 0xF;
            }

            for (int i = 0; i < 8; i++) {
                if (p[i]) line_out[px + i] = LUT(pal16 | p[i]);
            }
            px += 8;
        }

        /* Prawa częściowa cell */
        while (px < W) {
            int sx = (px - scroll_x) & mask_x;
            int cx = sx >> 3;
            int tx = sx & 7;
            uint32_t nt_off = nt_base + ((cy * wc + cx) * 2);
            uint16_t ent = ((uint16_t)md.vdp.vram[nt_off & 0xFFFF] << 8) |
                           md.vdp.vram[(nt_off + 1) & 0xFFFF];
            int prio   = (ent >> 15) & 1;
            int pal    = (ent >> 13) & 3;
            int vflip  = (ent >> 12) & 1;
            int hflip  = (ent >> 11) & 1;
            int tile_i = ent & 0x7FF;
            uint32_t tile_addr = tile_i * 32;
            int pix = tile_pixel(tile_addr, tx, ty, hflip, vflip);
            if (pix != 0 && (priority_want < 0 || prio == priority_want)) {
                line_out[px] = LUT(pal * 16 + pix);
            }
            px++;
        }
    }
}

/* Sprite'y dla linii [py_start, py_end) do bufora, którego wiersz 0 = py_start.
   Lista sprite'ów przechodzona raz na pas; sprite'y spoza pasa pomijane. */
/* Kolejność listy sprite'ów (link od 0 do 0, najwyżej 80). Na VDP Mega Drive
   WCZEŚNIEJSZY sprite na liście jest na wierzchu, więc rysujemy od końca
   (późniejszy rysowany pierwszy, wcześniejszy go przykrywa). Wcześniej było
   w kolejności listy: wybuchy pod pojazdami (zgłoszenie użytkownika 30.11.2026). */
static int sprite_order(uint32_t sat, uint8_t order[80])
{
    int n = 0, idx = 0;
    do {
        uint32_t entry = sat + idx * 8;
        if (entry + 7 >= 0x10000) break;
        order[n++] = (uint8_t)idx;
        uint8_t link = md.vdp.vram[entry + 3];
        if (link == 0 || n >= 80) break;
        idx = link;
    } while (1);
    return n;
}

static void render_sprites_band(uint8_t *out, int py_start, int py_end, int priority_want)
{
    uint32_t sat = ((uint32_t)(md.vdp.regs[5] & 0x7F)) << 9;
    uint8_t order[80];
    int n = sprite_order(sat, order);
    for (int oi = n - 1; oi >= 0; oi--) {
        int sprite_idx = order[oi];
        uint32_t entry = sat + sprite_idx * 8;
        uint16_t y_raw   = ((uint16_t)md.vdp.vram[entry] << 8) | md.vdp.vram[entry + 1];
        uint8_t  size_b  = md.vdp.vram[entry + 2];
        uint16_t attr    = ((uint16_t)md.vdp.vram[entry + 4] << 8) | md.vdp.vram[entry + 5];
        uint16_t x_raw   = ((uint16_t)md.vdp.vram[entry + 6] << 8) | md.vdp.vram[entry + 7];
        int sx = (x_raw & 0x1FF) - 128;
        int sy = (y_raw & 0x3FF) - 128;
        int hcells = ((size_b >> 2) & 3) + 1;
        int vcells = (size_b & 3) + 1;
        int prio   = (attr >> 15) & 1;
        int pal    = (attr >> 13) & 3;
        int vflip  = (attr >> 12) & 1;
        int hflip  = (attr >> 11) & 1;
        int tile0  = attr & 0x7FF;

        if ((priority_want < 0 || prio == priority_want) &&
            sy < py_end && sy + vcells * 8 > py_start) {
            for (int cy = 0; cy < vcells; cy++) {
                int cell_y = sy + cy * 8;
                if (cell_y >= py_end || cell_y + 8 <= py_start) continue;
                for (int cx = 0; cx < hcells; cx++) {
                    int tile_cx = hflip ? (hcells - 1 - cx) : cx;
                    int tile_cy = vflip ? (vcells - 1 - cy) : cy;
                    uint32_t ti = (tile0 + tile_cx * vcells + tile_cy) & 0x7FF;
                    uint32_t tile_addr = ti * 32;
                    for (int ty = 0; ty < 8; ty++) {
                        int py = cell_y + ty;
                        if (py < py_start || py >= py_end) continue;
                        uint8_t *line_out = out + (py - py_start) * W;
                        for (int tx = 0; tx < 8; tx++) {
                            int px = sx + cx * 8 + tx;
                            if (px < 0 || px >= W) continue;
                            int pix = tile_pixel(tile_addr, tx, ty, hflip, vflip);
                            if (pix == 0) continue;
                            line_out[px] = LUT(pal * 16 + pix);
                        }
                    }
                }
            }
        }
    }
}

static void render_sprites(uint8_t *out, int priority_want)
{
    render_sprites_band(out, 0, H, priority_want);
}

/* Sprite'y per komórka 8×8: komórki w całości na ekranie przez tablice
   2-pikselowe i maskę (jak plan A), komórki na krawędzi per piksel.
   Wcześniejszy sprite na liście jest na wierzchu: rysujemy od końca listy
   (sprite_order). */
/* Bit 7 piksela = piksel planu wysokiego (md_render_hibit, droga linia po linii): niskie
   sprite'y go nie zasłaniają – to samo co kolejność „sprite'y niskie, potem plany wysokie”. */
static int s_spr_protect = 0;
ALWAYS_INLINE void cell_row_msk_lo(uint8_t *dst, const uint8_t *row, const uint16_t *t, int hflip)
{
    uint32_t v0, v1;
    if (hflip) { v0 = PAIR32(t[row[3]], t[row[2]]); v1 = PAIR32(t[row[1]], t[row[0]]); }
    else       { v0 = PAIR32(t[row[0]], t[row[1]]); v1 = PAIR32(t[row[2]], t[row[3]]); }
    if (v0) {
        uint32_t b = v0 | (v0 >> 1) | (v0 >> 2) | (v0 >> 3) | (v0 >> 4) | (v0 >> 5) | (v0 >> 6);
        uint32_t d = get32(dst);
        uint32_t m0 = ((b & 0x01010101UL) & ~((d >> 7) & 0x01010101UL)) * 0xFFU;
        put32(dst, (d & ~m0) | (v0 & m0));
    }
    if (v1) {
        uint32_t b = v1 | (v1 >> 1) | (v1 >> 2) | (v1 >> 3) | (v1 >> 4) | (v1 >> 5) | (v1 >> 6);
        uint32_t d = get32(dst + 4);
        uint32_t m1 = ((b & 0x01010101UL) & ~((d >> 7) & 0x01010101UL)) * 0xFFU;
        put32(dst + 4, (d & ~m1) | (v1 & m1));
    }
}

/* Limity sprite'ów na linię jak w VDP i we wzorcu (md/vdp_ref.c; Contra 1.12.2026, Sega Retro:
   20 sprite'ów / 320 pikseli w H40, 16 / 256 w H32; sprite z X = 0 po sprite'cie z X ≠ 0 maskuje
   resztę linii). Dla każdej linii granica w kolejności listy: sprite'y o pozycji < s_lim_pos
   rysowane całe, sprite na pozycji s_lim_pos – tylko komórki < s_lim_cells (licząc od lewej),
   dalsze wcale. 255 = bez ograniczenia. Liczone raz na wywołanie: zliczanie sprite'ów i pikseli
   na linię, dokładny przebieg po liście tylko dla linii ponad limitem albo ze sprite'em X = 0. */
int md_render_spr_limits = 1;                     /* opcja NOSPRLIMITS (porównanie) */
static uint8_t s_lim_pos[256], s_lim_cells[256];
static int     s_lim_any = 0;
uint32_t md_stat_lim_lines = 0;
static int s_lim_need = 1;                        /* 1 = policz w najbliższym wywołaniu (raz na klatkę) */
static void sprite_limits(uint32_t sat, const uint8_t *order, int n)
{
    /* Krok 1 (tani): sumy różnicowe – sprite'y, piksele i sprite'y z X = 0 na linię.
       Krok 2: dokładna pętla po liście (jak w md/vdp_ref.c) tylko dla linii, które mogą
       przekroczyć limit albo mieć maskowanie (X = 0 i co najmniej 2 sprite'y). */
    const uint8_t *vram = md.vdp.vram;
    int h40 = (md.vdp.regs[12] & 0x81) != 0;
    int maxline = h40 ? 20 : 16, maxpix = h40 ? 320 : 256;
    static int16_t sy_[80], hh_[80], hc_[80];
    static uint8_t x0_[80];
    static int16_t dc[257], dp[257], dx[257];
    memset(s_lim_pos, 255, sizeof s_lim_pos);
    s_lim_any = 0;
    if (!md_render_spr_limits) return;
    memset(dc, 0, sizeof dc); memset(dp, 0, sizeof dp); memset(dx, 0, sizeof dx);
    for (int oi = 0; oi < n; oi++) {
        uint32_t e = sat + (uint32_t)order[oi] * 8;
        int sy = ((((uint16_t)vram[e & 0xFFFF] << 8) | vram[(e + 1) & 0xFFFF]) & 0x1FF) - 128;
        uint8_t sz = vram[(e + 2) & 0xFFFF];
        int h = ((sz & 3) + 1) * 8, hc = ((sz >> 2) & 3) + 1;
        int x0 = ((((uint16_t)vram[(e + 6) & 0xFFFF] << 8) | vram[(e + 7) & 0xFFFF]) & 0x1FF) == 0;
        sy_[oi] = (int16_t)sy; hh_[oi] = (int16_t)h; hc_[oi] = (int16_t)hc; x0_[oi] = (uint8_t)x0;
        int a = sy < 0 ? 0 : sy, b = sy + h > 240 ? 240 : sy + h;
        if (a >= b) continue;
        dc[a]++; dc[b]--; dp[a] = (int16_t)(dp[a] + hc * 8); dp[b] = (int16_t)(dp[b] - hc * 8);
        if (x0) { dx[a]++; dx[b]--; }
    }
    int c = 0, px = 0, xz = 0;
    for (int y = 0; y < 240; y++) {
        c += dc[y]; px += dp[y]; xz += dx[y];
        if (c <= maxline && px <= maxpix && !(xz && c > 1)) continue;
        int nline = 0, p = 0, seen = 0, lp = 255, lc = 0;
        for (int oi = 0; oi < n; oi++) {
            if (y < sy_[oi] || y >= sy_[oi] + hh_[oi]) continue;
            if (nline >= maxline) { lp = oi; lc = 0; break; }
            nline++;
            if (x0_[oi]) { if (seen) { lp = oi; lc = 0; break; } }
            else seen = 1;
            int rem = (maxpix - p + 7) >> 3;
            if (hc_[oi] > rem) { lp = oi; lc = rem; break; }
            p += hc_[oi] * 8;
            if (p >= maxpix) { lp = oi + 1; lc = 0; break; }
        }
        if (lp != 255 && lp < n) { s_lim_pos[y] = (uint8_t)lp; s_lim_cells[y] = (uint8_t)lc; s_lim_any = 1; md_stat_lim_lines++; }
    }
}

/* Czy komórka cx (od lewej) sprite'a na pozycji oi listy jest rysowana w linii y. */
ALWAYS_INLINE int sprite_line_ok(int y, int oi, int cx)
{
    int lp = s_lim_pos[y & 255];
    return lp == 255 || oi < lp || (oi == lp && cx < s_lim_cells[y & 255]);
}

/* Pas linii [s_spr_y0, s_spr_y1) (renderer pasami, Contra 1.12.2026) i kolejność sprite'ów
   policzona raz na klatkę (s_spr_ord_n >= 0). Domyślnie cała klatka, kolejność liczona. */
static int s_spr_y0 = 0, s_spr_y1 = H, s_spr_ord_n = -1;
static uint8_t s_spr_ord[80];
/* Jedna warstwa sprite'ów jak w VDP (Contra 1.12.2026): o pikselu decyduje sprite wcześniejszy
   na liście, dopiero jego priorytet porównuje się z planami. Przebieg wysoki rysuje sprite'y
   wysokie po wszystkim, więc wysoki sprite leżący za niskim (dalej na liście) wychodziłby na
   wierzch. Dla takich par (prostokąty nachodzą, niski wcześniej) wysoki sprite rysowany jest
   piksel po pikselu i pomija piksele, w których przedni niski jest nieprzezroczysty – tam
   wynik przebiegów niskich (niski sprite albo plan wysoki nad nim) jest już poprawny. */
int md_render_spr_band = 0;    /* próba 1.12.2026: pasy 8/16/32 wolniej (10,4/9,6/9,3 vs 9,0 ms) */
uint32_t md_dbg_spr_n, md_dbg_spr_drawn, md_dbg_spr_cells, md_dbg_spr_rows;
int md_dbg_spr_nodraw = 0;                        /* pomiar: pętla bez rysowania komórek */                      /* opcja SPRBAND=n (0 = bez pasów) */
int md_render_spr_layer = 1;                      /* opcja NOSPRLAYER (porównanie) */
uint32_t md_stat_spr_layer = 0;                   /* wysokie sprite'y rysowane z zasłanianiem przez niskie */
static int16_t s_sl_x[80], s_sl_y[80];
static uint8_t s_sl_hc[80], s_sl_vc[80], s_sl_pr[80];
static uint16_t s_sl_attr[80];
/* Piksel (0 = brak) sprite'a na pozycji oi listy w punkcie ekranu (px, py), z limitami linii. */
static int spr_pixel_at(int oi, int px, int py, int lim)
{
    int lx = px - s_sl_x[oi], ly = py - s_sl_y[oi];
    int hc = s_sl_hc[oi], vc = s_sl_vc[oi];
    if (lx < 0 || ly < 0 || lx >= hc * 8 || ly >= vc * 8) return 0;
    int cx = lx >> 3, cy = ly >> 3;
    if (lim && !sprite_line_ok(py, oi, cx)) return 0;
    uint16_t attr = s_sl_attr[oi];
    int vflip = (attr >> 12) & 1, hflip = (attr >> 11) & 1;
    int tcx = hflip ? (hc - 1 - cx) : cx, tcy = vflip ? (vc - 1 - cy) : cy;
    uint32_t ti = ((attr & 0x7FF) + tcx * vc + tcy) & 0x7FF;
    return tile_pixel(ti * 32, lx & 7, ly & 7, hflip, vflip);
}

/* SoR2 faza 4 (2.12.2026): maska miejsc, gdzie rysowały sprite'y (pola 32 px w wierszu,
   bit c = kolumny 32c..32c+31), dla bufora klatki z zachowanymi planami (vdp_lines.inc, pkeep).
   Prostokąt całego sprite'a – ostrożnie (limit sprite'ów na linię też mieści się w nim). */
static uint16_t *s_pk_mark = NULL;
static void pk_mark(int sx, int sy, int w, int h, int cb0, int cb1)
{
    int y0 = sy, y1 = sy + h, x0 = sx, x1 = sx + w;
    if (y0 < cb0) y0 = cb0; if (y1 > cb1) y1 = cb1;
    if (y0 < 0) y0 = 0; if (y1 > H) y1 = H;
    if (x0 < 0) x0 = 0; if (x1 > W) x1 = W;
    if (y0 >= y1 || x0 >= x1) return;
    uint16_t m = (uint16_t)(((2u << ((x1 - 1) >> 5)) - 1) & ~((1u << (x0 >> 5)) - 1));
    for (int y = y0; y < y1; y++) s_pk_mark[y] |= m;
}

static void render_sprites_fast(uint8_t *out, int priority_want)
{
    int protect = s_spr_protect && priority_want == 0;
    uint32_t sat = ((uint32_t)(md.vdp.regs[5] & 0x7F)) << 9;
    const uint8_t *vram = md.vdp.vram;
    uint8_t order_buf[80];
    const uint8_t *order = order_buf;
    int n;
    if (s_spr_ord_n >= 0) { n = s_spr_ord_n; order = s_spr_ord; }
    else n = sprite_order(sat, order_buf);
    const int by0 = s_spr_y0, by1 = s_spr_y1;
    /* limity raz na klatkę: przy pierwszym wywołaniu (niskie albo wszystkie), wysokie korzystają */
    if (s_lim_need || priority_want != 1) { PROBE(8); sprite_limits(sat, order, n); PROBE(9); }
    s_lim_need = (priority_want == 1);
    const int lim = s_lim_any;
    int layer = md_render_spr_layer && priority_want == 1;
    if (layer) {
        int any_low = 0;
        for (int oi = 0; oi < n; oi++) {
            uint32_t e = sat + (uint32_t)order[oi] * 8;
            uint8_t sz = vram[(e + 2) & 0xFFFF];
            s_sl_y[oi] = (int16_t)(((((uint16_t)vram[e & 0xFFFF] << 8) | vram[(e + 1) & 0xFFFF]) & 0x3FF) - 128);
            s_sl_x[oi] = (int16_t)(((((uint16_t)vram[(e + 6) & 0xFFFF] << 8) | vram[(e + 7) & 0xFFFF]) & 0x1FF) - 128);
            s_sl_hc[oi] = (uint8_t)(((sz >> 2) & 3) + 1); s_sl_vc[oi] = (uint8_t)((sz & 3) + 1);
            s_sl_attr[oi] = (uint16_t)(((uint16_t)vram[(e + 4) & 0xFFFF] << 8) | vram[(e + 5) & 0xFFFF]);
            s_sl_pr[oi] = (uint8_t)(s_sl_attr[oi] >> 15);
            any_low |= !s_sl_pr[oi];
        }
        if (!any_low) layer = 0;
    }
    /* sprite'y pasami po md_render_spr_band linii (faza 4, 1.12.2026): fragment bufora klatki
       pasa zostaje w L1, gdy wiele sprite'ów (boss) trafia w te same linie; 0 = cała klatka */
    int sb = md_render_spr_band > 0 ? md_render_spr_band : (by1 - by0);
    for (int cb0 = by0; cb0 < by1; cb0 += sb) {
    const int cb1 = cb0 + sb < by1 ? cb0 + sb : by1;
    for (int oi = n - 1; oi >= 0; oi--) {
        int sprite_idx = order[oi];
        uint32_t entry = sat + sprite_idx * 8;
        uint16_t y_raw   = ((uint16_t)vram[entry] << 8) | vram[entry + 1];
        uint8_t  size_b  = vram[entry + 2];
        uint16_t attr    = ((uint16_t)vram[entry + 4] << 8) | vram[entry + 5];
        uint16_t x_raw   = ((uint16_t)vram[entry + 6] << 8) | vram[entry + 7];
        int sx = (x_raw & 0x1FF) - 128;
        int sy = (y_raw & 0x3FF) - 128;
        int hcells = ((size_b >> 2) & 3) + 1;
        int vcells = (size_b & 3) + 1;
        int prio   = (attr >> 15) & 1;
        int pal    = (attr >> 13) & 3;
        int vflip  = (attr >> 12) & 1;
        int hflip  = (attr >> 11) & 1;
        int tile0  = attr & 0x7FF;

        if ((priority_want < 0 || prio == priority_want) &&
            sy < cb1 && sy + vcells * 8 > cb0 && sx < W && sx + hcells * 8 > 0) {
            if (s_pk_mark) pk_mark(sx, sy, hcells * 8, vcells * 8, cb0, cb1);
            uint8_t fl[80]; int nf = 0;
            if (layer) {
                /* niskie sprite'y przed tym (wcześniej na liście), nachodzące na jego prostokąt */
                for (int j = 0; j < oi; j++) {
                    if (s_sl_pr[j]) continue;
                    if (s_sl_x[j] >= sx + hcells * 8 || s_sl_x[j] + s_sl_hc[j] * 8 <= sx) continue;
                    if (s_sl_y[j] >= sy + vcells * 8 || s_sl_y[j] + s_sl_vc[j] * 8 <= sy) continue;
                    fl[nf++] = (uint8_t)j;
                }
                if (nf) md_stat_spr_layer++;
            }
            const uint16_t *t = hflip ? s_msk_px_f[pal] : s_msk_px[pal];
            for (int cy = 0; cy < vcells; cy++) {
                int cell_y = sy + cy * 8;
                if (cell_y >= cb1 || cell_y + 8 <= cb0) continue;
                int tile_cy = vflip ? (vcells - 1 - cy) : cy;
                for (int cx = 0; cx < hcells; cx++) {
                    int cell_x = sx + cx * 8;
                    if (cell_x >= W || cell_x + 8 <= 0) continue;
                    int tile_cx = hflip ? (hcells - 1 - cx) : cx;
                    uint32_t ti = (tile0 + tile_cx * vcells + tile_cy) & 0x7FF;
                    const uint8_t *tile = vram + ti * 32;
                    md_dbg_spr_cells++;
                    if (md_dbg_spr_nodraw) continue;
                    if (s_touch_mode == 1) touch_mark(cell_x, cell_y, cell_x + 7, cell_y + 7);
                    int y0 = cell_y < cb0 ? cb0 - cell_y : 0;
                    int y1 = cell_y + 8 > cb1 ? cb1 - cell_y : 8;
                    if (nf) {                          /* komórka pod przednim niskim sprite'em? */
                        int hit = 0;
                        for (int f = 0; f < nf && !hit; f++) {
                            int j = fl[f];
                            hit = s_sl_x[j] < cell_x + 8 && s_sl_x[j] + s_sl_hc[j] * 8 > cell_x &&
                                  s_sl_y[j] < cell_y + 8 && s_sl_y[j] + s_sl_vc[j] * 8 > cell_y;
                        }
                        if (hit) {                     /* piksel po pikselu, z zasłanianiem */
                            for (int ty = y0; ty < y1; ty++) {
                                int py = cell_y + ty;
                                if (lim && !sprite_line_ok(py, oi, cx)) continue;
                                uint8_t *line_out = out + py * W;
                                for (int tx = 0; tx < 8; tx++) {
                                    int px = cell_x + tx;
                                    if (px < 0 || px >= W) continue;
                                    int v = tile_pixel(ti * 32, tx, ty, hflip, vflip);
                                    if (!v) continue;
                                    int hidden = 0;
                                    for (int f = 0; f < nf && !hidden; f++) hidden = spr_pixel_at(fl[f], px, py, lim) != 0;
                                    if (!hidden) line_out[px] = LUT(pal * 16 + v);
                                }
                            }
                            continue;
                        }
                    }
                    if (cell_x >= 0 && cell_x + 8 <= W) {
                        /* komórka w całości w poziomie – szybka ścieżka */
                        uint8_t *dst = out + (cell_y + y0) * W + cell_x;
                        for (int ty = y0; ty < y1; ty++, dst += W) {
                            if (lim && !sprite_line_ok(cell_y + ty, oi, cx)) continue;
                            const uint8_t *row = tile + (vflip ? (7 - ty) : ty) * 4;
                            if (protect) cell_row_msk_lo(dst, row, t, hflip);
                            else if (hflip) cell_row_msk(dst, row, t, 1);
                            else       cell_row_msk(dst, row, t, 0);
                        }
                    } else {
                        /* komórka przy krawędzi ekranu: wiersz liczony tablicami (jak w szybkiej
                           ścieżce) do bufora, kopiowane tylko widoczne piksele (faza 4: wcześniej
                           tile_pixel na każdy piksel – boss przy krawędzi ~15 µs na komórkę) */
                        int txa = cell_x < 0 ? -cell_x : 0, txb = cell_x + 8 > W ? W - cell_x : 8;
                        for (int ty = y0; ty < y1; ty++) {
                            if (lim && !sprite_line_ok(cell_y + ty, oi, cx)) continue;
                            uint8_t *line_out = out + (cell_y + ty) * W;
                            const uint8_t *row = tile + (vflip ? (7 - ty) : ty) * 4;
                            uint8_t tmp[8];
                            put32(tmp, 0); put32(tmp + 4, 0);
                            cell_row_opq(tmp, row, t, hflip);
                            for (int tx = txa; tx < txb; tx++) {
                                uint8_t v = tmp[tx];
                                if (v && !(protect && (line_out[cell_x + tx] & 0x80))) line_out[cell_x + tx] = v;
                            }
                        }
                    }
                }
            }
        }
    }
    }                                               /* koniec pasa sprite'ów */
}

/* --- Okno (plan W, rejestry 3, 17, 18; RoboCop vs Terminator 1.12.2026) ----
 * Okno zastępuje plan A: linia z zakresu pionowego (R18) jest oknem na całej
 * szerokości, w pozostałych liniach oknem są kolumny z zakresu poziomego (R17).
 * Plan okna nie przewija się; tablica nazw (R3) ma 64 komórki szerokości w H40
 * (32 w H32). RoboCop: R17 = 0, R18 = $03 (linie 0–23, pasek LIFE), w menu $9C
 * (od linii 224 = brak). */
static int  win_x_in(int px)
{
    int pos = (md.vdp.regs[17] & 0x1F) * 16;
    return (md.vdp.regs[17] & 0x80) ? (px >= pos) : (px < pos);
}
static int  win_y_in(int py)
{
    int pos = (md.vdp.regs[18] & 0x1F) * 8;
    return (md.vdp.regs[18] & 0x80) ? (py >= pos) : (py < pos);
}
static int  win_in(int px, int py) { return win_y_in(py) || win_x_in(px); }
static uint32_t win_nt(void)
{
    return (md.vdp.regs[12] & 0x81) ? ((uint32_t)(md.vdp.regs[3] & 0x3C) << 10)
                                     : ((uint32_t)(md.vdp.regs[3] & 0x3E) << 10);
}
static int win_wc(void) { return (md.vdp.regs[12] & 0x81) ? 64 : 32; }
/* Czy jakaś kolumna jest oknem w liniach spoza zakresu pionowego. */
static int win_has_cols(void) { return win_x_in(0) || win_x_in(W - 1); }

static int win_pixel(int px, int py, int *prio)
{
    uint32_t nt_off = win_nt() + (((py >> 3) * win_wc() + (px >> 3)) * 2);
    uint16_t ent = ((uint16_t)md.vdp.vram[nt_off & 0xFFFF] << 8) | md.vdp.vram[(nt_off + 1) & 0xFFFF];
    *prio = (ent >> 15) & 1;
    int pix = tile_pixel((ent & 0x7FF) * 32, px & 7, py & 7, (ent >> 11) & 1, (ent >> 12) & 1);
    return pix ? ((ent >> 13) & 3) * 16 + pix : 0;
}

/* Okno w liniach [y0, y1) (całe linie), komórkami przez tablice z maską (jak
   plan A). prio_want 0/1. Liczy komórki „high” (s_high_cells) w przebiegu 0. */
static void render_window_lines(uint8_t *out, int y0, int y1, int prio_want)
{
    const uint8_t *vram = md.vdp.vram;
    uint32_t nt = win_nt();
    int wc = win_wc();
    for (int py = y0; py < y1; ) {
        int ty0 = py & 7, lines = 8 - ty0;
        if (py + lines > y1) lines = y1 - py;
        uint32_t row_base = nt + (uint32_t)(py >> 3) * wc * 2;
        for (int c = 0; c < W / 8; c++) {
            uint32_t off = row_base + c * 2;
            uint16_t ent = ((uint16_t)vram[off & 0xFFFF] << 8) | vram[(off + 1) & 0xFFFF];
            if (prio_want == 0) s_high_cells += ent >> 15;
            if ((int)(ent >> 15) != prio_want) continue;
            const uint8_t *tile = vram + ((ent & 0x7FF) * 32);
            if (md_render_emptyskip && tile_empty(tile)) continue;
            int pal = (ent >> 13) & 3, hflip = (ent & 0x0800) != 0;
            const uint8_t *row = (ent & 0x1000) ? tile + (7 - ty0) * 4 : tile + ty0 * 4;
            int step = (ent & 0x1000) ? -4 : 4;
            uint8_t *dst = out + py * W + c * 8;
            if (s_touch_mode == 1) touch_mark(c * 8, py, c * 8 + 7, py + lines - 1);
            const uint16_t *t = hflip ? s_msk_px_f[pal] : s_msk_px[pal];
            if (hflip) for (int l = 0; l < lines; l++, row += step, dst += W) cell_row_msk(dst, row, t, 1);
            else       for (int l = 0; l < lines; l++, row += step, dst += W) cell_row_msk(dst, row, t, 0);
        }
        py += lines;
    }
}

/* Wolny renderer wzorcowy – per-pixel, dla trybu check-render (porównanie
   piksel-w-piksel z szybkim rendererem). Zgodnie z PORTING_PLAN D4.
   is_a = 1: plan A (piksele w oknie pomijane); is_a = 2: okno (tylko piksele okna);
   lut = 1: wynik przez md_render_index_lut (droga zapasowa szybkiego renderera). */
static void render_plane_slow2(uint8_t *out, uint32_t nt_base,
                               int scroll_x, int scroll_y, int priority_want, int is_a, int lut);
static void render_plane_slow(uint8_t *out, uint32_t nt_base,
                              int scroll_x, int scroll_y, int priority_want)
{
    render_plane_slow2(out, nt_base, scroll_x, scroll_y, priority_want, 0, 0);
}
static void render_plane_slow2(uint8_t *out, uint32_t nt_base,
                               int scroll_x, int scroll_y, int priority_want, int is_a, int lut)
{
    if (is_a == 2) {
        for (int py = 0; py < H; py++)
            for (int px = 0; px < W; px++) {
                if (!win_in(px, py)) continue;
                int prio, v = win_pixel(px, py, &prio);
                if (!v || (priority_want >= 0 && prio != priority_want)) continue;
                out[py * W + px] = lut ? LUT(v) : (uint8_t)v;
            }
        return;
    }
    int wc, hc;
    plane_size(&wc, &hc);
    int mask_x = wc * 8 - 1;
    int mask_y = hc * 8 - 1;
    for (int py = 0; py < H; py++) {
        int sy = (py + scroll_y) & mask_y;
        int cy = sy >> 3;
        int ty = sy & 7;
        for (int px = 0; px < W; px++) {
            if (is_a && win_in(px, py)) continue;
            int sx = (px - scroll_x) & mask_x;
            int cx = sx >> 3;
            int tx = sx & 7;
            uint32_t nt_off = nt_base + ((cy * wc + cx) * 2);
            uint16_t ent = ((uint16_t)md.vdp.vram[nt_off & 0xFFFF] << 8) |
                            md.vdp.vram[(nt_off + 1) & 0xFFFF];
            int prio   = (ent >> 15) & 1;
            int pal    = (ent >> 13) & 3;
            int vflip  = (ent >> 12) & 1;
            int hflip  = (ent >> 11) & 1;
            int tile_i = ent & 0x7FF;
            uint32_t tile_addr = tile_i * 32;
            int pix = tile_pixel(tile_addr, tx, ty, hflip, vflip);
            if (pix == 0) continue;
            if (priority_want >= 0 && prio != priority_want) continue;
            out[py * W + px] = lut ? LUT(pal * 16 + pix) : (uint8_t)(pal * 16 + pix);
        }
    }
}

void md_render_frame_slow(uint8_t out[320 * 224])
{
    uint8_t bg = md.vdp.regs[7] & 0x3F;
    memset(out, bg, 320 * 224);
    uint32_t nt_a = ((uint32_t)(md.vdp.regs[2] & 0x38)) << 10;
    uint32_t nt_b = ((uint32_t)(md.vdp.regs[4] & 0x07)) << 13;
    uint32_t hs_base = ((uint32_t)(md.vdp.regs[13] & 0x3F)) << 10;
    int16_t hs_a = (int16_t)(((uint16_t)md.vdp.vram[hs_base + 0] << 8) | md.vdp.vram[hs_base + 1]);
    int16_t hs_b = (int16_t)(((uint16_t)md.vdp.vram[hs_base + 2] << 8) | md.vdp.vram[hs_base + 3]);
    int16_t vs_a = (int16_t)(((uint16_t)md.vdp.vsram[0] << 8) | md.vdp.vsram[1]);
    int16_t vs_b = (int16_t)(((uint16_t)md.vdp.vsram[2] << 8) | md.vdp.vsram[3]);
    /* 6-pass per PORTING_PLAN D4; okno na miejscu planu A */
    render_plane_slow(out, nt_b, hs_b, vs_b, 0);
    render_plane_slow2(out, nt_a, hs_a, vs_a, 0, 1, 0);
    render_plane_slow2(out, 0, 0, 0, 0, 2, 0);
    render_sprites(out, 0);
    render_plane_slow(out, nt_b, hs_b, vs_b, 1);
    render_plane_slow2(out, nt_a, hs_a, vs_a, 1, 1, 0);
    render_plane_slow2(out, 0, 0, 0, 1, 2, 0);
    render_sprites(out, 1);
}

/* Droga zapasowa szybkiego renderera (okno w kolumnach, R17 ≠ 0): wzorcowy z LUT. */
static void render_frame_slow_lut(uint8_t *out)
{
    memset(out, LUT(md.vdp.regs[7] & 0x3F), W * H);
    uint32_t nt_a = ((uint32_t)(md.vdp.regs[2] & 0x38)) << 10;
    uint32_t nt_b = ((uint32_t)(md.vdp.regs[4] & 0x07)) << 13;
    uint32_t hs_base = ((uint32_t)(md.vdp.regs[13] & 0x3F)) << 10;
    int16_t hs_a = (int16_t)(((uint16_t)md.vdp.vram[hs_base + 0] << 8) | md.vdp.vram[hs_base + 1]);
    int16_t hs_b = (int16_t)(((uint16_t)md.vdp.vram[hs_base + 2] << 8) | md.vdp.vram[hs_base + 3]);
    int16_t vs_a = (int16_t)(((uint16_t)md.vdp.vsram[0] << 8) | md.vdp.vsram[1]);
    int16_t vs_b = (int16_t)(((uint16_t)md.vdp.vsram[2] << 8) | md.vdp.vsram[3]);
    for (int p = 0; p < 2; p++) {
        render_plane_slow2(out, nt_b, hs_b, vs_b, p, 0, 1);
        render_plane_slow2(out, nt_a, hs_a, vs_a, p, 1, 1);
        render_plane_slow2(out, 0, 0, 0, p, 2, 1);
        render_sprites(out, p);
    }
}

/* --- Plan B z pamięci podręcznej (30.11.2026) ------------------------------
 * Cały plan B (wc×hc komórek) trzymany w Fast RAM jako gotowe indeksy (z tłem
 * w miejscu pikseli przezroczystych – jak przebieg „opaque”). Co klatkę:
 * porównanie wpisu tablicy nazw i wersji kafelka (md_tile_ver, rośnie przy
 * zapisie VRAM) z zapamiętanymi → przerysowanie tylko zmienionych komórek;
 * potem kopia widocznego okna wierszami (zawinięcie w poziomie i pionie).
 * W locie plan B kosztował 5,5–5,9 ms na klatkę (wszystkie komórki od nowa,
 * 0% pustych). Unieważnienie całości: zmiana bazy tablicy, rozmiaru planu,
 * koloru tła albo LUT. Wynik identyczny z render_plane_fast(opaque, -1)
 * – sprawdzane trybem porównania z rendererem wzorcowym. */
extern uint16_t md_tile_ver[2048];
int      md_render_bcache = 1;                 /* opcja NOBCACHE */
uint32_t md_stat_bc_redraw, md_stat_bc_frames;
#define BC_MAXCELLS 4096
/* Bufory planów (s_bc, s_ac, s_bh, po 256 KB) przesunięte względem siebie o 512 B w zestawach
   L1 68060 (8 KB, 4 drogi po 2 KB): ten sam wiersz w każdym nie trafia w te same zestawy
   (Contra 1.12.2026, faza 4). raw = wskaźnik do free(). */
static uint8_t *s_bc_raw, *s_ac_raw, *s_bh_raw;
static uint8_t *plane_alloc(uint8_t **raw, size_t n, int slot)
{
    free(*raw);
    *raw = (uint8_t *)malloc(n + 4096);
    if (!*raw) return NULL;
#if !(defined(__amigaos__) || defined(AMIGA) || defined(__AMIGA__))
    /* PC: świeża pamięć Windows jest wyzerowana, na Amidze nie – śmieci, żeby testy PC widziały odczyt
       nieczyszczonego bufora (BattleTech d6f3f63). US_PLANE_ZERO = stara droga (zera). */
    if (!getenv("US_PLANE_ZERO")) memset(*raw, 0x5A, n + 4096);
#endif
    return (uint8_t *)((((uintptr_t)*raw + 2047) & ~(uintptr_t)2047) + (uintptr_t)slot * 512);
}
static uint8_t  *s_bc;
static uint16_t  s_bc_ent[BC_MAXCELLS], s_bc_ver[BC_MAXCELLS];
static int       s_bc_wc, s_bc_hc, s_bc_bg = -1;
static uint32_t  s_bc_nt = 0xFFFFFFFFUL;
/* Komórki wysokie planu B osobno, z przezroczystością (Contra 1.12.2026, faza 4): piksel 0 =
   przezroczysty, znaczniki pusta / pełna jak plan A. Przebieg wysoki bierze B stąd zamiast
   dekodować kafelki z VRAM (Amiga 1: 96 linii z komórkami wysokimi B = 3,9 ms). Tylko droga
   linia po linii (bc_update_lines przydziela); s_bh_* aktualne razem z s_bc_ent. */
int      md_render_bhcache = 1;                /* opcja NOBHCACHE (porównanie) */
static uint8_t  *s_bh;
static uint8_t   s_bh_empty[BC_MAXCELLS], s_bh_full[BC_MAXCELLS];
static int       s_bh_wc, s_bh_hc;
static void bh_render_cell(int cx, int cy, uint16_t ent, const uint8_t *tile)
{
    int k = cy * s_bh_wc + cx;
    int pw = s_bh_wc * 8, pal = (ent >> 13) & 3;
    uint8_t *dst = s_bh + (cy * 8) * pw + cx * 8;
    if (!(ent & 0x8000) || tile_empty(tile)) {
        /* warstwa pikseli B wysokiego czytana w całości (line_all_fused): komórka bez
           pikseli wysokich = zera; s_bh_empty mówi, że już wyczyszczona */
        if (!s_bh_empty[k]) for (int l = 0; l < 8; l++, dst += pw) { put32(dst, 0); put32(dst + 4, 0); }
        s_bh_empty[k] = 1;
        return;
    }
    s_bh_empty[k] = 0;
    const uint8_t *row = (ent & 0x1000) ? tile + 28 : tile;
    int step = (ent & 0x1000) ? -4 : 4;
    if (ent & 0x0800) {
        const uint16_t *t = s_msk_px_f[pal];
        for (int l = 0; l < 8; l++, row += step, dst += pw) cell_row_opq(dst, row, t, 1);
    } else {
        const uint16_t *t = s_msk_px[pal];
        for (int l = 0; l < 8; l++, row += step, dst += pw) cell_row_opq(dst, row, t, 0);
    }
    int full = 1;
    for (int b = 0; b < 32 && full; b++) { uint8_t v = tile[b]; if (!(v & 0xF0) || !(v & 0x0F)) full = 0; }
    s_bh_full[k] = (uint8_t)full;
}

static void bc_render_cell(int cx, int cy, uint16_t ent)
{
    int pw = s_bc_wc * 8;
    uint8_t *dst = s_bc + (cy * 8) * pw + cx * 8;
    const uint8_t *tile = md.vdp.vram + ((ent & 0x7FF) * 32);
    if (s_bh && s_bh_wc == s_bc_wc && s_bh_hc == s_bc_hc) bh_render_cell(cx, cy, ent, tile);
    if (tile_empty(tile)) {
        uint32_t bgl = (uint32_t)s_tab_bg * 0x01010101UL;
        for (int l = 0; l < 8; l++, dst += pw) { put32(dst, bgl); put32(dst + 4, bgl); }
        return;
    }
    int pal = (ent >> 13) & 3;
    const uint8_t *row = (ent & 0x1000) ? tile + 28 : tile;
    int step = (ent & 0x1000) ? -4 : 4;
    if (ent & 0x0800) {
        const uint16_t *t = s_opq_f[pal];
        for (int l = 0; l < 8; l++, row += step, dst += pw) cell_row_opq(dst, row, t, 1);
    } else {
        const uint16_t *t = s_opq[pal];
        for (int l = 0; l < 8; l++, row += step, dst += pw) cell_row_opq(dst, row, t, 0);
    }
}

/* Kopia n bajtów: longami (060 i x86 czytają/piszą niewyrównane), reszta bajtami. */
static inline void bc_copy(uint8_t *d, const uint8_t *s, int n)
{
    while (n >= 16) {
        put32(d, get32(s)); put32(d + 4, get32(s + 4));
        put32(d + 8, get32(s + 8)); put32(d + 12, get32(s + 12));
        d += 16; s += 16; n -= 16;
    }
    while (n >= 4) { put32(d, get32(s)); d += 4; s += 4; n -= 4; }
    while (n-- > 0) *d++ = *s++;
}

/* Zakrycie planu B przez pełne komórki niskiego planu A (RoboCop 1.12.2026: 89 %
   komórek planu A jest pełnych). Stan planu A (s_ac_*) musi być aktualny –
   ac_update przed planem B. Tylko linie, w których rysuje się plan A (bez okna). */
static int      s_cov_on = 0, s_cov_hs, s_cov_vs, s_cov_y0, s_cov_y1;
static int16_t  s_spans[48][2];
uint32_t        md_stat_bc_copied;            /* pikseli planu B skopiowanych (statystyka) */
int             md_render_bcover = 1;          /* 0 = kopia całego planu B (porównanie) */
static uint8_t  s_ac_empty[BC_MAXCELLS], s_ac_full[BC_MAXCELLS];
static uint16_t s_ac_ent[BC_MAXCELLS];
static int      s_ac_wc, s_ac_hc;

static int s_spans_krow = -1, s_spans_n = 0;
static int cover_spans(int py)
{
    int wc = s_ac_wc, hc = s_ac_hc, pw = wc * 8, mask_x = pw - 1, mask_y = hc * 8 - 1;
    int sx0 = (-s_cov_hs) & mask_x;
    int lp = (8 - (sx0 & 7)) & 7;
    int full_cells = (W - lp) / 8;
    int krow = (((py + s_cov_vs) & mask_y) >> 3) * wc;
    if (krow == s_spans_krow) return s_spans_n;      /* ten sam wiersz komórek A co poprzednia linia */
    s_spans_krow = krow;
    int sx = (sx0 + lp) & mask_x, n = 0;
    for (int c = 0; c < full_cells; c++) {
        int k = krow + (sx >> 3);
        if (s_ac_full[k] && !s_ac_empty[k] && !(s_ac_ent[k] >> 15)) {
            int x = lp + c * 8;
            if (n && s_spans[n - 1][1] == x) s_spans[n - 1][1] = (int16_t)(x + 8);
            else { s_spans[n][0] = (int16_t)x; s_spans[n][1] = (int16_t)(x + 8); n++; }
        }
        sx = (sx + 8) & mask_x;
    }
    s_spans_n = n;
    return n;
}

/* Kopia ekranu [x0, x1) z wiersza planu B (szerokość pw, zawinięcie). */
static void bc_copy_span(uint8_t *d, const uint8_t *src, int pw, int sx0, int x0, int x1)
{
    int len = x1 - x0, spos = (sx0 + x0) & (pw - 1);
    int part = pw - spos < len ? pw - spos : len;
    bc_copy(d + x0, src + spos, part);
    if (len > part) bc_copy(d + x0 + part, src, len - part);
    md_stat_bc_copied += (uint32_t)len;
}

static int render_plane_b_cached(uint8_t *out, uint32_t nt_base, int scroll_x, int scroll_y)
{
    int wc, hc;
    plane_size(&wc, &hc);
    if (wc * hc > BC_MAXCELLS) return 0;
    if (!s_bc || wc != s_bc_wc || hc != s_bc_hc) {
        s_bc = plane_alloc(&s_bc_raw, (size_t)wc * 8 * hc * 8, 0);
        if (!s_bc) return 0;
        s_bc_wc = wc; s_bc_hc = hc; s_bc_nt = 0xFFFFFFFFUL;
    }
    static uint32_t bc_gen = 0xFFFFFFFFUL;
    int full = (nt_base != s_bc_nt) || (s_tab_bg != s_bc_bg) || (bc_gen != s_tab_gen);
    s_bc_nt = nt_base; s_bc_bg = s_tab_bg; bc_gen = s_tab_gen;

    const uint8_t *vram = md.vdp.vram;
    uint32_t redraw = 0, high = 0;
    int pw = wc * 8, mask_x = pw - 1, mask_y = hc * 8 - 1;
    int sx0 = (-scroll_x) & mask_x;
    /* Sprawdzane tylko komórki widocznego okna (29 × 41): poza nim mogą być
       nieaktualne, ale zostaną sprawdzone, gdy wejdą w okno. Przy pełnym
       unieważnieniu – cały plan, żeby oznaczyć wszystko jako aktualne. */
    int cy0 = (scroll_y & mask_y) >> 3, cx0 = sx0 >> 3;
    int rows = full ? hc : H / 8 + 1, cols = full ? wc : W / 8 + 1;
    if (full) { cy0 = 0; cx0 = 0; }
    for (int r = 0; r < rows; r++) {
        int cy = (cy0 + r) & (hc - 1);
        uint32_t row_off = nt_base + (uint32_t)cy * wc * 2;
        for (int c = 0; c < cols; c++) {
            int cx = (cx0 + c) & (wc - 1);
            int k = cy * wc + cx;
            uint32_t off = row_off + cx * 2;
            uint16_t ent = ((uint16_t)vram[off & 0xFFFF] << 8) | vram[(off + 1) & 0xFFFF];
            uint16_t ver = md_tile_ver[ent & 0x7FF];
            if (full || ent != s_bc_ent[k] || ver != s_bc_ver[k]) {
                s_bc_ent[k] = ent; s_bc_ver[k] = ver;
                bc_render_cell(cx, cy, ent);
                redraw++;
            }
            if (!full) high += ent >> 15;
        }
    }
    md_stat_bc_redraw += redraw;
    md_stat_bc_frames++;
    int first = pw - sx0;
    if (first > W) first = W;
    for (int py = 0; py < H; py++) {
        const uint8_t *src = s_bc + ((py + scroll_y) & mask_y) * pw;
        uint8_t *d = out + py * W;
        if (s_cov_on && py >= s_cov_y0 && py < s_cov_y1) {
            /* Pod pełnymi komórkami niskiego planu A (przykryją wszystkie piksele)
               kopia planu B zbędna – kopiujemy tylko odcinki odsłonięte. */
            int ns = cover_spans(py);
            int x = 0;
            for (int i = 0; i < ns; i++) {
                if (s_spans[i][0] > x) bc_copy_span(d, src, pw, sx0, x, s_spans[i][0]);
                x = s_spans[i][1];
            }
            if (x < W) bc_copy_span(d, src, pw, sx0, x, W);
        } else {
            bc_copy(d, src + sx0, first);
            if (first < W) bc_copy(d + first, src, W - first);
            md_stat_bc_copied += W;
        }
    }

    /* komórki „high” w widocznym oknie (decyduje o drugim przebiegu); przy
       pełnym unieważnieniu policzone nie były – załóż, że są */
    s_high_cells = full ? 1 : high;
    return 1;
}

/* --- Plan A z pamięci podręcznej (30.11.2026) ------------------------------
 * Jak plan B, ale z przezroczystością: piksel 0 = przezroczysty, znacznik
 * „komórka pusta”. Nakładanie odcinkami po 8 px wzdłuż wiersza ekranu, osobno
 * komórki niskie (przebieg 1) i wysokie (przebieg 2), maską na longach – bez
 * dekodowania kafelków. W kasynie plan A (ściany „high”) kosztował
 * 0,9 + 1,7 ms na klatkę. */
int      md_render_acache = 1;                 /* opcja NOACACHE */
uint32_t md_stat_ac_redraw;
static uint8_t  *s_ac;
static uint16_t  s_ac_ver[BC_MAXCELLS];          /* s_ac_ent, s_ac_empty, s_ac_full, s_ac_wc/hc: wyżej (zakrycie planu B) */
uint32_t md_stat_ac_fullcells, md_stat_ac_maskcells;
static uint32_t  s_ac_nt = 0xFFFFFFFFUL, s_ac_gen = 0xFFFFFFFFUL;

static void ac_render_cell(int cx, int cy, uint16_t ent, int k)
{
    int pw = s_ac_wc * 8;
    uint8_t *dst = s_ac + (cy * 8) * pw + cx * 8;
    const uint8_t *tile = md.vdp.vram + ((ent & 0x7FF) * 32);
    if (tile_empty(tile)) {
        for (int l = 0; l < 8; l++, dst += pw) { put32(dst, 0); put32(dst + 4, 0); }
        s_ac_empty[k] = 1;
        return;
    }
    s_ac_empty[k] = 0;
    int pal = (ent >> 13) & 3;
    const uint8_t *row = (ent & 0x1000) ? tile + 28 : tile;
    int step = (ent & 0x1000) ? -4 : 4;
    if (ent & 0x0800) {
        const uint16_t *t = s_msk_px_f[pal];
        for (int l = 0; l < 8; l++, row += step, dst += pw) cell_row_opq(dst, row, t, 1);
    } else {
        const uint16_t *t = s_msk_px[pal];
        for (int l = 0; l < 8; l++, row += step, dst += pw) cell_row_opq(dst, row, t, 0);
    }
    /* Komórka pełna (żaden piksel kafelka nie jest 0)? Wtedy nakładanie to zwykła
       kopia bez maski (RoboCop 1.12.2026: plan A 4,7 ms na klatkę na Warp 1260). */
    {
        int full = 1;
        for (int b = 0; b < 32 && full; b++) {
            uint8_t v = tile[b];
            if (!(v & 0xF0) || !(v & 0x0F)) full = 0;
        }
        s_ac_full[k] = (uint8_t)full;
    }
}

/* Aktualizacja widocznych komórek; liczy komórki „high” w oknie. 0 = brak pamięci. */
static int ac_update(uint32_t nt_base, int scroll_x, int scroll_y, uint32_t *high_out)
{
    int wc, hc;
    plane_size(&wc, &hc);
    if (wc * hc > BC_MAXCELLS) return 0;
    if (!s_ac || wc != s_ac_wc || hc != s_ac_hc) {
        s_ac = plane_alloc(&s_ac_raw, (size_t)wc * 8 * hc * 8, 1);
        if (!s_ac) return 0;
        s_ac_wc = wc; s_ac_hc = hc; s_ac_nt = 0xFFFFFFFFUL;
    }
    int full = (nt_base != s_ac_nt) || (s_ac_gen != s_tab_gen);
    s_ac_nt = nt_base; s_ac_gen = s_tab_gen;
    const uint8_t *vram = md.vdp.vram;
    int mask_x = wc * 8 - 1, mask_y = hc * 8 - 1;
    int sx0 = (-scroll_x) & mask_x;
    int cy0 = (scroll_y & mask_y) >> 3, cx0 = sx0 >> 3;
    int rows = full ? hc : H / 8 + 1, cols = full ? wc : W / 8 + 1;
    if (full) { cy0 = 0; cx0 = 0; }
    uint32_t high = 0, redraw = 0;
    for (int r = 0; r < rows; r++) {
        int cy = (cy0 + r) & (hc - 1);
        uint32_t row_off = nt_base + (uint32_t)cy * wc * 2;
        for (int c = 0; c < cols; c++) {
            int cx = (cx0 + c) & (wc - 1);
            int k = cy * wc + cx;
            uint32_t off = row_off + cx * 2;
            uint16_t ent = ((uint16_t)vram[off & 0xFFFF] << 8) | vram[(off + 1) & 0xFFFF];
            uint16_t ver = md_tile_ver[ent & 0x7FF];
            if (full || ent != s_ac_ent[k] || ver != s_ac_ver[k]) {
                s_ac_ent[k] = ent; s_ac_ver[k] = ver;
                ac_render_cell(cx, cy, ent, k);
                redraw++;
            }
            if (!full) high += ent >> 15;
        }
    }
    md_stat_ac_redraw += redraw;
    *high_out = full ? 1 : high;
    return 1;
}

/* Nałożenie 8 px (albo mniej) z maską: piksel 0 = przezroczysty. */
ALWAYS_INLINE void ac_merge8(uint8_t *d, const uint8_t *s)
{
    uint32_t v0 = get32(s), v1 = get32(s + 4);
    if (v0) {
        uint32_t b = v0 | (v0 >> 1) | (v0 >> 2) | (v0 >> 3) | (v0 >> 4) | (v0 >> 5) | (v0 >> 6);
        uint32_t m = (b & 0x01010101UL) * 0xFFU;
        put32(d, (get32(d) & ~m) | v0);
    }
    if (v1) {
        uint32_t b = v1 | (v1 >> 1) | (v1 >> 2) | (v1 >> 3) | (v1 >> 4) | (v1 >> 5) | (v1 >> 6);
        uint32_t m = (b & 0x01010101UL) * 0xFFU;
        put32(d + 4, (get32(d + 4) & ~m) | v1);
    }
}

/* Odcinek węższy niż komórka (krawędź ekranu): piksel po pikselu. */
static void ac_merge_part(uint8_t *d, const uint8_t *s, int len, int lines, int pw)
{
    for (int l = 0; l < lines; l++, d += W, s += pw)
        for (int i = 0; i < len; i++) if (s[i]) d[i] = s[i];
}

/* Nałożenie komórek o priorytecie prio z widocznego okna – komórkami (pasy po
   8 linii, jak render_plane_fast): sprawdzenie i zaznaczenie raz na komórkę.
   Pierwsza wersja szła wierszami ekranu (każda komórka 8×) i była wolniejsza
   od dekodowania (kasyno: plan A 0,9 → 2,4 ms). */
static void ac_compose(uint8_t *out, int scroll_x, int scroll_y, int prio, int y_from, int y_to)
{
    int wc = s_ac_wc, hc = s_ac_hc, pw = wc * 8;
    int mask_x = pw - 1, mask_y = hc * 8 - 1;
    int sx0 = (-scroll_x) & mask_x;
    int left_partial = (8 - (sx0 & 7)) & 7;
    int full_cells = (W - left_partial) / 8;
    int right_partial = W - left_partial - full_cells * 8;
    for (int py = y_from; py < y_to; ) {
        int sy = (py + scroll_y) & mask_y;
        int ty0 = sy & 7;
        int lines = 8 - ty0;
        if (py + lines > y_to) lines = y_to - py;
        int krow = (sy >> 3) * wc;
        const uint8_t *srow = s_ac + sy * pw;       /* wiersz źródła dla linii py */
        uint8_t *drow = out + py * W;
        if (left_partial) {                         /* koniec komórki zawierającej sx0 */
            int k = krow + (sx0 >> 3);
            if (!s_ac_empty[k] && (int)(s_ac_ent[k] >> 15) == prio) {
                ac_merge_part(drow, srow + sx0, left_partial, lines, pw);
                if (s_touch_mode == 1) touch_mark(0, py, left_partial - 1, py + lines - 1);
            }
        }
        int sx = (sx0 + left_partial) & mask_x;     /* wyrównane do komórki */
        for (int c = 0; c < full_cells; c++) {
            int k = krow + (sx >> 3);
            if (!s_ac_empty[k] && (int)(s_ac_ent[k] >> 15) == prio) {
                int x = left_partial + c * 8;
                const uint8_t *s = srow + sx;
                uint8_t *d = drow + x;
                if (s_ac_full[k]) {                 /* pełna: kopia bez maski */
                    for (int l = 0; l < lines; l++, s += pw, d += W) { put32(d, get32(s)); put32(d + 4, get32(s + 4)); }
                    md_stat_ac_fullcells++;
                } else {
                    for (int l = 0; l < lines; l++, s += pw, d += W) ac_merge8(d, s);
                    md_stat_ac_maskcells++;
                }
                if (s_touch_mode == 1) touch_mark(x, py, x + 7, py + lines - 1);
            }
            sx = (sx + 8) & mask_x;
        }
        if (right_partial) {                        /* początek komórki pod sx */
            int k = krow + (sx >> 3);
            if (!s_ac_empty[k] && (int)(s_ac_ent[k] >> 15) == prio) {
                ac_merge_part(drow + W - right_partial, srow + sx, right_partial, lines, pw);
                if (s_touch_mode == 1) touch_mark(W - right_partial, py, W - 1, py + lines - 1);
            }
        }
        py += lines;
    }
}

/* Główne wejście: wyrenderuj klatkę 320×224 jako bufor 8-bitowych indeksów. */
void md_render_frame(uint8_t out[320 * 224])
{
    /* Tło: kolor 0 z palety 0 (standardowy backdrop) – plan B (opaque) pokrywa
       całą klatkę, więc memset nie jest potrzebny. */
    uint8_t bg = LUT(md.vdp.regs[7] & 0x3F);
    build_tables(bg);

    /* Rozmiar ekranu z reg 12 bit 7 (H40=320, H32=256). Jeśli H32, ograniczmy do 256. */
    /* na razie zakładamy H40 */

    uint32_t nt_a = ((uint32_t)(md.vdp.regs[2] & 0x38)) << 10;
    uint32_t nt_b = ((uint32_t)(md.vdp.regs[4] & 0x07)) << 13;

    /* Horizontal scroll: reg 13 << 10 wskazuje tabelę, wybieramy pierwszy wpis
       (tryb whole-plane). Dwa longi: A, B. */
    uint32_t hs_base = ((uint32_t)(md.vdp.regs[13] & 0x3F)) << 10;
    int16_t hs_a = (int16_t)(((uint16_t)md.vdp.vram[hs_base + 0] << 8) | md.vdp.vram[hs_base + 1]);
    int16_t hs_b = (int16_t)(((uint16_t)md.vdp.vram[hs_base + 2] << 8) | md.vdp.vram[hs_base + 3]);
    /* Vertical scroll z VSRAM (pierwsze dwa worda = A, B whole-plane). */
    int16_t vs_a = (int16_t)(((uint16_t)md.vdp.vsram[0] << 8) | md.vdp.vsram[1]);
    int16_t vs_b = (int16_t)(((uint16_t)md.vdp.vsram[2] << 8) | md.vdp.vsram[3]);

    /* Uproszczenie: jeden pass per warstwa, ignorując priority (gra intro i
     * menu nie używa priority-overlapsów). Dla gameplay z sprite-overlap-ami
     * konieczne będzie włączenie 6-pass trybu przez FRAMESKIP opcję. */
    /* Cała klatka warstwa po warstwie. (Wariant pasami 8 linii w buforze
       2,5 KB w L1 zmierzony 29.11.2026 na Warp 1260: 12,4 ms vs 11,7 ms –
       ruch bufora wyjściowego nie jest wąskim gardłem.) */
    /* Priorytety MD (od dołu): tło, B-low, A-low, S-low, B-high, A-high, S-high.
       Przebieg 1: cały plan B bez warunków (jego komórki „high" zostaną
       domalowane maską w przebiegu 2 – przezroczyste piksele „high" pokazują
       to, co pod spodem, nie tło), A-low maską, sprite'y low.
       Przebieg 2: B-high, A-high, sprite'y high – tylko komórki „high". */
    /* Okno: linie [wy0, wy1) są oknem, plan A tylko w pozostałych (ay0..ay1).
       Okno w kolumnach (R17) – rzadkie, droga wzorcowa. */
    if (win_has_cols()) { render_frame_slow_lut(out); return; }
    int wy0 = 0, wy1 = 0, ay0 = 0, ay1 = H;
    {
        int pos = (md.vdp.regs[18] & 0x1F) * 8;
        if (pos > H) pos = H;
        if (md.vdp.regs[18] & 0x80) { wy0 = pos; wy1 = H; ay1 = pos; }
        else                        { wy0 = 0; wy1 = pos; ay0 = pos; }
    }
    PROBE(0);
    md_stat_frames++;
    if (hs_b & 7) md_stat_unaligned[0]++;
    if (hs_a & 7) md_stat_unaligned[1]++;
    /* Plan A z pamięci podręcznej aktualizowany PRZED planem B: jego pełne
       komórki niskie zakrywają plan B (kopia planu B tylko w odsłoniętych odcinkach). */
    uint32_t a_high = 0;
    int a_cached = md_render_acache && ac_update(nt_a, hs_a, vs_a, &a_high);
    s_cov_on = a_cached && md_render_bcover && ay1 > ay0;
    s_cov_hs = hs_a; s_cov_vs = vs_a; s_cov_y0 = ay0; s_cov_y1 = ay1; s_spans_krow = -1;
    s_high_cells = 0;
    s_cnt = 0;
    if (!(md_render_bcache && render_plane_b_cached(out, nt_b, hs_b, vs_b)))
        render_plane_fast(out, 0, H, nt_b, hs_b, vs_b, 1, -1);  /* opaque: tło + cały plan B */
    s_cov_on = 0;
    uint32_t b_high = s_high_cells;
    PROBE(1);
    s_high_cells = 0;
    s_cnt = 1;
    if (md_render_touchskip) { memset(s_touch, 0, sizeof s_touch); s_touch_mode = 1; }
    if (a_cached) { if (ay1 > ay0) ac_compose(out, hs_a, vs_a, 0, ay0, ay1); }   /* A-low z pamięci podręcznej */
    else {
        if (ay1 > ay0) render_plane_fast(out + ay0 * W, ay0, ay1, nt_a, hs_a, vs_a, 0, 0);   /* A-low (liczy też komórki high) */
        a_high = s_high_cells;
    }
    if (wy1 > wy0) {                                        /* okno, komórki niskie */
        s_high_cells = 0;
        render_window_lines(out, wy0, wy1, 0);
        a_high += s_high_cells;
    }
    s_cnt = -1;
    PROBE(2);
    render_sprites_fast(out, 0);                            /* S-low */
    PROBE(3);
    /* Drugi przebieg tylko gdy są komórki „high" (oszczędza 2 skany nametable). */
    s_touch_mode = md_render_touchskip ? 2 : 0;             /* B-high tylko pod A-low / S-low */
    if (b_high) render_plane_fast(out, 0, H, nt_b, hs_b, vs_b, 0, 1);   /* B-high (maska) */
    s_touch_mode = 0;
    if (a_high) {                                                        /* A-high */
        if (ay1 > ay0) {
            if (a_cached) ac_compose(out, hs_a, vs_a, 1, ay0, ay1);
            else render_plane_fast(out + ay0 * W, ay0, ay1, nt_a, hs_a, vs_a, 0, 1);
        }
        if (wy1 > wy0) render_window_lines(out, wy0, wy1, 1);            /* okno, komórki wysokie */
    }
    PROBE(4);
    render_sprites_fast(out, 1);                            /* S-high */
    PROBE(5);
}

#include "vdp_lines.inc"
