/* md/vdp_lines.inc – droga linia po linii szybkiego renderera (Contra Hard Corps, 1.12.2026).
 * Dołączany na końcu vdp_render.c (używa jego statycznych tablic i pamięci podręcznej).
 *
 * Gdy stan VDP zmienia się w trakcie klatki (HBlank: przewinięcie pionowe na linię)
 * albo przewinięcie poziome jest co linię / co 8 linii (R11), klatka składana jest
 * linia po linii ze stanem każdej linii (md_line_state_t):
 *   przebieg 1: plan B (z pamięci podręcznej s_bc, kopia linii z jej przewinięciem),
 *               plan A niski (z kafelków), okno niskie; sprite'y niskie (cała klatka);
 *   przebieg 2: B wysoki, A wysoki, okno wysokie (z kafelków); sprite'y wysokie.
 * Rejestry struktury (bazy tablic, rozmiar planów, R12, R11 bit 2, okno, tło, obraz
 * włączony) muszą być takie same w całej klatce – inaczej droga wzorcowa
 * (md_render_frame_ref). Tak samo H32, przewijanie pionowe co 2 kolumny, okno
 * w kolumnach, cień/podświetlenie. Sprawdzenie: US_CHECK_LINES na PC. */
int      md_render_nosprites = 0;   /* PC: porównanie samych planów */
#if defined(__amigaos__) || defined(AMIGA) || defined(__AMIGA__)
int      md_render_hibit = 0;   /* próba 1.12.2026: wolniej (12,9 vs 10,8 ms), opcja HIBIT */
#else
int      md_render_hibit = 0;
#endif
/* md_render_hibit: 1 = plany wysokie w przebiegu 1 z bitem 7 (Amiga, CLUT 128+ = kopia) */
int      md_render_hnscan = 0;    /* 1 = stary przegląd całych tablic nazw (porównanie) */
/* Renderer pasami (faza 4, 1.12.2026): wszystkie przebiegi (plany nisko, okno, sprite'y nisko,
   plany wysoko, sprite'y wysoko) na paśmie md_render_band linii, zanim przejdzie do następnego
   – fragment bufora klatki zostaje w L1 68060 zamiast 4 razy czytać i pisać całe 70 KB.
   0 = stara kolejność (cała klatka na przebieg; porównanie, opcja BAND=0). */
int      md_render_rowmask = 1;   /* 0 = stara aktualizacja komórek linia po linii (porównanie, NOROWMASK) */
int      md_render_band = 0;    /* próba 1.12.2026: pasy 8/16/32 wolniej (10,8/10,1/9,8 vs 9,5 ms) */
uint32_t md_stat_lines_fast, md_stat_lines_slow;
/* liczniki ostatniej klatki (renderbench): rozmiar planu, wiersze komórek z komórkami
   wysokimi, linie przebiegu wysokiego z B / A */
int md_dbg_winl;
int md_dbg_wc, md_dbg_hc, md_dbg_hrows_a, md_dbg_hrows_b, md_dbg_hl_a, md_dbg_hl_b, md_dbg_bhigh;

static void line_plane(uint8_t *d, const uint8_t *vram, uint32_t nt, int wc, int hc,
                       int hs, int vs, int y, int prio, int x0, int x1)
{
    int mx = wc * 8 - 1, my = hc * 8 - 1;
    int sy = (y + vs) & my, ty = sy & 7;
    uint32_t rowb = nt + (uint32_t)(sy >> 3) * wc * 2;
    int sx = (x0 - hs) & mx;
    int x = x0;
    while (x < x1) {
        int tx = sx & 7, n = 8 - tx;
        if (n > x1 - x) n = x1 - x;
        uint32_t off = rowb + (uint32_t)(sx >> 3) * 2;
        uint16_t ent = (uint16_t)((vram[off & 0xFFFF] << 8) | vram[(off + 1) & 0xFFFF]);
        if ((int)(ent >> 15) == prio) {
            const uint8_t *tile = vram + ((ent & 0x7FF) * 32);
            const uint8_t *row = tile + ((ent & 0x1000) ? 7 - ty : ty) * 4;
            if (get32(row)) {                          /* pusty wiersz kafelka: nic do narysowania */
                int pal = (ent >> 13) & 3;
                if (tx == 0 && n == 8) {
                    if (ent & 0x0800) cell_row_msk(d + x, row, s_msk_px_f[pal], 1);
                    else              cell_row_msk(d + x, row, s_msk_px[pal], 0);
                } else {
                    for (int i = 0; i < n; i++) {
                        int xx = tx + i;
                        if (ent & 0x0800) xx = 7 - xx;
                        uint8_t b = row[xx >> 1];
                        int v = (xx & 1) ? (b & 0xF) : (b >> 4);
                        if (v) d[x + i] = LUT(pal * 16 + v);
                    }
                }
            }
        }
        x += n; sx = (sx + n) & mx;
    }
}

static void line_window(uint8_t *d, const uint8_t *vram, int y, int prio)
{
    uint32_t nt = win_nt();
    int wc = win_wc();
    uint32_t rowb = nt + (uint32_t)(y >> 3) * wc * 2;
    int ty = y & 7;
    for (int c = 0; c < W / 8; c++) {
        uint32_t off = rowb + c * 2;
        uint16_t ent = (uint16_t)((vram[off & 0xFFFF] << 8) | vram[(off + 1) & 0xFFFF]);
        if ((int)(ent >> 15) != prio) continue;
        const uint8_t *tile = vram + ((ent & 0x7FF) * 32);
        const uint8_t *row = tile + ((ent & 0x1000) ? 7 - ty : ty) * 4;
        if (!get32(row)) continue;
        int pal = (ent >> 13) & 3;
        if (ent & 0x0800) cell_row_msk(d + c * 8, row, s_msk_px_f[pal], 1);
        else              cell_row_msk(d + c * 8, row, s_msk_px[pal], 0);
    }
}

/* Okno z pamięci podręcznej (Contra 1.12.2026, faza 4): okno się nie przewija, więc komórki
   okna jako piksele ekranu (0 = przezroczysty) w s_wcache[y * W + x] ze znacznikami pusta /
   pełna i wpisem (priorytet). Przerysowanie komórki, gdy zmienił się wpis albo wersja kafelka.
   Amiga 1: 40 linii HUD-u w przebiegu wysokim z VRAM = ok. 2 ms na klatkę. */
int md_render_wcache = 1;                         /* opcja NOWCACHE (porównanie) */
#define WC_ROWS (240 / 8)
static uint8_t  s_wcache[240 * W];
static uint16_t s_w_ent[WC_ROWS][W / 8], s_w_ver[WC_ROWS][W / 8];
static uint8_t  s_w_empty[WC_ROWS][W / 8], s_w_full[WC_ROWS][W / 8], s_w_valid[WC_ROWS];
static uint32_t s_w_nt = 0xFFFFFFFFUL, s_w_gen = 0xFFFFFFFFUL;
static void wc_update(const uint8_t *inwin, int vis)
{
    uint32_t nt = win_nt();
    int wc = win_wc();
    if (nt != s_w_nt || s_w_gen != s_tab_gen) { memset(s_w_valid, 0, sizeof s_w_valid); s_w_nt = nt; s_w_gen = s_tab_gen; }
    const uint8_t *vram = md.vdp.vram;
    int prow = -1;
    for (int y = 0; y < vis; y++) {
        if (!inwin[y] || (y >> 3) == prow) continue;
        int cy = prow = y >> 3;
        uint32_t rowb = nt + (uint32_t)cy * wc * 2;
        for (int c = 0; c < W / 8; c++) {
            uint32_t off = rowb + c * 2;
            uint16_t ent = (uint16_t)((vram[off & 0xFFFF] << 8) | vram[(off + 1) & 0xFFFF]);
            uint16_t ver = md_tile_ver[ent & 0x7FF];
            if (s_w_valid[cy] && ent == s_w_ent[cy][c] && ver == s_w_ver[cy][c]) continue;
            s_w_ent[cy][c] = ent; s_w_ver[cy][c] = ver;
            const uint8_t *tile = vram + ((ent & 0x7FF) * 32);
            uint8_t *dst = s_wcache + (cy * 8) * W + c * 8;
            if (tile_empty(tile)) {
                for (int l = 0; l < 8; l++, dst += W) { put32(dst, 0); put32(dst + 4, 0); }
                s_w_empty[cy][c] = 1; s_w_full[cy][c] = 0;
                continue;
            }
            s_w_empty[cy][c] = 0;
            int pal = (ent >> 13) & 3;
            const uint8_t *row = (ent & 0x1000) ? tile + 28 : tile;
            int step = (ent & 0x1000) ? -4 : 4;
            if (ent & 0x0800) {
                const uint16_t *t = s_msk_px_f[pal];
                for (int l = 0; l < 8; l++, row += step, dst += W) cell_row_opq(dst, row, t, 1);
            } else {
                const uint16_t *t = s_msk_px[pal];
                for (int l = 0; l < 8; l++, row += step, dst += W) cell_row_opq(dst, row, t, 0);
            }
            int full = 1;
            for (int b = 0; b < 32 && full; b++) { uint8_t v = tile[b]; if (!(v & 0xF0) || !(v & 0x0F)) full = 0; }
            s_w_full[cy][c] = (uint8_t)full;
        }
        s_w_valid[cy] = 1;
    }
}
static void line_window_cached(uint8_t *d, int y, int prio)
{
    int cy = y >> 3;
    const uint8_t *src = s_wcache + y * W;
    for (int c = 0; c < W / 8; c++) {
        if (s_w_empty[cy][c] || (int)(s_w_ent[cy][c] >> 15) != prio) continue;
        if (s_w_full[cy][c]) { put32(d + c * 8, get32(src + c * 8)); put32(d + c * 8 + 4, get32(src + c * 8 + 4)); }
        else ac_merge8(d + c * 8, src + c * 8);
    }
}

