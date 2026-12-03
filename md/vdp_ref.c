/* md/vdp_ref.c – renderer wzorcowy VDP linia po linii (Contra Hard Corps, 1.12.2026).
 *
 * Prosty i wolny (piksel po pikselu), ma być wierny sprzętowi – według niego
 * sprawdzamy szybkie renderery. Każda linia rysowana ze swoim stanem
 * (md_line_state_t: rejestry, VSRAM, CRAM, przewinięcie poziome), VRAM wspólna.
 *
 * Obsługuje: H40 / H32, plany A, B o rozmiarach z R16, przewijanie poziome całością /
 * co 8 linii / co linię (R11 bity 1–0, w md_line_capture), pionowe całością / co
 * 2 kolumny (R11 bit 2), okno (R3, R17, R18), sprite'y z listy (limit sprite'ów
 * i pikseli na linię, maskowanie X = 0, wcześniejszy na wierzchu, jedna warstwa
 * sprite'ów z priorytetem piksela), priorytety, cień / podświetlenie (R12 bit 3),
 * wyłączony obraz (R1 bit 6 = 0 → kolor tła).
 * Nie obsługuje: przeplotu (R12 bity 2–1), V30 poza liczbą linii, 128 KB VRAM.
 */
#include "md.h"
#include <string.h>

#define RW 320

int md_ref_nolimits = 0;          /* 1 = bez limitów sprite'ów na linię (diagnostyka) */
uint32_t md_ref_masked_lines = 0;  /* linie z maskowaniem sprite'em X = 0 */

static inline uint16_t rd16(const uint8_t *p, uint32_t a)
{
    return (uint16_t)((p[a & 0xFFFF] << 8) | p[(a + 1) & 0xFFFF]);
}

/* CRAM linii > 0 potrzebny tylko w RGB wzorca (PC: porównania). Amiga: tylko linia 0
   (paleta klatki) – 224 × 128 B mniej kopiowania na klatkę (faza 4, 1.12.2026). */
#if defined(__amigaos__) || defined(AMIGA) || defined(__AMIGA__)
int md_line_cram_all = 0;
#else
int md_line_cram_all = 1;
#endif
void md_line_capture(md_line_state_t *ls, int line)
{
    memcpy(ls->regs, md.vdp.regs, 24);
    if ((md.vdp.regs[11] & 4) || md_line_cram_all) memcpy(ls->vsram, md.vdp.vsram, 0x50);
    else memcpy(ls->vsram, md.vdp.vsram, 4);         /* bez przewijania kolumn: tylko A i B */
    /* pad[0]: bit 0 = kolumny A różne, bit 1 = kolumny B różne (R11 bit 2; z Contry 0.05 –
       szybki renderer nie przegląda VSRAM 224 linii) */
    ls->pad[0] = 0;
    if (md.vdp.regs[11] & 4) {
        const uint8_t *v = md.vdp.vsram;
        uint16_t a0 = (uint16_t)(((v[0] << 8) | v[1]) & 0x3FF), b0 = (uint16_t)(((v[2] << 8) | v[3]) & 0x3FF);
        for (int c = 1; c < 20; c++) {
            if ((((v[c * 4] << 8) | v[c * 4 + 1]) & 0x3FF) != a0) ls->pad[0] |= 1;
            if ((((v[c * 4 + 2] << 8) | v[c * 4 + 3]) & 0x3FF) != b0) ls->pad[0] |= 2;
        }
    }
    if (line == 0 || md_line_cram_all) memcpy(ls->cram, md.vdp.cram, 0x80);
    uint32_t base = ((uint32_t)(md.vdp.regs[13] & 0x3F)) << 10;
    uint32_t a;
    switch (md.vdp.regs[11] & 3) {
    case 2:  a = base + (uint32_t)(line & ~7) * 4; break;   /* co 8 linii */
    case 3:  a = base + (uint32_t)line * 4; break;          /* co linię */
    default: a = base; break;                               /* całość (01 = jak co linię pierwszych 8? – całość) */
    }
    for (int i = 0; i < 4; i++) ls->hs[i] = md.vdp.vram[(a + i) & 0xFFFF];
}

/* Kolor CRAM → RGB z trybem cienia / podświetlenia (poziomy jak w VDP: normalny
   2c, cień c, podświetlenie c + 7, skala 0..14). */
uint32_t md_cram_rgb_sh(const uint8_t *cram, int idx)
{
    int mode = idx >> 6, c = idx & 63;
    uint16_t w = (uint16_t)((cram[c * 2] << 8) | cram[c * 2 + 1]);
    int comp[3] = { (w >> 1) & 7, (w >> 5) & 7, (w >> 9) & 7 };
    uint32_t out = 0;
    for (int k = 0; k < 3; k++) {
        int lv = mode == 0 ? comp[k] * 2 : mode == 1 ? comp[k] : comp[k] + 7;
        out = (out << 8) | (uint32_t)(lv * 255 / 14);
    }
    return out;
}

