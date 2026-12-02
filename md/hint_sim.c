/* md/hint_sim.c – symulacja przerwań HBlank w klatce (Contra Hard Corps, 1.12.2026).
 *
 * Na Amidze gra nie dostaje przerwań HBlank (kod 68000 wykonuje się natywnie, nie ma
 * linii obrazu). Handlery HBlank gry są krótkie i stałe (szablony z ROM-u kopiowane
 * co VBlank pod $FFE004, docs/PORTING.md), więc wykonujemy je tu małym interpreterem
 * podzbioru 68000 – raz na linię, w której przerwanie by przyszło – na stanie VDP
 * z HAL-u (md.vdp, md.ram). Wynik: stan VDP każdej linii (md_line_state_t), jak
 * zapisuje go model linii wersji PC.
 *
 * Model czasu taki sam jak w port/pc/main.c (model linii): licznik HBlank ładowany
 * w VBlanku wartością R10, zmniejszany na końcu każdej linii 0..vis; przy zerze
 * przeładowanie bieżącym R10 i przerwanie; handler wykonuje się na początku
 * następnej linii (licznik V = ta linia), już po zapisaniu jej stanu.
 *
 * Interpreter zna tylko rozkazy użyte w handlerach Contry; nieznany rozkaz kończy
 * handler i zwiększa md_hint_unknown (z kodem rozkazu w md_hint_unknown_op).
 */
#include "md.h"
#include <string.h>

uint32_t md_hint_unknown = 0;
uint16_t md_hint_unknown_op = 0;
uint32_t md_hint_calls = 0, md_hint_steps = 0, md_hint_hvreads = 0;

static inline uint32_t sx16(uint32_t w) { return (uint32_t)(int32_t)(int16_t)(uint16_t)w; }

/* Wykonaj handler od adresu pc (przestrzeń 68k MD). Zwraca liczbę rozkazów. */
static int hint_exec(uint32_t pc)
{
    uint32_t d[8] = {0}, a[8] = {0};
    int c = 0, z = 0, n = 0;
    for (int steps = 0; steps < 200; steps++) {
        uint16_t op = (uint16_t)md_read16(pc);
        uint32_t p = pc + 2;
        if (op == 0x4E73) return steps;                                 /* rte */
        if (op == 0x4E71) { pc = p; continue; }                          /* nop */
        if (op == 0x0C39) {                                              /* cmpi.b #imm,abs.l */
            uint8_t imm = (uint8_t)md_read16(p); uint32_t ea = md_read32(p + 2);
            uint8_t v = (uint8_t)md_read8(ea);
            if ((ea & 0xFFFFFFF0UL) == 0x00C00000UL || (ea & 0xFFFFFFF0UL) == 0xFFC00000UL) md_hint_hvreads++;
            c = v < imm; z = v == imm; n = ((uint8_t)(v - imm)) >> 7;
            pc = p + 6; continue;
        }
        if ((op & 0xF000) == 0x6000) {                                   /* Bcc */
            int cond = (op >> 8) & 15;
            uint32_t disp = op & 0xFF, np;
            if (disp == 0) { disp = sx16(md_read16(p)); np = p + 2; } else { disp = (uint32_t)(int32_t)(int8_t)disp; np = p; }
            int take;
            switch (cond) {
            case 0: take = 1; break;            /* bra */
            case 2: take = !c && !z; break;     /* bhi */
            case 3: take = c || z; break;       /* bls */
            case 4: take = !c; break;           /* bcc */
            case 5: take = c; break;            /* bcs */
            case 6: take = !z; break;           /* bne */
            case 7: take = z; break;            /* beq */
            case 11: take = n; break;           /* bmi */
            case 10: take = !n; break;          /* bpl */
            default: md_hint_unknown++; md_hint_unknown_op = op; return steps;
            }
            pc = take ? p + disp : np; continue;
        }
        switch (op) {
        case 0x33FC: md_write16(md_read32(p + 2), md_read16(p)); pc = p + 6; continue;        /* move.w #,abs.l */
        case 0x23FC: md_write32(md_read32(p + 4), md_read32(p)); pc = p + 8; continue;        /* move.l #,abs.l */
        case 0x33F8: md_write16(md_read32(p + 2), md_read16(sx16(md_read16(p)))); pc = p + 6; continue;  /* move.w abs.w,abs.l */
        case 0x13F8: md_write8(md_read32(p + 2), md_read8(sx16(md_read16(p)))); pc = p + 6; continue;    /* move.b abs.w,abs.l */
        case 0x3038: d[0] = (d[0] & 0xFFFF0000u) | md_read16(sx16(md_read16(p))); pc = p + 2; continue; /* move.w abs.w,d0 */
        case 0x45F9: a[2] = md_read32(p); pc = p + 4; continue;                               /* lea abs.l,a2 */
        case 0x357C: md_write16(a[2] + sx16(md_read16(p + 2)), md_read16(p)); pc = p + 4; continue;     /* move.w #,d16(a2) */
        case 0x257C: md_write32(a[2] + sx16(md_read16(p + 4)), md_read32(p)); pc = p + 6; continue;     /* move.l #,d16(a2) */
        case 0x3480: md_write16(a[2], d[0] & 0xFFFF); pc = p; continue;                       /* move.w d0,(a2) */
        case 0x48E7: case 0x4CDF: pc = p + 2; continue;                                      /* movem – rejestry lokalne */
        default: break;
        }
        if ((op & 0xF1FF) == 0x5079) {                                   /* addq.w #q,abs.l */
            uint32_t q = (op >> 9) & 7; if (!q) q = 8;
            uint32_t ea = md_read32(p);
            md_write16(ea, (md_read16(ea) + q) & 0xFFFF);
            pc = p + 4; continue;
        }
        md_hint_unknown++; md_hint_unknown_op = op;
        return steps;
    }
    return 200;
}

void md_hint_frame(md_line_state_t *ls, int vis)
{
    int saved_mode = md.line_mode, saved_line = md.line;
    int (*saved_cyc)(void) = md.line_cycle;
    md.line_mode = 1; md.line_cycle = 0;
    int cnt = md.vdp.regs[10];
    int pend = 0;
    uint32_t vec = md_read32(0x70);
    for (int ln = 0; ln < vis && ln < MD_LS_MAX; ln++) {
        md.line = ln;
        if (ls) md_line_capture(&ls[ln], ln);
        if (pend) { pend = 0; md_hint_calls++; md_hint_steps += (uint32_t)hint_exec(vec); }
        if (cnt == 0) { cnt = md.vdp.regs[10]; if (md.vdp.regs[0] & 0x10) pend = 1; }
        else cnt--;
    }
    md.line_mode = saved_mode; md.line = saved_line; md.line_cycle = saved_cyc;
}