/* Sprawdzenie komórek widocznych w liniach (bez przeglądania całego planu): dla każdej
   różnej pary (wiersz komórek, pierwsza kolumna) 41 komórek, każda raz na klatkę (znacznik
   klatki zamiast memset). Przerysowanie komórki, gdy zmienił się wpis albo wersja kafelka. */
static uint16_t s_stamp_b[BC_MAXCELLS], s_stamp_a[BC_MAXCELLS], s_stamp_id = 0;
/* Zmiany VRAM od poprzedniego renderu (faza 4, 1.12.2026): s_chg[t] = 1, gdy wersja 32-bajtowego
   bloku t (kafelek albo kawałek tablicy nazw) zmieniła się od poprzedniego wywołania
   md_render_frame_lines. Komórka widoczna też w poprzednim renderze (s_pm*) jest aktualna, gdy
   nie zmienił się ani blok jej wpisu w tablicy nazw, ani jej kafelek – bez czytania wpisu i wersji. */
int md_render_chgmap = 1;
uint32_t md_dbg_cu_rows[2], md_dbg_cu_cells[2];   /* renderbench: wiersze / komórki sprawdzone (B, A) */                         /* opcja NOCHGMAP (porównanie) */
extern uint8_t md_tile_dirty[2048];
#define s_chg md_tile_dirty                        /* znaczniki ustawia md.c przy każdym zapisie VRAM */
static int      s_chg_ok = 0;                     /* 0 = brak poprzedniego zrzutu wersji */
static uint32_t s_pmlo[2][128], s_pmhi[2][128];   /* maski kolumn z poprzedniego renderu (B, A) */
static uint16_t s_pmstamp[2][128], s_pm_id = 0;

/* SoR2 faza 4 (2.12.2026): pominięcie całej aktualizacji planu. W nieruchomej scenie przegląd
   ok. 1200 widocznych komórek na plan kosztował 0,56 ms (B) i 0,63 ms (A) na klatkę (Amiga 2).
   Gdy od poprzedniego renderu VRAM zmienił się tylko w tablicy sprite'ów i tablicy przewinięcia
   poziomego (s_cu_clean, liczone raz na klatkę z md_tile_dirty), a wejście aktualizacji (tablica
   nazw, rozmiar, przewinięcie każdej linii, linie pominięte) jest takie samo jak w poprzednim
   wywołaniu dla tego planu, wynik jest ten sam: 0 przerysowań, te same wiersze z komórkami
   wysokimi. md_render_cuskip = 0 (opcja NOCUSKIP): stara droga. */
int md_render_cuskip = 1;
uint32_t md_stat_cu_skip, md_stat_cu_run;
static int      s_cu_clean = 0;
static int      s_cu_ok[2];
static uint32_t s_cu_nt[2];
static int      s_cu_wc[2], s_cu_hc[2], s_cu_vis[2], s_cu_high[2], s_cu_hasskip[2];
static int16_t  s_cu_hs[2][H], s_cu_vs[2][H];
static uint8_t  s_cu_skip[2][H], s_cu_rows[2][128];
/* Bloki 32 B zmienione od poprzedniego renderu (bez tablicy sprite'ów i przewinięcia), raz na
   klatkę; s_cu_ndirty < 0 = za dużo (bez pominięcia). Plan jest „czysty”, gdy żaden z nich nie
   leży w jego tablicy nazw ani nie jest kafelkiem użytym przez widoczne komórki (s_cu_used,
   bitmapa budowana przy zwykłej aktualizacji). Gra co klatkę wgrywa kafelki sprite'ów i pisze HUD
   w tablicy okna – te zmiany nie dotyczą planów B i A. */