static inline int tpix(const uint8_t *vram, uint16_t ent, int x, int y)
{
    if (ent & 0x1000) y = 7 - y;
    if (ent & 0x0800) x = 7 - x;
    uint8_t b = vram[(((uint32_t)(ent & 0x7FF) << 5) + y * 4 + (x >> 1)) & 0xFFFF];
    return (x & 1) ? (b & 0xF) : (b >> 4);
}

/* Jedna linia. Wyjście: vals[x] = indeks 0..191 (z trybem). */
static void ref_line(uint8_t *vals, const md_line_state_t *s, int y, int *width_out)
{
    const uint8_t *r = s->regs;
    const uint8_t *vram = md.vdp.vram;
    int h40 = (r[12] & 0x81) != 0;
    int width = h40 ? 320 : 256;
    *width_out = width;
    uint8_t bg = r[7] & 0x3F;
    if (!(r[1] & 0x40)) { memset(vals, bg, RW); return; }

    int wcs = r[16] & 3, hcs = (r[16] >> 4) & 3;
    int wc = wcs == 0 ? 32 : wcs == 1 ? 64 : 128;
    int hc = hcs == 0 ? 32 : hcs == 1 ? 64 : 128;
    int mx = wc * 8 - 1, my = hc * 8 - 1;
    uint32_t nta = ((uint32_t)(r[2] & 0x38)) << 10;
    uint32_t ntb = ((uint32_t)(r[4] & 0x07)) << 13;
    uint32_t ntw = h40 ? ((uint32_t)(r[3] & 0x3C)) << 10 : ((uint32_t)(r[3] & 0x3E)) << 10;
    int wwc = h40 ? 64 : 32;
    int hsa = (int)(((s->hs[0] << 8) | s->hs[1]) & 0x3FF);
    int hsb = (int)(((s->hs[2] << 8) | s->hs[3]) & 0x3FF);
    int vcol = (r[11] & 4) != 0;
    int sh = (r[12] & 0x08) != 0;

    /* okno: linia w zakresie pionowym → całe; inaczej kolumny z R17 */
    int wpos_y = (r[18] & 0x1F) * 8;
    int win_line = (r[18] & 0x80) ? (y >= wpos_y) : (y < wpos_y);
    int wpos_x = (r[17] & 0x1F) * 16;

    /* sprite'y tej linii */
    uint8_t spv[RW], spp[RW];
    memset(spv, 0, sizeof spv); memset(spp, 0, sizeof spp);
    if (!md_render_nosprites) {
        uint32_t sat = h40 ? ((uint32_t)(r[5] & 0x7E)) << 9 : ((uint32_t)(r[5] & 0x7F)) << 9;
        int maxlist = h40 ? 80 : 64, maxline = h40 ? 20 : 16, maxpix = width;
        if (md_ref_nolimits) { maxline = 80; maxpix = 80 * 32; }
        int idx = 0, nlist = 0, nline = 0, pix = 0, seen_nonzero_x = 0, masked = 0;
        while (nlist < maxlist) {
            uint32_t e = sat + (uint32_t)idx * 8;
            int sy = (rd16(vram, e) & 0x1FF) - 128;
            uint8_t sz = vram[(e + 2) & 0xFFFF];
            int link = vram[(e + 3) & 0xFFFF] & 0x7F;
            int vcells = (sz & 3) + 1, hcells = ((sz >> 2) & 3) + 1;
            nlist++;
            if (y >= sy && y < sy + vcells * 8) {
                if (nline >= maxline) break;
                nline++;
                uint16_t attr = rd16(vram, e + 4);
                int xraw = rd16(vram, e + 6) & 0x1FF;
                if (xraw == 0) { if (seen_nonzero_x) { masked = 1; md_ref_masked_lines++; } }
                else seen_nonzero_x = 1;
                int sx = xraw - 128;
                int row = y - sy;
                int vf = (attr & 0x1000) != 0, hf = (attr & 0x0800) != 0;
                int trow = vf ? (vcells * 8 - 1 - row) : row;
                int pal = (attr >> 13) & 3, prio = attr >> 15;
                for (int cx = 0; cx < hcells; cx++) {
                    if (pix >= maxpix) break;
                    pix += 8;
                    if (masked) continue;
                    int tcx = hf ? (hcells - 1 - cx) : cx;
                    uint32_t tile = ((uint32_t)(attr & 0x7FF) + (uint32_t)tcx * vcells + (uint32_t)(trow >> 3)) & 0x7FF;
                    for (int tx = 0; tx < 8; tx++) {
                        int px = sx + cx * 8 + tx;
                        if (px < 0 || px >= width) continue;
                        int xx = hf ? 7 - tx : tx;
                        uint8_t b = vram[(tile * 32 + (trow & 7) * 4 + (xx >> 1)) & 0xFFFF];
                        int v = (xx & 1) ? (b & 0xF) : (b >> 4);
                        if (!v || spv[px]) continue;            /* wcześniejszy sprite wygrywa */
                        spv[px] = (uint8_t)(pal * 16 + v);
                        spp[px] = (uint8_t)prio;
                    }
                }
                if (pix >= maxpix) break;
            }
            if (link == 0) break;
            idx = link;
        }
    }

    for (int px = 0; px < width; px++) {
        /* plan B */
        int vsb, vsa;
        if (vcol) {
            int cb = ((px - (hsb & 15) + 16) >> 4) - 1; if (cb < 0) cb = 0; if (cb > 19) cb = 19;
            int ca = ((px - (hsa & 15) + 16) >> 4) - 1; if (ca < 0) ca = 0; if (ca > 19) ca = 19;
            vsa = (s->vsram[ca * 4] << 8) | s->vsram[ca * 4 + 1];
            vsb = (s->vsram[cb * 4 + 2] << 8) | s->vsram[cb * 4 + 3];
        } else {
            vsa = (s->vsram[0] << 8) | s->vsram[1];
            vsb = (s->vsram[2] << 8) | s->vsram[3];
        }
        int bx = (px - hsb) & mx, by = (y + vsb) & my;
        uint16_t eb = rd16(vram, ntb + (uint32_t)((by >> 3) * wc + (bx >> 3)) * 2);
        int vb = tpix(vram, eb, bx & 7, by & 7), pb = eb >> 15;
        /* plan A albo okno */
        int va, pa; uint16_t ea;
        int inwin = win_line || ((r[17] & 0x80) ? (px >= wpos_x) : (px < wpos_x));
        if (inwin) {
            ea = rd16(vram, ntw + (uint32_t)((y >> 3) * wwc + (px >> 3)) * 2);
            va = tpix(vram, ea, px & 7, y & 7);
        } else {
            int ax = (px - hsa) & mx, ay = (y + vsa) & my;
            ea = rd16(vram, nta + (uint32_t)((ay >> 3) * wc + (ax >> 3)) * 2);
            va = tpix(vram, ea, ax & 7, ay & 7);
        }
        pa = ea >> 15;
        int cb_ = vb ? ((eb >> 13) & 3) * 16 + vb : 0;
        int ca_ = va ? ((ea >> 13) & 3) * 16 + va : 0;
        int cs = spv[px], ps = spp[px];

        /* pierwszy nieprzezroczysty od góry: S hi, A hi, B hi, S lo, A lo, B lo, tło */
        int out = bg, from_s = 0;
        if      (cs && ps)       { out = cs; from_s = 1; }
        else if (ca_ && pa)      out = ca_;
        else if (cb_ && pb)      out = cb_;
        else if (cs)             { out = cs; from_s = 1; }
        else if (ca_)            out = ca_;
        else if (cb_)            out = cb_;

        if (sh) {
            int mode = (pa || pb) ? 0 : 1;       /* plany niskie → cień */
            if (from_s && (cs == 0x3E || cs == 0x3F)) {
                /* operator: nie rysowany, zmienia tryb tego, co pod spodem */
                int under = bg;
                if      (ca_ && pa) under = ca_;
                else if (cb_ && pb) under = cb_;
                else if (ca_)       under = ca_;
                else if (cb_)       under = cb_;
                out = under;
                if (cs == 0x3E) mode = mode == 1 ? 0 : 2;
                else            mode = 1;
            } else if (from_s) {
                if (ps || (cs & 15) == 14) mode = 0;
            }
            out += mode * 64;
        }
        vals[px] = (uint8_t)out;
    }
    for (int px = width; px < RW; px++) vals[px] = bg;
}

void md_render_frame_ref(uint32_t *rgb, uint8_t *idx, const md_line_state_t *ls, int vis)
{
    static md_line_state_t cur;
    uint8_t vals[RW];
    for (int y = 0; y < vis; y++) {
        const md_line_state_t *s;
        if (ls) s = &ls[y];
        else { md_line_capture(&cur, y); s = &cur; }
        int width;
        ref_line(vals, s, y, &width);
        if (idx) memcpy(idx + y * RW, vals, RW);
        if (rgb) for (int x = 0; x < RW; x++) rgb[y * RW + x] = md_cram_rgb_sh(s->cram, vals[x]);
    }
}