static uint16_t s_cu_dirty[256];
static int      s_cu_ndirty = -1;
static uint8_t  s_cu_used[2][2048 / 8];
static void cu_collect_dirty(const uint8_t *r)
{
    uint32_t sat = ((uint32_t)(r[5] & 0x7F)) << 9, hsb = ((uint32_t)(r[13] & 0x3F)) << 10;
    const uint32_t *d = (const uint32_t *)md_tile_dirty;
    s_cu_ndirty = 0;
    for (int i = 0; i < 2048 / 4; i++) {
        if (!d[i]) continue;
        for (int j = 0; j < 4; j++) {
            if (!md_tile_dirty[i * 4 + j]) continue;
            uint32_t a = (uint32_t)(i * 4 + j) << 5;
            if (a >= sat && a < sat + 640) continue;
            if (a >= hsb && a < hsb + 1024) continue;
            if (s_cu_ndirty >= 256) { s_cu_ndirty = -1; return; }
            s_cu_dirty[s_cu_ndirty++] = (uint16_t)(i * 4 + j);
        }
    }
}
static int cu_plane_clean(int pl, uint32_t nt, int wc, int hc)
{
    if (s_cu_ndirty < 0) return 0;
    uint32_t ntb0 = (nt & 0xFFFF) >> 5, ntb1 = ((nt & 0xFFFF) + (uint32_t)wc * hc * 2 + 31) >> 5;
    for (int i = 0; i < s_cu_ndirty; i++) {
        uint32_t b = s_cu_dirty[i];
        if (b >= ntb0 && b < ntb1) return 0;
        if (s_cu_used[pl][b >> 3] & (1u << (b & 7))) return 0;
    }
    return 1;
}
static uint32_t cells_update(uint32_t nt, int wc, int hc, const int16_t *hs, const int16_t *vs, int vis,
                             const uint8_t *skip, int full, uint16_t *stamp, uint16_t *ents, uint16_t *vers,
                             void (*render)(int cx, int cy, uint16_t ent, int k), int *any_high,
                             uint8_t *rowhigh)
{
    const uint8_t *vram = md.vdp.vram;
    int mx = wc * 8 - 1, my = hc * 8 - 1;
    uint32_t redraw = 0;
    int high = 0;
    if (full) {
        s_cu_ok[(stamp == s_stamp_a) ? 1 : 0] = 0;
        for (int k = 0; k < wc * hc; k++) {
            uint32_t off = nt + (uint32_t)k * 2;
            uint16_t ent = (uint16_t)((vram[off & 0xFFFF] << 8) | vram[(off + 1) & 0xFFFF]);
            ents[k] = ent; vers[k] = md_tile_ver[ent & 0x7FF];
            render(k % wc, k / wc, ent, k);
            if (ent & 0x8000) rowhigh[k / wc] = 1;
            redraw++;
        }
        *any_high = 1;
        {   int pl = (stamp == s_stamp_a) ? 1 : 0;
            for (int r = 0; r < 128; r++) s_pmstamp[pl][r] = (uint16_t)(s_pm_id - 7); }
        return redraw;
    }
    int cpl = (stamp == s_stamp_a) ? 1 : 0;
    int cu_same = md_render_cuskip && vis <= H && s_cu_clean && s_cu_ok[cpl] && nt == s_cu_nt[cpl]
               && wc == s_cu_wc[cpl] && hc == s_cu_hc[cpl] && vis == s_cu_vis[cpl]
               && (skip != NULL) == s_cu_hasskip[cpl] && hc <= 128
               && memcmp(hs, s_cu_hs[cpl], (size_t)vis * 2) == 0 && memcmp(vs, s_cu_vs[cpl], (size_t)vis * 2) == 0
               && (!skip || memcmp(skip, s_cu_skip[cpl], (size_t)vis) == 0)
               && cu_plane_clean(cpl, nt, wc, hc);
    if (cu_same) {
        for (int r = 0; r < hc; r++) rowhigh[r] |= s_cu_rows[cpl][r];
        *any_high = s_cu_high[cpl];
        md_stat_cu_skip++;
        return 0;
    }
    if (wc <= 64 && hc <= 128 && md_render_rowmask) {
        uint8_t rh_in[128];
        memcpy(rh_in, rowhigh, (size_t)hc);
        uint8_t *used = s_cu_used[cpl];
        memset(used, 0, sizeof s_cu_used[0]);
        /* Maska kolumn na wiersz komórek (faza 4, 1.12.2026): przy przewijaniu co linię każda
           linia ma inne c0 i stara droga sprawdzała 41 komórek w każdej linii (~9000 na plan,
           Amiga 1: aktualizacja B/A 0,9/0,8 ms w grze). Tu linie tylko składają maski kolumn
           (dwa słowa na wiersz), a każda widoczna komórka jest sprawdzana raz. */
        static uint32_t tlo[64], thi[64], rlo[128], rhi[128];
        static int t_wc = 0;
        static uint8_t rows[128];
        if (t_wc != wc) {
            for (int c0 = 0; c0 < wc; c0++) {
                uint32_t lo = 0, hi = 0;
                for (int c = 0; c <= W / 8; c++) {
                    int cx = (c0 + c) & (wc - 1);
                    if (cx < 32) lo |= 1UL << cx; else hi |= 1UL << (cx - 32);
                }
                tlo[c0] = lo; thi[c0] = hi;
            }
            t_wc = wc;
        }
        int nr = 0;
        for (int y = 0; y < vis; y++) {
            if (skip && skip[y]) continue;
            int rr = ((y + vs[y]) & my) >> 3, c0 = ((-hs[y]) & mx) >> 3;
            if (!(rlo[rr] | rhi[rr])) rows[nr++] = (uint8_t)rr;
            rlo[rr] |= tlo[c0]; rhi[rr] |= thi[c0];
        }
        int pl = (stamp == s_stamp_a) ? 1 : 0;
        md_dbg_cu_rows[pl] += (uint32_t)nr;
        int usepm = md_render_chgmap && s_chg_ok;
        uint16_t pmid = (uint16_t)(s_pm_id - 1);         /* znacznik poprzedniego renderu */
        for (int i = 0; i < nr; i++) {
            int rr = rows[i];
            uint32_t rowoff = nt + (uint32_t)rr * wc * 2;
            int pmv = usepm && s_pmstamp[pl][rr] == pmid;
            for (int half = 0; half < 2; half++) {
                uint32_t m = half ? rhi[rr] : rlo[rr];
                uint32_t pm = pmv ? (half ? s_pmhi[pl][rr] : s_pmlo[pl][rr]) : 0;
                for (int b = 0; m; b++, m >>= 1, pm >>= 1) {
                    if (!(m & 1)) continue;
                    int cx = half * 32 + b, k = rr * wc + cx;
                    md_dbg_cu_cells[pl]++;
                    uint32_t off = rowoff + (uint32_t)cx * 2;
                    if ((pm & 1) && !s_chg[(off & 0xFFFF) >> 5] && !s_chg[ents[k] & 0x7FF]) {
                        used[(ents[k] & 0x7FF) >> 3] |= (uint8_t)(1u << (ents[k] & 7));
                        if (ents[k] & 0x8000) { high = 1; rowhigh[rr] = 1; }
                        continue;                       /* widoczna w poprzednim renderze, bez zmian */
                    }
                    uint16_t ent = (uint16_t)((vram[off & 0xFFFF] << 8) | vram[(off + 1) & 0xFFFF]);
                    uint16_t ver = md_tile_ver[ent & 0x7FF];
                    used[(ent & 0x7FF) >> 3] |= (uint8_t)(1u << (ent & 7));
                    if (ent & 0x8000) { high = 1; rowhigh[rr] = 1; }
                    if (ent != ents[k] || ver != vers[k]) {
                        ents[k] = ent; vers[k] = ver;
                        render(cx, rr, ent, k);
                        redraw++;
                    }
                }
            }
            s_pmlo[pl][rr] = rlo[rr]; s_pmhi[pl][rr] = rhi[rr]; s_pmstamp[pl][rr] = s_pm_id;
            rlo[rr] = rhi[rr] = 0;
        }
        *any_high = high;
        /* zapamiętaj wejście i wynik (wiersze wysokie dodane w tym wywołaniu) do pominięcia */
        s_cu_ok[pl] = vis <= H;                   /* wirtualne linie kolumn (vis > H): bez pominięcia */
        s_cu_nt[pl] = nt; s_cu_wc[pl] = wc; s_cu_hc[pl] = hc; s_cu_vis[pl] = vis;
        s_cu_hasskip[pl] = skip != NULL; s_cu_high[pl] = high;
        if (vis <= H) {
            memcpy(s_cu_hs[pl], hs, (size_t)vis * 2); memcpy(s_cu_vs[pl], vs, (size_t)vis * 2);
            if (skip) memcpy(s_cu_skip[pl], skip, (size_t)vis);
        }
        for (int r = 0; r < hc; r++) s_cu_rows[pl][r] = (uint8_t)(rowhigh[r] && !rh_in[r]);
        md_stat_cu_run++;
        return redraw;
    }
    s_cu_ok[cpl] = 0;
    uint16_t id = s_stamp_id;
    int prow = -1, pc0 = -1;
    for (int y = 0; y < vis; y++) {
        if (skip && skip[y]) continue;
        int rr = ((y + vs[y]) & my) >> 3, c0 = ((-hs[y]) & mx) >> 3;
        if (rr == prow && c0 == pc0) continue;
        prow = rr; pc0 = c0;
        uint32_t rowoff = nt + (uint32_t)rr * wc * 2;
        for (int c = 0; c <= W / 8; c++) {
            int cx = (c0 + c) & (wc - 1), k = rr * wc + cx;
            if (stamp[k] == id) continue;
            stamp[k] = id;
            uint32_t off = rowoff + (uint32_t)cx * 2;
            uint16_t ent = (uint16_t)((vram[off & 0xFFFF] << 8) | vram[(off + 1) & 0xFFFF]);
            uint16_t ver = md_tile_ver[ent & 0x7FF];
            high |= ent >> 15;
            if (ent & 0x8000) rowhigh[rr] = 1;
            if (ent != ents[k] || ver != vers[k]) {
                ents[k] = ent; vers[k] = ver;
                render(cx, rr, ent, k);
                redraw++;
            }
        }
    }
    *any_high = high;
    return redraw;
}
static void bc_render_cell_k(int cx, int cy, uint16_t ent, int k) { (void)k; bc_render_cell(cx, cy, ent); }

/* Aktualizacja pamięci podręcznej planu B dla komórek widocznych w którejkolwiek linii. */
static int bc_update_lines(uint32_t nt, const int16_t *hsb, const int16_t *vsb, int vis, int *any_high,
                           uint8_t *rowhigh)
{
    int wc, hc;
    plane_size(&wc, &hc);
    if (wc * hc > BC_MAXCELLS) return 0;
    if (!s_bc || wc != s_bc_wc || hc != s_bc_hc) {
        s_bc = plane_alloc(&s_bc_raw, (size_t)wc * 8 * hc * 8, 0);
        if (!s_bc) return 0;
        s_bc_wc = wc; s_bc_hc = hc; s_bc_nt = 0xFFFFFFFFUL;
    }
    if (md_render_bhcache && (!s_bh || wc != s_bh_wc || hc != s_bh_hc)) {
        s_bh = plane_alloc(&s_bh_raw, (size_t)wc * 8 * hc * 8, 2);
        /* nowy bufor wyzerowany, wszystkie komórki „puste” (wspólna poprawka portów MD, BattleTech d6f3f63:
           komórki niskie są czyszczone w s_bh tylko, gdy nie są puste – po przydziale zostawały śmieci) */
        if (s_bh) { memset(s_bh, 0, (size_t)wc * 8 * hc * 8); memset(s_bh_empty, 1, sizeof s_bh_empty); }
        s_bh_wc = wc; s_bh_hc = hc;
        s_bc_nt = 0xFFFFFFFFUL;                   /* pełne przerysowanie wypełni też s_bh */
    }
    static uint32_t bc_gen2 = 0xFFFFFFFFUL;
    int full = (nt != s_bc_nt) || (s_tab_bg != s_bc_bg) || (bc_gen2 != s_tab_gen);
    s_bc_nt = nt; s_bc_bg = s_tab_bg; bc_gen2 = s_tab_gen;
    md_stat_bc_redraw += cells_update(nt, wc, hc, hsb, vsb, vis, NULL, full, s_stamp_b, s_bc_ent, s_bc_ver,
                                      bc_render_cell_k, any_high, rowhigh);
    return 1;
}

/* Plan A z pamięci podręcznej (s_ac: komórki jako indeksy, 0 = przezroczysty; znaczniki
   pusta / pełna / wpis): aktualizacja komórek widocznych w liniach poza oknem. */
static int ac_update_lines(uint32_t nt, const int16_t *hsa, const int16_t *vsa, int vis,
                           const uint8_t *inwin, uint8_t *rowhigh)
{
    int wc, hc;
    plane_size(&wc, &hc);
    if (wc * hc > BC_MAXCELLS) return 0;
    if (!s_ac || wc != s_ac_wc || hc != s_ac_hc) {
        s_ac = plane_alloc(&s_ac_raw, (size_t)wc * 8 * hc * 8, 1);
        if (!s_ac) return 0;
        s_ac_wc = wc; s_ac_hc = hc; s_ac_nt = 0xFFFFFFFFUL;
    }
    int full = (nt != s_ac_nt) || (s_ac_gen != s_tab_gen);
    s_ac_nt = nt; s_ac_gen = s_tab_gen;
    int hi;
    md_stat_ac_redraw += cells_update(nt, wc, hc, hsa, vsa, vis, inwin, full, s_stamp_a, s_ac_ent, s_ac_ver,
                                      ac_render_cell, &hi, rowhigh);
    return 1;
}

/* Jedna linia planu A z pamięci podręcznej, komórki o priorytecie prio. */
static void line_a_cached(uint8_t *d, int y, int hs, int vs, int prio)
{
    int wc = s_ac_wc, hc = s_ac_hc, pw = wc * 8, mx = pw - 1, my = hc * 8 - 1;
    int sy = (y + vs) & my;
    int krow = (sy >> 3) * wc;
    const uint8_t *src = s_ac + sy * pw;
    int sx = (-hs) & mx, x = 0;
    while (x < W) {
        int tx = sx & 7, n = 8 - tx;
        if (n > W - x) n = W - x;
        int k = krow + (sx >> 3);
        if (!s_ac_empty[k] && (int)(s_ac_ent[k] >> 15) == prio) {
            const uint8_t *s = src + sx;
            if (n == 8) {
                if (s_ac_full[k]) { put32(d + x, get32(s)); put32(d + x + 4, get32(s + 4)); }
                else ac_merge8(d + x, s);
            } else {
                for (int i = 0; i < n; i++) if (s[i]) d[x + i] = s[i];
            }
        }
        x += n; sx = (sx + n) & mx;
    }
}

/* Jedna linia komórek wysokich planu B z s_bh (jak line_a_cached, prio 1). */
static void line_bh_cached(uint8_t *d, int y, int hs, int vs)
{
    int wc = s_bh_wc, hc = s_bh_hc, pw = wc * 8, mx = pw - 1, my = hc * 8 - 1;
    int sy = (y + vs) & my;
    int krow = (sy >> 3) * wc;
    const uint8_t *src = s_bh + sy * pw;
    int sx = (-hs) & mx, x = 0;
    while (x < W) {
        int tx = sx & 7, n = 8 - tx;
        if (n > W - x) n = W - x;
        int k = krow + (sx >> 3);
        if (!s_bh_empty[k]) {
            const uint8_t *s = src + sx;
            if (n == 8) {
                if (s_bh_full[k]) { put32(d + x, get32(s)); put32(d + x + 4, get32(s + 4)); }
                else ac_merge8(d + x, s);
            } else {
                for (int i = 0; i < n; i++) if (s[i]) d[x + i] = s[i];
            }
        }
        x += n; sx = (sx + n) & mx;
    }
}

/* Plan B (pamięć podręczna, nieprzezroczysty) i niski plan A w jednym przebiegu linii:
   każdy piksel bufora zapisany raz, bez odczytu bufora. Odcinki według komórek A. */
uint32_t md_stat_fused_lines;
int      md_render_fused = 1;                     /* opcja NOFUSED */
static void line_ba_fused(uint8_t *d, int y, int hsa, int vsa, int hsb, int vsb)
{
    int wca = s_ac_wc, pwa = wca * 8, mxa = pwa - 1, mya = s_ac_hc * 8 - 1;
    int pwb = s_bc_wc * 8, mxb = pwb - 1, myb = s_bc_hc * 8 - 1;
    int sya = (y + vsa) & mya, krow = (sya >> 3) * wca;
    const uint8_t *srca = s_ac + sya * pwa;
    const uint8_t *srcb = s_bc + ((y + vsb) & myb) * pwb;
    int sxa = (-hsa) & mxa, sxb0 = (-hsb) & mxb;
    int x = 0;
    md_stat_fused_lines++;
    while (x < W) {
        int tx = sxa & 7, n = 8 - tx;
        if (n > W - x) n = W - x;
        int k = krow + (sxa >> 3);
        int pb = (sxb0 + x) & mxb;
        const uint8_t *sb = srcb + pb;
        int bwrap = pb + n > pwb;
        int a_low = !s_ac_empty[k] && !(s_ac_ent[k] >> 15);
        if (n == 8 && !bwrap) {
            if (a_low && s_ac_full[k]) {
                const uint8_t *sa = srca + sxa;
                put32(d + x, get32(sa)); put32(d + x + 4, get32(sa + 4));
            } else if (!a_low) {
                put32(d + x, get32(sb)); put32(d + x + 4, get32(sb + 4));
            } else {
                const uint8_t *sa = srca + sxa;
                uint32_t v0 = get32(sa), v1 = get32(sa + 4), b0 = get32(sb), b1 = get32(sb + 4);
                if (v0) { uint32_t m = v0 | (v0 >> 1) | (v0 >> 2) | (v0 >> 3) | (v0 >> 4) | (v0 >> 5) | (v0 >> 6);
                          m = (m & 0x01010101UL) * 0xFFU; b0 = (b0 & ~m) | v0; }
                if (v1) { uint32_t m = v1 | (v1 >> 1) | (v1 >> 2) | (v1 >> 3) | (v1 >> 4) | (v1 >> 5) | (v1 >> 6);
                          m = (m & 0x01010101UL) * 0xFFU; b1 = (b1 & ~m) | v1; }
                put32(d + x, b0); put32(d + x + 4, b1);
            }
        } else {
            for (int i = 0; i < n; i++) {
                uint8_t v = a_low ? srca[sxa + i] : 0;
                d[x + i] = v ? v : srcb[(pb + i) & mxb];
            }
        }
        x += n; sxa = (sxa + n) & mxa;
    }
}

/* Cała linia planów w jednym przebiegu (md_render_hibit, faza 4 Contry 1.12.2026):
   B (s_bc, nieprzezroczysty), A niski, B wysoki (s_bh, 0 = brak), A wysoki – piksele planów
   wysokich z bitem 7 (niskie sprite'y ich nie zasłaniają, ekran CLUT ma kolory 128+ jak 0+).
   Zastępuje line_ba_fused + przebieg 2 dla linii poza oknem. bhl = linia ma komórki B wysokie. */
uint32_t md_stat_allfused_lines;
static void line_all_fused(uint8_t *d, int y, int hsa, int vsa, int hsb, int vsb, int bhl)
{
    int wca = s_ac_wc, pwa = wca * 8, mxa = pwa - 1, mya = s_ac_hc * 8 - 1;
    int pwb = s_bc_wc * 8, mxb = pwb - 1, myb = s_bc_hc * 8 - 1;
    int sya = (y + vsa) & mya, krow = (sya >> 3) * wca;
    const uint8_t *srca = s_ac + sya * pwa;
    int syb = (y + vsb) & myb;
    const uint8_t *srcb = s_bc + syb * pwb;
    const uint8_t *srch = s_bh + syb * pwb;
    int sxa = (-hsa) & mxa, sxb0 = (-hsb) & mxb;
    int x = 0;
    md_stat_allfused_lines++;
    while (x < W) {
        int tx = sxa & 7, n = 8 - tx;
        if (n > W - x) n = W - x;
        int k = krow + (sxa >> 3);
        int pb = (sxb0 + x) & mxb;
        int a_ne = !s_ac_empty[k], a_hi = a_ne && (s_ac_ent[k] >> 15);
        const uint8_t *sa = srca + sxa;
        if (n == 8 && pb + 8 <= pwb) {
            if (a_hi && s_ac_full[k]) {
                put32(d + x, get32(sa) | 0x80808080UL); put32(d + x + 4, get32(sa + 4) | 0x80808080UL);
            } else {
                const uint8_t *sb = srcb + pb;
                uint32_t b0 = get32(sb), b1 = get32(sb + 4);
                if (a_ne && !a_hi) {
                    uint32_t v0 = get32(sa), v1 = get32(sa + 4);
                    if (s_ac_full[k]) { b0 = v0; b1 = v1; }
                    else {
                        if (v0) { uint32_t m = v0 | (v0 >> 1) | (v0 >> 2) | (v0 >> 3) | (v0 >> 4) | (v0 >> 5) | (v0 >> 6);
                                  m = (m & 0x01010101UL) * 0xFFU; b0 = (b0 & ~m) | v0; }
                        if (v1) { uint32_t m = v1 | (v1 >> 1) | (v1 >> 2) | (v1 >> 3) | (v1 >> 4) | (v1 >> 5) | (v1 >> 6);
                                  m = (m & 0x01010101UL) * 0xFFU; b1 = (b1 & ~m) | v1; }
                    }
                }
                if (bhl) {
                    const uint8_t *sh = srch + pb;
                    uint32_t h0 = get32(sh), h1 = get32(sh + 4);
                    if (h0) { uint32_t m = h0 | (h0 >> 1) | (h0 >> 2) | (h0 >> 3) | (h0 >> 4) | (h0 >> 5) | (h0 >> 6);
                              m = (m & 0x01010101UL) * 0xFFU; b0 = (b0 & ~m) | h0 | (m & 0x80808080UL); }
                    if (h1) { uint32_t m = h1 | (h1 >> 1) | (h1 >> 2) | (h1 >> 3) | (h1 >> 4) | (h1 >> 5) | (h1 >> 6);
                              m = (m & 0x01010101UL) * 0xFFU; b1 = (b1 & ~m) | h1 | (m & 0x80808080UL); }
                }
                if (a_hi) {
                    uint32_t v0 = get32(sa), v1 = get32(sa + 4);
                    if (v0) { uint32_t m = v0 | (v0 >> 1) | (v0 >> 2) | (v0 >> 3) | (v0 >> 4) | (v0 >> 5) | (v0 >> 6);
                              m = (m & 0x01010101UL) * 0xFFU; b0 = (b0 & ~m) | v0 | (m & 0x80808080UL); }
                    if (v1) { uint32_t m = v1 | (v1 >> 1) | (v1 >> 2) | (v1 >> 3) | (v1 >> 4) | (v1 >> 5) | (v1 >> 6);
                              m = (m & 0x01010101UL) * 0xFFU; b1 = (b1 & ~m) | v1 | (m & 0x80808080UL); }
                }
                put32(d + x, b0); put32(d + x + 4, b1);
            }
        } else {
            for (int i = 0; i < n; i++) {
                int q = (pb + i) & mxb;
                uint8_t v = srcb[q], a = a_ne ? sa[i] : 0;
                if (a && !a_hi) v = a;
                if (bhl && srch[q]) v = (uint8_t)(srch[q] | 0x80);
                if (a && a_hi) v = (uint8_t)(a | 0x80);
                d[x + i] = v;
            }
        }
        x += n; sxa = (sxa + n) & mxa;
    }
}

/* Komórki wysokie jednej linii z listy kolumn wiersza (przycięte do ekranu, z zawinięciem). */
static void line_high_cells(uint8_t *d, const uint8_t *vram, uint32_t nt, int wc, int hc, int hs, int vs, int y,
                            const uint8_t *hn, uint8_t (*hcols)[128])
{
    int pw = wc * 8, mx = pw - 1, my = hc * 8 - 1;
    int rr = ((y + vs) & my) >> 3;
    int n = hn[rr];
    const uint8_t *cols = hcols[rr];
    for (int i = 0; i < n; i++) {
        int xs = (cols[i] * 8 + hs) & mx;              /* x ekranu lewej krawędzi komórki */
        if (xs + 8 > pw) line_plane(d, vram, nt, wc, hc, hs, vs, y, 1, 0, xs + 8 - pw);   /* zawinięta przez lewą krawędź */
        for (int x = xs; x < W; x += pw)                                                 /* plan 32 komórek (256 px) – powtórzenia */
            line_plane(d, vram, nt, wc, hc, hs, vs, y, 1, x, x + 8 < W ? x + 8 : W);
    }
}

static int lines_struct_same(const md_line_state_t *ls, int vis)
{
    static const uint8_t rr[] = { 1, 2, 3, 4, 5, 7, 11, 12, 13, 16, 17, 18 };
    for (int y = 1; y < vis; y++)
        for (unsigned k = 0; k < sizeof rr; k++) {
            uint8_t a = ls[y].regs[rr[k]], b = ls[0].regs[rr[k]];
            if (rr[k] == 11) { a &= 4; b &= 4; }
            if (a != b) return 0;
        }
    return 1;
}

/* SoR2 faza 4 (2.12.2026): zachowane plany. Tło (B + A niski, line_ba_fused / line_all_fused,
   linie poza oknem) zmienia się w ok. 16% klatek (przewinięcie), a składane było w każdej:
   4,2 ms na Amidze 2. Gdy stan planów jest taki sam jak w poprzedniej klatce (przewinięcie
   każdej linii, okno, bazy tablic, tło, 0 przerysowanych komórek w pamięciach podręcznych),
   złożone tło leży w s_pk, a bufor klatki dostaje z niego tylko pola 32 px, gdzie poprzednio
   (w tym buforze) rysowały sprite'y. Każdy bufor klatki (podwójne buforowanie) ma swoją maskę
   i numer wersji tła. md_render_pkeep = 0 (opcja NOPKEEP): stara droga. Sprawdzenie: PC
   US_CHECK_RENDER / US_CHECK_LINES (ten sam bufor co klatkę – droga przywracania). */
int md_render_pkeep = 1;
uint32_t md_stat_pk_direct, md_stat_pk_fill, md_stat_pk_copy, md_stat_pk_rest, md_stat_pk_chunks;
#define PK_NB 4
static struct { const uint8_t *p; uint32_t gen; uint16_t m[H]; } s_pk_ob[PK_NB];
static int      s_pk_obn = 0;
static uint8_t *s_pk = NULL, *s_pk_raw = NULL;
static uint32_t s_pk_gen = 0;
static int      s_pk_valid = 0, s_pk_prev_ok = 0, s_pk_run = 0;   /* run: klatek pod rząd bez zmian planów */
static int16_t  s_pk_hsa[H], s_pk_hsb[H], s_pk_vsa[H], s_pk_vsb[H];
static uint8_t  s_pk_inwin[H];
static uint32_t s_pk_key[8];
static int pk_ob_index(const uint8_t *out)
{
    for (int i = 0; i < s_pk_obn; i++) if (s_pk_ob[i].p == out) return i;
    int i = s_pk_obn < PK_NB ? s_pk_obn++ : 0;   /* więcej buforów niż PK_NB: zastąp pierwszy */
    s_pk_ob[i].p = out; s_pk_ob[i].gen = 0;
    return i;
}
/* Nakładki portu narysowane w buforze: następnym razem pełna kopia tła. */
void md_render_pk_forget(const uint8_t *out)
{
    for (int i = 0; i < s_pk_obn; i++) if (s_pk_ob[i].p == out) s_pk_ob[i].gen = 0;
}

static void lines_slow(uint8_t *out, const md_line_state_t *ls, int vis)
{
    md_stat_lines_slow++;
    md_render_pk_forget(out);                       /* bufor nadpisany: zachowane plany nieważne (BattleTech 31af1d6) */
    md_render_frame_ref(NULL, out, ls, vis);
    for (int i = 0; i < W * vis; i++) out[i] = LUT(out[i] & 63);
    if (vis < H) memset(out + vis * W, LUT(ls[0].regs[7] & 0x3F), (size_t)(H - vis) * W);
}

/* Diagnostyka (PC US_VDPSTATS, 2.12.2026): dlaczego klatka poszłaby drogą wzorcową
   (lines_slow) – maska bitów, 0 = droga szybka. Te same warunki co frame_lines_impl:
   1 rejestry struktury różne w klatce, 2 H32, 4 przewijanie pionowe co 2 kolumny różne w planie B (R11 bit 2),
   8 cień/podświetlenie (R12 bit 3), 16 obraz wyłączony (R1 bit 6), 32 okno w kolumnach. */
int md_lines_slow_reason(const md_line_state_t *ls, int vis)
{
    if (vis > H) vis = H;
    const uint8_t *r = ls[0].regs;
    int m = 0;
    if (!lines_struct_same(ls, vis)) m |= 1;
    if (!(r[12] & 0x81)) m |= 2;
    if (r[11] & 4) {                              /* kolumny: wzorzec tylko przy różnych kolumnach B (3.12.2026) */
        extern int md_render_vcol;
        int vb = 0;
        for (int y = 0; y < vis; y++) vb |= ls[y].pad[0] & 2;
        if (vb || !md_render_vcol) m |= 4;
    }
    if (r[12] & 8) m |= 8;
    if (!(r[1] & 0x40)) m |= 16;
    uint8_t keep_regs[24];
    memcpy(keep_regs, md.vdp.regs, 24);
    memcpy(md.vdp.regs, r, 24);
    if (win_has_cols()) m |= 32;
    memcpy(md.vdp.regs, keep_regs, 24);
    return m;
}

/* Przewijanie pionowe co 2 kolumny (R11 bit 2), 3.12.2026. Z Contry 0.05: znaczniki
   „kolumny różne” z md_line_capture (pad[0]); gdy w żadnej linii kolumny planu się nie różnią,
   zwykła droga (przewinięcie kolumny 0 = VSRAM 0..3). SoR2 (statek w etapie 3): różne są kolumny
   planu A (B nigdy) – plan A rysowany odcinkami komórek, każdy z wierszem swojej kolumny
   (line_ba_fused_cols, line_a_cached_cols); pamięć podręczna A dostaje „wirtualne linie” (linia ×
   różne wiersze kolumn) jak plan B w Contrze. Kolumny planu B: droga wzorcowa (w SoR2 nie ma).
   Kolumna piksela x: ((x − (hs & 15) + 16) >> 4) − 1, ograniczona do 0..19 (jak vdp_ref.c);
   granice kolumn leżą na granicach komórek planu, więc odcinek 8 px ma jedną kolumnę. */
int      md_render_vcol = 1;                      /* 0 = takie klatki drogą wzorcową (NOVCOL) */
uint32_t md_stat_vcol_frames, md_stat_vcol_uniform;
static inline int vcol_vs(const md_line_state_t *s, int c, int off)
{
    return ((s->vsram[c * 4 + off] << 8) | s->vsram[c * 4 + off + 1]) & 0x3FF;
}
static int vcol_varies(const md_line_state_t *ls, int vis, int bit)
{
    for (int y = 0; y < vis; y++) if (ls[y].pad[0] & bit) return 1;
    return 0;
}
static inline int vcol_of(int x, int f)
{
    int c = ((x - f + 16) >> 4) - 1;
    return c < 0 ? 0 : c > 19 ? 19 : c;
}
/* line_ba_fused z planem A w kolumnach: va[c] = przewinięcie pionowe kolumny c. */
static void line_ba_fused_cols(uint8_t *d, int y, int hsa, const int16_t *va, int hsb, int vsb)
{
    int wca = s_ac_wc, pwa = wca * 8, mxa = pwa - 1, mya = s_ac_hc * 8 - 1;
    int pwb = s_bc_wc * 8, mxb = pwb - 1, myb = s_bc_hc * 8 - 1;
    const uint8_t *srcb = s_bc + ((y + vsb) & myb) * pwb;
    int sxa = (-hsa) & mxa, sxb0 = (-hsb) & mxb, f = hsa & 15;
    int x = 0, c = 0, nb = f + 16;                  /* kolumna c do x < nb */
    const uint8_t *ra[20]; int kr[20];
    for (int i = 0; i < 20; i++) { int sya = (y + va[i]) & mya; ra[i] = s_ac + sya * pwa; kr[i] = (sya >> 3) * wca; }
    md_stat_fused_lines++;
    while (x < W) {
        int tx = sxa & 7, n = 8 - tx;
        if (n > W - x) n = W - x;
        while (x >= nb && c < 19) { c++; nb += 16; }
        const uint8_t *srca = ra[c];
        int k = kr[c] + (sxa >> 3);
        int pb = (sxb0 + x) & mxb;
        const uint8_t *sb = srcb + pb;
        int bwrap = pb + n > pwb;
        int a_low = !s_ac_empty[k] && !(s_ac_ent[k] >> 15);
        if (n == 8 && !bwrap) {
            if (a_low && s_ac_full[k]) {
                const uint8_t *sa = srca + sxa;
                put32(d + x, get32(sa)); put32(d + x + 4, get32(sa + 4));
            } else if (!a_low) {
                put32(d + x, get32(sb)); put32(d + x + 4, get32(sb + 4));
            } else {
                const uint8_t *sa = srca + sxa;
                uint32_t v0 = get32(sa), v1 = get32(sa + 4), b0 = get32(sb), b1 = get32(sb + 4);
                if (v0) { uint32_t m = v0 | (v0 >> 1) | (v0 >> 2) | (v0 >> 3) | (v0 >> 4) | (v0 >> 5) | (v0 >> 6);
                          m = (m & 0x01010101UL) * 0xFFU; b0 = (b0 & ~m) | v0; }
                if (v1) { uint32_t m = v1 | (v1 >> 1) | (v1 >> 2) | (v1 >> 3) | (v1 >> 4) | (v1 >> 5) | (v1 >> 6);
                          m = (m & 0x01010101UL) * 0xFFU; b1 = (b1 & ~m) | v1; }
                put32(d + x, b0); put32(d + x + 4, b1);
            }
        } else {
            for (int i = 0; i < n; i++) {
                uint8_t v = a_low ? srca[sxa + i] : 0;
                d[x + i] = v ? v : srcb[(pb + i) & mxb];
            }
        }
        x += n; sxa = (sxa + n) & mxa;
    }
}
/* line_a_cached z planem A w kolumnach. */
static void line_a_cached_cols(uint8_t *d, int y, int hs, const int16_t *va, int prio)
{
    int wc = s_ac_wc, hc = s_ac_hc, pw = wc * 8, mx = pw - 1, my = hc * 8 - 1;
    int sx = (-hs) & mx, x = 0, c = 0, nb = (hs & 15) + 16;
    const uint8_t *ra[20]; int kr[20];
    for (int i = 0; i < 20; i++) { int sy = (y + va[i]) & my; ra[i] = s_ac + sy * pw; kr[i] = (sy >> 3) * wc; }
    while (x < W) {
        int tx = sx & 7, n = 8 - tx;
        if (n > W - x) n = W - x;
        while (x >= nb && c < 19) { c++; nb += 16; }
        int k = kr[c] + (sx >> 3);
        if (!s_ac_empty[k] && (int)(s_ac_ent[k] >> 15) == prio) {
            const uint8_t *s = ra[c] + sx;
            if (n == 8) {
                if (s_ac_full[k]) { put32(d + x, get32(s)); put32(d + x + 4, get32(s + 4)); }
                else ac_merge8(d + x, s);
            } else {
                for (int i = 0; i < n; i++) if (s[i]) d[x + i] = s[i];
            }
        }
        x += n; sx = (sx + n) & mx;
    }
}
/* Plan A bez pamięci podręcznej (zapas): line_plane odcinkami kolumn. */
static void line_plane_cols(uint8_t *d, const uint8_t *vram, uint32_t nt, int wc, int hc,
                            int hs, const int16_t *va, int y, int prio)
{
    int f = hs & 15, x = 0;
    while (x < W) {
        int c = vcol_of(x, f), nx = f + 16 * (c + 1);
        if (c == 19 || nx > W) nx = W;
        if (nx <= x) nx = W;
        line_plane(d, vram, nt, wc, hc, hs, va[c], y, prio, x, nx);
        x = nx;
    }
}

static void frame_lines_impl(uint8_t *out, const md_line_state_t *ls, int vis)
{
    if (vis > H) vis = H;
    const uint8_t *r = ls[0].regs;
    if (!lines_struct_same(ls, vis) || !(r[12] & 0x81) || (r[12] & 8) || !(r[1] & 0x40)) {
        lines_slow(out, ls, vis); return;
    }
    int vcola = 0;                                  /* plan A: przewijanie pionowe różne w kolumnach */
    if (r[11] & 4) {
        if (!md_render_vcol || vcol_varies(ls, vis, 2)) { lines_slow(out, ls, vis); return; }   /* kolumny B: wzorzec */
        vcola = vcol_varies(ls, vis, 1);
        if (!vcola) md_stat_vcol_uniform++;
    }
    /* rejestry struktury z linii 0 do md.vdp na czas rysowania (win_*, plane_size, sprite'y) */
    uint8_t keep_regs[24];
    memcpy(keep_regs, md.vdp.regs, 24);
    memcpy(md.vdp.regs, r, 24);
    if (win_has_cols()) { memcpy(md.vdp.regs, keep_regs, 24); lines_slow(out, ls, vis); return; }
    md_stat_lines_fast++;
    if (++s_stamp_id == 0) { memset(s_stamp_a, 0, sizeof s_stamp_a); memset(s_stamp_b, 0, sizeof s_stamp_b); s_stamp_id = 1; }
    uint8_t bg = LUT(r[7] & 0x3F);
    build_tables(bg);
    const uint8_t *vram = md.vdp.vram;
    uint32_t nt_a = ((uint32_t)(r[2] & 0x38)) << 10;
    uint32_t nt_b = ((uint32_t)(r[4] & 0x07)) << 13;
    int wc, hc;
    plane_size(&wc, &hc);
    static int16_t hsa[H], hsb[H], vsa[H], vsb[H];
    for (int y = 0; y < vis; y++) {
        const md_line_state_t *s = &ls[y];
        hsa[y] = (int16_t)(((s->hs[0] << 8) | s->hs[1]) & 0x3FF);
        hsb[y] = (int16_t)(((s->hs[2] << 8) | s->hs[3]) & 0x3FF);
        vsa[y] = (int16_t)(((s->vsram[0] << 8) | s->vsram[1]) & 0x3FF);
        vsb[y] = (int16_t)(((s->vsram[2] << 8) | s->vsram[3]) & 0x3FF);
    }
    static int16_t vca[H][20];                      /* przewinięcie kolumn planu A (vcola) */
    if (vcola) {
        for (int y = 0; y < vis; y++) for (int c = 0; c < 20; c++) vca[y][c] = (int16_t)vcol_vs(&ls[y], c, 0);
        md_stat_vcol_frames++;
    }
    int wpos = (r[18] & 0x1F) * 8;
    int b_high = 1;
    /* komórki wysokie planów: lista kolumn dla każdego wiersza komórek (przebieg 2 rysuje
       w linii tylko te komórki, nie całą szerokość) */
    /* Wiersze komórek z komórkami wysokimi (czy linia potrzebuje przebiegu 2): zbierane przy
       aktualizacji widocznych komórek (cells_update); przegląd całej tablicy nazw (64x64 x2 =
       1,2 ms na Amidze 1) tylko dla planu bez pamięci podręcznej. */
    static uint8_t hn_a[128], hn_b[128];
    memset(hn_a, 0, sizeof hn_a); memset(hn_b, 0, sizeof hn_b);
    PROBE(0);
    md_dbg_wc = wc; md_dbg_hc = hc; md_dbg_hrows_a = md_dbg_hrows_b = md_dbg_hl_a = md_dbg_hl_b = 0;
    int pw = wc * 8, mx = pw - 1, my = hc * 8 - 1;
    if (md_render_chgmap) s_pm_id++; else s_chg_ok = 0;
    uint32_t pk_rd0 = md_stat_bc_redraw + md_stat_ac_redraw;
    s_cu_clean = md_render_cuskip && s_chg_ok;
    if (s_cu_clean) cu_collect_dirty(r);
    int cached = md_render_bcache && bc_update_lines(nt_b, hsb, vsb, vis, &b_high, hn_b);
    PROBE(6);
    static uint8_t inwin[H];
    for (int y = 0; y < vis; y++) inwin[y] = (uint8_t)((r[18] & 0x80) ? (y >= wpos) : (y < wpos));
    md_dbg_winl = 0; for (int y = 0; y < vis; y++) md_dbg_winl += inwin[y];
    int wcached = md_render_wcache && md_dbg_winl;
    if (wcached) wc_update(inwin, vis);
    int a_cached;
    if (vcola) {
        /* wirtualne linie: i + vv[i] = y + przewinięcie kolumny (różne wiersze komórek w linii) */
        static int16_t vh[H * 20], vv[H * 20];
        static uint8_t vw[H * 20];
        int nv = 0, mya = hc * 8 - 1;
        for (int y = 0; y < vis; y++) {
            int prev = -1;
            for (int c = 0; c < 20; c++) {
                int v = vca[y][c], rr = ((y + v) & mya) >> 3;
                if (rr == prev) continue;
                prev = rr;
                vh[nv] = hsa[y]; vv[nv] = (int16_t)(v + y - nv); vw[nv] = inwin[y]; nv++;
            }
        }
        a_cached = md_render_acache && ac_update_lines(nt_a, vh, vv, nv, vw, hn_a);
    } else
        a_cached = md_render_acache && ac_update_lines(nt_a, hsa, vsa, vis, inwin, hn_a);
    for (int cy = 0; cy < hc && (!cached || !a_cached || md_render_hnscan); cy++) {
        uint32_t oa = nt_a + (uint32_t)cy * wc * 2, ob = nt_b + (uint32_t)cy * wc * 2;
        for (int cx = 0; cx < wc; cx++) {
            if ((!a_cached || md_render_hnscan) && (vram[(oa + cx * 2) & 0xFFFF] & 0x80)) hn_a[cy] = 1;
            if ((!cached || md_render_hnscan) && (vram[(ob + cx * 2) & 0xFFFF] & 0x80)) hn_b[cy] = 1;
        }
    }
    int bh = cached && md_render_bhcache && s_bh && s_bh_wc == wc && s_bh_hc == hc;
    s_chg_ok = md_render_chgmap;                    /* następny render może korzystać z masek */
    memset(md_tile_dirty, 0, sizeof md_tile_dirty);  /* zmiany do tej chwili już uwzględnione */
    PROBE(7);
    int fused = cached && a_cached && md_render_fused;
    int allf = fused && bh && md_render_hibit && !vcola;   /* plany wysokie też w przebiegu 1 (bit 7) */
    static uint8_t ahl[H];                          /* vcola: linia ma komórkę wysoką A w którejś kolumnie */
    if (vcola) for (int y = 0; y < vis; y++) {
        ahl[y] = 0;
        for (int c = 0; c < 20 && !ahl[y]; c++) ahl[y] = hn_a[((y + vca[y][c]) & my) >> 3];
    }
    int band = md_render_band > 0 ? md_render_band : vis;
    /* zachowane plany: tryb 0 wprost, 1 wypełnij s_pk i kopiuj, 2 pełna kopia, 3 przywróć pola */
    int pkm = 0, pki = -1;
    {
        uint32_t key[8] = { nt_a, nt_b, (uint32_t)wc, (uint32_t)hc, bg, (uint32_t)vis,
                            (uint32_t)(allf ? 2 : fused ? 1 : 0) | ((uint32_t)b_high << 4), s_tab_gen };
        int same = s_pk_prev_ok && md_stat_bc_redraw + md_stat_ac_redraw == pk_rd0
                && memcmp(key, s_pk_key, sizeof key) == 0
                && memcmp(hsa, s_pk_hsa, vis * 2) == 0 && memcmp(hsb, s_pk_hsb, vis * 2) == 0
                && memcmp(vsa, s_pk_vsa, vis * 2) == 0 && memcmp(vsb, s_pk_vsb, vis * 2) == 0
                && memcmp(inwin, s_pk_inwin, vis) == 0;
        memcpy(s_pk_key, key, sizeof key);
        memcpy(s_pk_hsa, hsa, vis * 2); memcpy(s_pk_hsb, hsb, vis * 2);
        memcpy(s_pk_vsa, vsa, vis * 2); memcpy(s_pk_vsb, vsb, vis * 2);
        memcpy(s_pk_inwin, inwin, vis);
        s_pk_prev_ok = 1;
        s_pk_run = same ? s_pk_run + 1 : 0;
        if (md_render_pkeep && fused && md_render_band == 0 && !s_pk)
            s_pk = (uint8_t *)((((uintptr_t)(s_pk_raw = (uint8_t *)malloc(W * H + 16))) + 15) & ~(uintptr_t)15);
        if (vcola) { s_pk_valid = 0; s_pk_prev_ok = 0; }   /* kolumny A: bez zachowanych planów */
        else if (md_render_pkeep && fused && md_render_band == 0 && s_pk_raw) {
            pki = pk_ob_index(out);
            /* wypełnienie dopiero przy drugiej klatce bez zmian: przy przewijaniu co drugą klatkę
               wypełnianie (render + kopia) byłoby droższe od rysowania wprost */
            if (!same || (!s_pk_valid && s_pk_run < 2)) { pkm = 0; s_pk_valid = 0; s_pk_ob[pki].gen = 0; md_stat_pk_direct++; }
            else if (!s_pk_valid) { pkm = 1; s_pk_valid = 1; s_pk_ob[pki].gen = ++s_pk_gen; md_stat_pk_fill++; }
            else if (s_pk_ob[pki].gen != s_pk_gen) { pkm = 2; s_pk_ob[pki].gen = s_pk_gen; md_stat_pk_copy++; }
            else { pkm = 3; md_stat_pk_rest++; }
        } else s_pk_valid = 0;
    }
    uint16_t *pkmask = pki >= 0 ? s_pk_ob[pki].m : NULL;
    if (md_render_band > 0 && !md_render_nosprites) {
        uint32_t sat = ((uint32_t)(md.vdp.regs[5] & 0x7F)) << 9;
        s_spr_ord_n = sprite_order(sat, s_spr_ord);
    }
    for (int yb = 0; yb < vis; yb += band) {
    int ye = yb + band < vis ? yb + band : vis;
    for (int y = yb; y < ye; y++) {
        uint8_t *d = out + y * W;
        if (pkmask && !inwin[y]) {
            uint8_t *pl = s_pk + y * W;
            if (pkm == 3) {
                unsigned m = pkmask[y];
                for (int c = 0; m; c++, m >>= 1)
                    if (m & 1) { memcpy(d + c * 32, pl + c * 32, 32); md_stat_pk_chunks++; }
            } else if (pkm == 2) {
                memcpy(d, pl, W);
            } else {
                uint8_t *t = pkm == 0 ? d : pl;
                if (allf) line_all_fused(t, y, hsa[y], vsa[y], hsb[y], vsb[y], b_high && hn_b[((y + vsb[y]) & my) >> 3]);
                else      line_ba_fused(t, y, hsa[y], vsa[y], hsb[y], vsb[y]);
                if (pkm != 0) memcpy(d, pl, W);
            }
            pkmask[y] = 0;
        }
        else if (allf && !inwin[y]) line_all_fused(d, y, hsa[y], vsa[y], hsb[y], vsb[y], b_high && hn_b[((y + vsb[y]) & my) >> 3]);
        else if (fused && !inwin[y]) {
            if (vcola) line_ba_fused_cols(d, y, hsa[y], vca[y], hsb[y], vsb[y]);
            else       line_ba_fused(d, y, hsa[y], vsa[y], hsb[y], vsb[y]);
        }
        else if (cached) {
            const uint8_t *src = s_bc + ((y + vsb[y]) & my) * pw;
            int sx0 = (-hsb[y]) & mx, first = pw - sx0;
            if (first > W) first = W;
            bc_copy(d, src + sx0, first);
            if (first < W) bc_copy(d + first, src, W - first);
        } else {
            memset(d, bg, W);
            line_plane(d, vram, nt_b, wc, hc, hsb[y], vsb[y], y, 0, 0, W);
        }
    }
    if (md_render_band == 0) PROBE(1);
    for (int y = yb; y < ye; y++) {
        uint8_t *d = out + y * W;
        if (inwin[y])      { if (wcached) line_window_cached(d, y, 0); else line_window(d, vram, y, 0); }
        else if (fused)    continue;                 /* A niski już w line_ba_fused */
        else if (vcola)    { if (a_cached) line_a_cached_cols(d, y, hsa[y], vca[y], 0);
                             else line_plane_cols(d, vram, nt_a, wc, hc, hsa[y], vca[y], y, 0); }
        else if (a_cached) line_a_cached(d, y, hsa[y], vsa[y], 0);
        else               line_plane(d, vram, nt_a, wc, hc, hsa[y], vsa[y], y, 0, 0, W);
    }
    if (md_render_band == 0) PROBE(2);
    s_spr_protect = allf;
    s_spr_y0 = yb; s_spr_y1 = ye;
    s_pk_mark = pkmask;
    if (!md_render_nosprites) render_sprites_fast(out, 0);
    s_spr_protect = 0;
    if (md_render_band == 0) PROBE(3);
    for (int y = yb; y < ye; y++) {
        uint8_t *d = out + y * W;
        if (allf && !inwin[y]) continue;            /* plany wysokie już w line_all_fused */
        /* (lista komórek wysokich na komórkę była wolniejsza: 4,5 → 6,5 ms, Amiga 2) */
        if (b_high && hn_b[((y + vsb[y]) & my) >> 3]) {
            md_dbg_hl_b++;
            if (bh) line_bh_cached(d, y, hsb[y], vsb[y]);
            else    line_plane(d, vram, nt_b, wc, hc, hsb[y], vsb[y], y, 1, 0, W);
        }
        if (inwin[y]) { if (wcached) line_window_cached(d, y, 1); else line_window(d, vram, y, 1); }
        else if (vcola) {
            if (ahl[y]) {
                md_dbg_hl_a++;
                if (a_cached) line_a_cached_cols(d, y, hsa[y], vca[y], 1);
                else          line_plane_cols(d, vram, nt_a, wc, hc, hsa[y], vca[y], y, 1);
            }
        }
        else if (hn_a[((y + vsa[y]) & my) >> 3]) {
            md_dbg_hl_a++;
            if (a_cached) line_a_cached(d, y, hsa[y], vsa[y], 1);
            else          line_plane(d, vram, nt_a, wc, hc, hsa[y], vsa[y], y, 1, 0, W);
        }
    }
    if (md_render_band == 0) PROBE(4);
    if (!md_render_nosprites) render_sprites_fast(out, 1);
    }                                               /* koniec pasa */
    s_pk_mark = NULL;
    s_spr_y0 = 0; s_spr_y1 = H; s_spr_ord_n = -1;
    if (vis < H) memset(out + vis * W, bg, (size_t)(H - vis) * W);
    md_dbg_bhigh = b_high;
    for (int cy = 0; cy < hc; cy++) { md_dbg_hrows_a += hn_a[cy] != 0; md_dbg_hrows_b += hn_b[cy] != 0; }
    if (md_render_band > 0) { PROBE(1); PROBE(2); PROBE(3); PROBE(4); }
    PROBE(5);
    memcpy(md.vdp.regs, keep_regs, 24);
}

/* H32 (256 pikseli; Ranger X: intro) szybką drogą (2.12.2026). Szybki renderer ma szerokość
   320 na sztywno. Bez okna (R17 = R18 = 0) H32 różni się od H40 tylko szerokością: plany
   (przewinięcie, rozmiar z R16) i sprite'y (X − 128) dają te same piksele 0–255. Na czas
   renderu linie udają H40, potem kolumny 256–319 tłem linii – jak md_render_frame_ref
   (H32 od lewej, reszta tłem). Różnica: limity sprite'ów na linię 20 / 320 zamiast 16 / 256.
   md_render_h32fast = 0 wyłącza (droga wzorcowa). */
int md_render_h32fast = 1;
uint32_t md_stat_h32 = 0;
void md_render_frame_lines(uint8_t *out, const md_line_state_t *ls, int vis)
{
    if (vis > H) vis = H;
    const uint8_t *r = ls[0].regs;
    int h32 = md_render_h32fast && !(r[12] & 0x81) && !r[17] && !r[18];
    if (h32)
        for (int y = 0; y < vis; y++)
            if ((ls[y].regs[12] & 0x81) || ls[y].regs[17] || ls[y].regs[18]) { h32 = 0; break; }
    if (!h32) { frame_lines_impl(out, ls, vis); return; }
    md_render_pk_forget(out);
    md_line_state_t *w = (md_line_state_t *)ls;      /* tylko na czas renderu */
    for (int y = 0; y < vis; y++) w[y].regs[12] |= 0x81;
    frame_lines_impl(out, ls, vis);
    for (int y = 0; y < vis; y++) {
        w[y].regs[12] &= (uint8_t)~0x81;
        memset(out + y * W + 256, LUT(ls[y].regs[7] & 0x3F), W - 256);
    }
    md_render_pk_forget(out);
    s_pk_prev_ok = 0;
    md_stat_h32++;
}

/* Obraz H32 (256 pikseli od lewej) na środek klatki 320 – na ekranie Amigi. Brzegi tłem. */
void md_h32_center(uint8_t *out, int vis, uint8_t bgpen)
{
    for (int y = 0; y < vis; y++) {
        uint8_t *d = out + y * W;
        memmove(d + 32, d, 256);
        memset(d, bgpen, 32);
        memset(d + 288, bgpen, 32);
    }
}
