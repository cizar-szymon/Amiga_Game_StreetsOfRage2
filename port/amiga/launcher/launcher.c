/* Streets of Rage 2 – okno startowe (GadTools), na wzór Ranger X / Urban Strike.
 *
 * Okno na Workbenchu: dźwięk (Paula / AHI) i sterowanie dla dwóch graczy (SoR2 3.3, 2.12.2026):
 * każdy gracz ma urządzenie (klawiatura, joystick, pad CD32; gracz 2 także „brak”), a obok
 * każdej akcji gry (kierunki, cios, skok, cios specjalny, Start, pauza) pole z klawiszem /
 * przyciskiem, zmieniane przyciskiem „Zmien”. Lampki przy polach świecą, gdy gracz naciska.
 * Klawiatura należy do jednego gracza. Porty: gracz 1 port joysticka; gracz 2 port myszy, gdy
 * gracz 1 też ma joystick / pad, inaczej port joysticka.
 * „Graj” zapisuje ustawienia (PROGDIR:SoR2.prefs), uruchamia PROGDIR:SoR2Native z opcjami
 * i kończy pracę. Język według systemu (locale.library): polski bez znaków diakrytycznych
 * (czcionki Workbencha mają Latin-1, jak w WARP HUB), inaczej angielski.
 */
#include <exec/types.h>
#include <exec/memory.h>
#include <intuition/intuition.h>
#include <intuition/gadgetclass.h>
#include <libraries/gadtools.h>
#include <libraries/locale.h>
#include <graphics/text.h>
#include <dos/dos.h>
#include <dos/dostags.h>
#include <dos/var.h>
#include <proto/exec.h>
#include <proto/intuition.h>
#include <proto/gadtools.h>
#include <proto/graphics.h>
#include <proto/dos.h>
#include <proto/locale.h>
#include <libraries/lowlevel.h>
#include <proto/lowlevel.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase       *GfxBase = NULL;
struct Library       *GadToolsBase = NULL;
struct LocaleBase    *LocaleBase = NULL;
struct Library       *LowLevelBase = NULL;

#include "../version.h"
/* $VER programu z ikoną = wersja wydania (WARP HUB czyta ją z głównego programu) */
static const char vers[] __attribute__((used)) = "$VER: SoR2 " US_VERSION " (" US_DATE ")";

/* ------------------------------------------------------------------ teksty */
enum { T_TITLE, T_SOUND, T_OUTPUT, T_CONTROL, T_DEVICE, T_PLAYER1, T_PLAYER2, T_CHANGE,
       T_PLAY, T_SAVE, T_QUIT, T_DEFAULT, T_PRESS, T_PRESSPAD, T_NOGAME, T_NOROM,
       T_NOTE1, T_NOTE2, T_PORTJOY, T_PORTMOUSE, T_COUNT };
static const char *txt_pl[T_COUNT] = {
    "Streets of Rage 2 " US_VERSION " - ustawienia", "Dzwiek", "Wyjscie:", "Sterowanie", "Urzadzenie",
    "Gracz 1", "Gracz 2", "Zmien", "Graj", "Zapisz", "Wyjdz", "Domyslne",
    "Nacisnij klawisz...", "Nacisnij przycisk...",
    "Nie mozna uruchomic gry (SoR2Native).",
    "Brak ROM-u gry.\nWloz zrzut kartridza Streets of Rage 2 (USA)\njako rom/sor2.md (2 MB) - patrz doc/Install.txt.",
    "Joystick: przycisk 1 cios, 2 skok, oba naraz cios specjalny.",
    "Poza walka przycisk 1 = Start. Esc konczy gre.",
    "port joysticka", "port myszy" };
static const char *txt_en[T_COUNT] = {
    "Streets of Rage 2 " US_VERSION " - settings", "Sound", "Output:", "Controls", "Device",
    "Player 1", "Player 2", "Change", "Play", "Save", "Quit", "Default",
    "Press a key...", "Press a button...",
    "Cannot start the game (SoR2Native).",
    "The game ROM is missing.\nPut your dump of the Streets of Rage 2 (USA) cartridge\nas rom/sor2.md (2 MB) - see doc/Install.txt.",
    "Joystick: button 1 punch, 2 jump, both together special attack.",
    "Outside a fight button 1 = Start. Esc quits the game.",
    "joystick port", "mouse port" };
static const char **T = txt_en;

#define NA 9                                       /* akcje: 0-3 kierunki, 4 cios, 5 skok, 6 specjalny, 7 Start, 8 pauza */
static const char *act_pl[NA] = { "Gora", "Dol", "Lewo", "Prawo", "Cios", "Skok", "Cios specjalny", "Start", "Pauza" };
static const char *act_en[NA] = { "Up", "Down", "Left", "Right", "Punch", "Jump", "Special attack", "Start", "Pause" };
static const char **ACT = act_en;

enum { D_OFF = 0, D_KEYB, D_JOY, D_CD32 };
static const char *dev_opt[4] = { "OFF", "KEYBOARD", "JOY", "CD32" };
static STRPTR dev1_pl[] = { "Klawiatura", "Joystick", "Pad CD32", NULL };          /* gracz 1: bez „brak” */
static STRPTR dev1_en[] = { "Keyboard", "Joystick", "CD32 pad", NULL };
static STRPTR dev2_pl[] = { "Brak", "Klawiatura", "Joystick", "Pad CD32", NULL };
static STRPTR dev2_en[] = { "None", "Keyboard", "Joystick", "CD32 pad", NULL };
static STRPTR out_lbl[] = { "Paula", "AHI", NULL };
/* przyciski pada CD32 (indeksy w PADBTN): 0 czerwony, 1 niebieski, 2 zielony, 3 żółty, 4 Play, 5 L, 6 R */
static const char *padname_pl[7] = { "Czerwony", "Niebieski", "Zielony", "Zolty", "Play", "L", "R" };
static const char *padname_en[7] = { "Red", "Blue", "Green", "Yellow", "Play", "L", "R" };
static const ULONG padbit[7] = { JPF_BUTTON_RED, JPF_BUTTON_BLUE, JPF_BUTTON_GREEN, JPF_BUTTON_YELLOW,
                                 JPF_BUTTON_PLAY, JPF_BUTTON_REVERSE, JPF_BUTTON_FORWARD };
/* strzałki, Z cios, X skok, A specjalny, Return Start, P pauza (standard klawiszy portów) */
static const UBYTE def_keys[NA] = { 0x4C, 0x4D, 0x4F, 0x4E, 0x31, 0x32, 0x20, 0x44, 0x19 };
static const UBYTE def_pad[5] = { 0, 1, 2, 4, 3 };   /* cios czerwony, skok niebieski, specjalny zielony, Start Play, pauza żółty */
static const UBYTE def_start[2] = { 0x01, 0x02 };   /* Start gracza z joystickiem: 1, 2 */

/* ---------------------------------------------------------------- ustawienia */
static struct {
    int ahi;
    int dev[2];                                    /* D_* */
    UBYTE keys[NA];                                /* klawiatura (gracz z klawiaturą) */
    UBYTE start[2];                                /* klawisz Start gracza z joystickiem */
    UBYTE pad[2][5];                               /* pad CD32: cios, skok, specjalny, Start, pauza */
} P;

#define PREFS_FILE "PROGDIR:SoR2.prefs"

static void prefs_default(void)
{
    P.ahi = 0; P.dev[0] = D_KEYB; P.dev[1] = D_OFF;
    memcpy(P.keys, def_keys, NA);
    memcpy(P.start, def_start, 2);
    memcpy(P.pad[0], def_pad, 5); memcpy(P.pad[1], def_pad, 5);
}
static int dev_from(const char *v)
{
    for (int i = 0; i < 4; i++) {
        size_t n = strlen(dev_opt[i]);
        if (!strncmp(v, dev_opt[i], n) && v[n] < ' ') return i;
    }
    return D_JOY;                                  /* JOY1 / JOY2A / JOY2B ze starszych wersji */
}
static void parse_pad(const char *v, UBYTE *pad)
{
    for (int a = 0; a < 5; a++) {
        int b = atoi(v); if (b >= 0 && b < 7) pad[a] = (UBYTE)b;
        v = strchr(v, ','); if (!v) break; v++;
    }
}
static void prefs_load(void)
{
    FILE *f = fopen(PREFS_FILE, "r");
    char line[160];
    int layout = 0;
    prefs_default();
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char *v = strchr(line, '=');
        if (!v) continue;
        *v++ = 0;
        if (!strcmp(line, "LAYOUT")) layout = atoi(v);
        else if (!strcmp(line, "SOUND")) P.ahi = !strncmp(v, "AHI", 3);
        else if (!strcmp(line, "CONTROL")) { P.dev[0] = dev_from(v); if (P.dev[0] == D_OFF) P.dev[0] = D_KEYB; }
        else if (!strcmp(line, "CONTROL2")) P.dev[1] = dev_from(v);
        else if (!strcmp(line, "KEYS") && layout >= 3) {
            char *s = v;
            for (int a = 0; a < NA; a++) {
                P.keys[a] = (UBYTE)strtoul(s, NULL, 16);
                s = strchr(s, ','); if (!s) break; s++;
            }
        }
        else if (!strcmp(line, "STARTKEY1")) P.start[0] = (UBYTE)strtoul(v, NULL, 16);
        else if (!strcmp(line, "STARTKEY2")) P.start[1] = (UBYTE)strtoul(v, NULL, 16);
        else if (!strcmp(line, "PADBTN") && layout >= 3) parse_pad(v, P.pad[0]);
        else if (!strcmp(line, "PADBTN2")) parse_pad(v, P.pad[1]);
    }
    fclose(f);
    if (P.dev[0] == D_KEYB && P.dev[1] == D_KEYB) P.dev[1] = D_JOY;
}
static void prefs_save(void)
{
    FILE *f = fopen(PREFS_FILE, "w");
    if (!f) return;
    fprintf(f, "LAYOUT=3\nSOUND=%s\nCONTROL=%s\nCONTROL2=%s\n", P.ahi ? "AHI" : "PAULA",
            dev_opt[P.dev[0]], dev_opt[P.dev[1]]);
    fprintf(f, "KEYS=%02X,%02X,%02X,%02X,%02X,%02X,%02X,%02X,%02X\n", P.keys[0], P.keys[1], P.keys[2],
            P.keys[3], P.keys[4], P.keys[5], P.keys[6], P.keys[7], P.keys[8]);
    fprintf(f, "STARTKEY1=%02X\nSTARTKEY2=%02X\n", P.start[0], P.start[1]);
    for (int p = 0; p < 2; p++)
        fprintf(f, "PADBTN%s=%d,%d,%d,%d,%d\n", p ? "2" : "", P.pad[p][0], P.pad[p][1], P.pad[p][2],
                P.pad[p][3], P.pad[p][4]);
    fclose(f);
}
/* port lowlevel gracza: 1 = port joysticka, 0 = port myszy */
static int port_of(int p) { return p == 0 ? 1 : (P.dev[0] == D_KEYB ? 1 : 0); }

/* ------------------------------------------------------- nazwy klawiszy */
static const struct { UBYTE code; const char *name; } keynames[] = {
    {0x00,"`"},{0x01,"1"},{0x02,"2"},{0x03,"3"},{0x04,"4"},{0x05,"5"},{0x06,"6"},{0x07,"7"},{0x08,"8"},
    {0x09,"9"},{0x0A,"0"},{0x0B,"-"},{0x0C,"="},{0x0D,"\\"},{0x0F,"Num 0"},
    {0x10,"Q"},{0x11,"W"},{0x12,"E"},{0x13,"R"},{0x14,"T"},{0x15,"Y"},{0x16,"U"},{0x17,"I"},{0x18,"O"},
    {0x19,"P"},{0x1A,"["},{0x1B,"]"},{0x1D,"Num 1"},{0x1E,"Num 2"},{0x1F,"Num 3"},
    {0x20,"A"},{0x21,"S"},{0x22,"D"},{0x23,"F"},{0x24,"G"},{0x25,"H"},{0x26,"J"},{0x27,"K"},{0x28,"L"},
    {0x29,";"},{0x2A,"'"},{0x2D,"Num 4"},{0x2E,"Num 5"},{0x2F,"Num 6"},
    {0x31,"Z"},{0x32,"X"},{0x33,"C"},{0x34,"V"},{0x35,"B"},{0x36,"N"},{0x37,"M"},{0x38,","},{0x39,"."},
    {0x3A,"/"},{0x3C,"Num ."},{0x3D,"Num 7"},{0x3E,"Num 8"},{0x3F,"Num 9"},
    {0x40,"Space"},{0x41,"Backspace"},{0x42,"Tab"},{0x43,"Num Enter"},{0x44,"Return"},{0x46,"Del"},
    {0x4A,"Num -"},{0x4C,"Cursor Up"},{0x4D,"Cursor Down"},{0x4E,"Cursor Right"},{0x4F,"Cursor Left"},
    {0x50,"F1"},{0x51,"F2"},{0x52,"F3"},{0x53,"F4"},{0x54,"F5"},{0x55,"F6"},{0x56,"F7"},{0x57,"F8"},
    {0x58,"F9"},{0x5A,"Num ("},{0x5B,"Num )"},{0x5C,"Num /"},{0x5D,"Num *"},{0x5E,"Num +"},
    {0x60,"Left Shift"},{0x61,"Right Shift"},{0x62,"Caps Lock"},{0x63,"Ctrl"},
    {0x64,"Left Alt"},{0x65,"Right Alt"},{0x66,"Left Amiga"},{0x67,"Right Amiga"},
};
static const char *keyname(UBYTE c, char *buf)
{
    c &= 0x7F;
    for (unsigned i = 0; i < sizeof keynames / sizeof keynames[0]; i++)
        if (keynames[i].code == c) return keynames[i].name;
    sprintf(buf, "$%02X", c);
    return buf;
}
static int key_reserved(UBYTE c) { c &= 0x7F; return c == 0x45 || c == 0x59 || c == 0x5F; }   /* Esc, F10, Help */

/* ------------------------------------------------------------------ okno */
enum { G_OUT = 1, G_DEV0 = 2, G_DEV1 = 3, G_PLAY = 10, G_SAVE, G_QUIT, G_DEFAULT, G_CHG = 100 };
static struct Screen *scr;
static APTR vi;
static struct Gadget *glist, *g_dev[2], *g_fld[2][NA], *g_chg[2][NA];
static struct Window *win;
static int wait_p = -1, wait_a = -1, wait_pad = 0;   /* pole czekające na klawisz / przycisk */
static ULONG pad_prev = 0, joy_prev[2];
static char fbuf[2][NA][24];
static WORD row_y[NA], col_x[2], sec_y[3], sec_h[3], win_w, fh;
#define FW 128
#define CW 64
static UBYTE lamp_key[2][NA], lamp_joy[2][NA], lamp_shown[2][NA];

static int fld_change(int p, int a)              /* czy pole można zmienić */
{
    int d = P.dev[p];
    if (d == D_KEYB) return 1;
    if (d == D_JOY) return a >= 7;
    if (d == D_CD32) return a >= 4;
    return 0;
}
static const char *fld_text(int p, int a)
{
    char *b = fbuf[p][a];
    int d = P.dev[p], pl = (T == txt_pl);
    if (wait_p == p && wait_a == a) return T[wait_pad ? T_PRESSPAD : T_PRESS];
    switch (d) {
    case D_KEYB: return keyname(P.keys[a], b);
    case D_JOY:
        if (a < 4) return "Joystick";
        if (a == 4) return pl ? "Przycisk 1" : "Button 1";
        if (a == 5) return pl ? "Przycisk 2" : "Button 2";
        if (a == 6) return pl ? "Przyciski 1+2" : "Buttons 1+2";
        return keyname(a == 7 ? P.start[p] : P.keys[8], b);
    case D_CD32:
        if (a < 4) return pl ? "Pad CD32" : "CD32 pad";
        return (pl ? padname_pl : padname_en)[P.pad[p][a - 4]];
    }
    return "-";
}
static void show_fields(void)
{
    for (int p = 0; p < 2; p++)
        for (int a = 0; a < NA; a++) {
            GT_SetGadgetAttrs(g_fld[p][a], win, NULL, GTTX_Text, (ULONG)fld_text(p, a), TAG_DONE);
            GT_SetGadgetAttrs(g_chg[p][a], win, NULL, GA_Disabled, !fld_change(p, a), TAG_DONE);
        }
}
static void draw_lamps(int force)
{
    struct RastPort *rp = win->RPort;
    for (int p = 0; p < 2; p++)
        for (int a = 0; a < NA; a++) {
            UBYTE st = (lamp_key[p][a] || lamp_joy[p][a]) ? 2 : 0;
            if (!force && st == lamp_shown[p][a]) continue;
            lamp_shown[p][a] = st;
            int x = col_x[p] + FW + 6 + CW + 8, y = row_y[a] + (fh - 3) / 2;   /* na prawo od „Zmien” */
            SetAPen(rp, st); RectFill(rp, x, y, x + 7, y + 6);
            SetAPen(rp, 1);
            Move(rp, x, y); Draw(rp, x + 7, y); Draw(rp, x + 7, y + 6); Draw(rp, x, y + 6); Draw(rp, x, y);
        }
}
static void ports_setup(void)
{
    int need = P.dev[0] >= D_JOY || P.dev[1] >= D_JOY;
    if (need && !LowLevelBase) LowLevelBase = OpenLibrary("lowlevel.library", 40);
    if (!LowLevelBase) return;
    for (int p = 0; p < 2; p++)
        if (P.dev[p] >= D_JOY)
            SetJoyPortAttrs(port_of(p), SJA_Type, P.dev[p] == D_CD32 ? SJA_TYPE_GAMECTLR : SJA_TYPE_JOYSTK, TAG_DONE);
}
/* joysticki / pady w oknie: lampki tak jak w walce */
static void poll_joy(void)
{
    memset(lamp_joy, 0, sizeof lamp_joy);
    if (!LowLevelBase) return;
    for (int p = 0; p < 2; p++) {
        if (P.dev[p] < D_JOY) continue;
        ULONG st = ReadJoyPort(port_of(p));
        joy_prev[p] = st;
        UBYTE *l = lamp_joy[p];
        l[0] = (st & JPF_JOY_UP) != 0;   l[1] = (st & JPF_JOY_DOWN) != 0;
        l[2] = (st & JPF_JOY_LEFT) != 0; l[3] = (st & JPF_JOY_RIGHT) != 0;
        int red = (st & JPF_BUTTON_RED) != 0, blue = (st & JPF_BUTTON_BLUE) != 0;
        if (P.dev[p] == D_JOY) { if (red && blue) l[6] = 1; else { l[4] = (UBYTE)red; l[5] = (UBYTE)blue; } }
        else for (int k = 0; k < 5; k++) if (st & padbit[P.pad[p][k]]) l[4 + k] = 1;
    }
}
static void draw_frames(void)
{
    struct RastPort *rp = win->RPort;
    char t[96];
    for (int i = 0; i < 2; i++)
        DrawBevelBox(rp, 8, sec_y[i], win_w - 16, sec_h[i], GT_VisualInfo, (ULONG)vi, GTBB_Recessed, TRUE, TAG_DONE);
    SetAPen(rp, 1);
    Move(rp, 16, sec_y[0] - 3); Text(rp, T[T_SOUND], strlen(T[T_SOUND]));
    Move(rp, 16, sec_y[1] - 3); Text(rp, T[T_CONTROL], strlen(T[T_CONTROL]));
    Move(rp, 20, sec_y[0] + 6 + rp->TxBaseline); Text(rp, T[T_OUTPUT], strlen(T[T_OUTPUT]));
    /* nagłówki kolumn z portem */
    for (int p = 0; p < 2; p++) {
        SetAPen(rp, 0); RectFill(rp, col_x[p], sec_y[1] + 4, col_x[p] + 200, sec_y[1] + 5 + fh);
        SetAPen(rp, 1);
        if (P.dev[p] >= D_JOY) snprintf(t, sizeof t, "%s (%s)", T[T_PLAYER1 + p], T[port_of(p) ? T_PORTJOY : T_PORTMOUSE]);
        else snprintf(t, sizeof t, "%s", T[T_PLAYER1 + p]);
        Move(rp, col_x[p], sec_y[1] + 5 + rp->TxBaseline); Text(rp, t, strlen(t));
    }
    Move(rp, 16, sec_y[2] + rp->TxBaseline); Text(rp, T[T_NOTE1], strlen(T[T_NOTE1]));
    Move(rp, 16, sec_y[2] + fh + 2 + rp->TxBaseline); Text(rp, T[T_NOTE2], strlen(T[T_NOTE2]));
}

static int open_window(void)
{
    struct NewGadget ng;
    struct Gadget *g;
    scr = LockPubScreen(NULL);
    if (!scr) return 0;
    vi = GetVisualInfo(scr, TAG_DONE);
    struct TextAttr *ta = scr->Font;
    fh = ta->ta_YSize;
    WORD row_h = fh + 6;
    int top = scr->WBorTop + fh + 1;
    const int fw = FW, cw = CW;                    /* pole, przycisk „Zmień” */
    /* kolumna nazw akcji tak szeroka jak najdłuższa nazwa w czcionce ekranu */
    int lw = TextLength(&scr->RastPort, (STRPTR)T[T_DEVICE], strlen(T[T_DEVICE]));
    for (int a = 0; a < NA; a++) {
        int w = TextLength(&scr->RastPort, (STRPTR)ACT[a], strlen(ACT[a]));
        if (w > lw) lw = w;
    }
    col_x[0] = 16 + lw + 8;
    col_x[1] = col_x[0] + fw + 6 + cw + 28;
    win_w = col_x[1] + fw + 6 + cw + 28;

    g = CreateContext(&glist);
    memset(&ng, 0, sizeof ng);
    ng.ng_TextAttr = ta; ng.ng_VisualInfo = vi;

    int y = top + fh + 10;
    sec_y[0] = y - 4;
    ng.ng_LeftEdge = 110; ng.ng_TopEdge = y + 2; ng.ng_Width = 17; ng.ng_Height = fh + 1;
    ng.ng_GadgetID = G_OUT; ng.ng_Flags = PLACETEXT_RIGHT;
    g = CreateGadget(MX_KIND, g, &ng, GTMX_Labels, (ULONG)out_lbl, GTMX_Active, P.ahi, GTMX_Spacing, 4, TAG_DONE);
    y += 2 * (fh + 5) + 6;
    sec_h[0] = y - sec_y[0];

    y += fh + 10;
    sec_y[1] = y - 4;
    y += fh + 6;                                   /* nagłówki kolumn (draw_frames) */
    for (int p = 0; p < 2; p++) {
        ng.ng_LeftEdge = col_x[p]; ng.ng_TopEdge = y; ng.ng_Width = fw + 6 + cw; ng.ng_Height = fh + 6;
        ng.ng_GadgetText = (UBYTE *)(p == 0 ? T[T_DEVICE] : NULL); ng.ng_GadgetID = G_DEV0 + p;
        ng.ng_Flags = PLACETEXT_LEFT;
        STRPTR *lab = p == 0 ? (T == txt_pl ? dev1_pl : dev1_en) : (T == txt_pl ? dev2_pl : dev2_en);
        g = g_dev[p] = CreateGadget(CYCLE_KIND, g, &ng, GTCY_Labels, (ULONG)lab,
                                    GTCY_Active, p == 0 ? P.dev[0] - 1 : P.dev[1], TAG_DONE);
    }
    y += row_h + 8;
    for (int a = 0; a < NA; a++) {
        row_y[a] = y;
        for (int p = 0; p < 2; p++) {
            ng.ng_LeftEdge = col_x[p]; ng.ng_TopEdge = y; ng.ng_Width = fw; ng.ng_Height = fh + 4;
            ng.ng_GadgetText = (UBYTE *)(p == 0 ? ACT[a] : NULL); ng.ng_GadgetID = 0;
            ng.ng_Flags = PLACETEXT_LEFT;
            g = g_fld[p][a] = CreateGadget(TEXT_KIND, g, &ng, GTTX_Text, (ULONG)"", GTTX_Border, TRUE, TAG_DONE);
            ng.ng_LeftEdge = col_x[p] + fw + 6; ng.ng_Width = cw; ng.ng_GadgetText = (UBYTE *)T[T_CHANGE];
            ng.ng_GadgetID = G_CHG + p * 20 + a; ng.ng_Flags = PLACETEXT_IN;
            g = g_chg[p][a] = CreateGadget(BUTTON_KIND, g, &ng, TAG_DONE);
        }
        y += row_h;
    }
    y += 4;
    ng.ng_LeftEdge = col_x[1] + fw + 6; ng.ng_TopEdge = y; ng.ng_Width = cw; ng.ng_Height = fh + 4;
    ng.ng_GadgetText = (UBYTE *)T[T_DEFAULT]; ng.ng_GadgetID = G_DEFAULT; ng.ng_Flags = PLACETEXT_IN;
    g = CreateGadget(BUTTON_KIND, g, &ng, TAG_DONE);
    y += row_h + 4;
    sec_h[1] = y - sec_y[1];

    y += 6;
    sec_y[2] = y;
    y += 2 * (fh + 2) + 8;
    int bwid = (win_w - 16 - 2 * 12) / 3;
    const int ids[3] = { G_PLAY, G_SAVE, G_QUIT };
    const int tx[3] = { T_PLAY, T_SAVE, T_QUIT };
    for (int i = 0; i < 3; i++) {
        ng.ng_LeftEdge = 8 + i * (bwid + 12); ng.ng_TopEdge = y; ng.ng_Width = bwid; ng.ng_Height = fh + 8;
        ng.ng_GadgetText = (UBYTE *)T[tx[i]]; ng.ng_GadgetID = ids[i]; ng.ng_Flags = PLACETEXT_IN;
        g = CreateGadget(BUTTON_KIND, g, &ng, TAG_DONE);
    }
    y += fh + 8 + 8 + scr->WBorBottom;
    if (!g) return 0;

    win = OpenWindowTags(NULL, WA_Title, (ULONG)T[T_TITLE], WA_Gadgets, (ULONG)glist,
                         WA_Left, (scr->Width - win_w) / 2, WA_Top, (scr->Height - y) / 3,
                         WA_Width, win_w, WA_Height, y,
                         WA_DragBar, TRUE, WA_DepthGadget, TRUE, WA_CloseGadget, TRUE, WA_Activate, TRUE,
                         WA_PubScreen, (ULONG)scr,
                         WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_GADGETUP | IDCMP_GADGETDOWN | IDCMP_RAWKEY |
                                   IDCMP_REFRESHWINDOW | IDCMP_INTUITICKS |
                                   MXIDCMP | CYCLEIDCMP | BUTTONIDCMP,
                         TAG_DONE);
    if (!win) return 0;
    GT_RefreshWindow(win, NULL);
    draw_frames();
    show_fields();
    memset(lamp_key, 0, sizeof lamp_key);
    ports_setup();
    draw_lamps(1);
    return 1;
}

static void close_window(void)
{
    if (win) { CloseWindow(win); win = NULL; }
    if (glist) { FreeGadgets(glist); glist = NULL; }
    if (vi) { FreeVisualInfo(vi); vi = NULL; }
    if (scr) { UnlockPubScreen(NULL, scr); scr = NULL; }
}

static void wait_cancel(void)
{
    if (wait_p < 0) return;
    int p = wait_p, a = wait_a;
    wait_p = wait_a = -1; wait_pad = 0;
    GT_SetGadgetAttrs(g_fld[p][a], win, NULL, GTTX_Text, (ULONG)fld_text(p, a), TAG_DONE);
}
static void key_assign(int p, int a, UBYTE code)
{
    if (P.dev[p] == D_JOY && a == 7) P.start[p] = code;
    else P.keys[a] = code;                        /* klawiatura i pauza (wspólny klawisz) */
}
/* klawisz naciśnięty w oknie: lampki graczy, których dotyczy */
static void key_lamps(UBYTE k, int down)
{
    for (int p = 0; p < 2; p++)
        for (int a = 0; a < NA; a++) {
            int hit = 0;
            if (P.dev[p] == D_KEYB) hit = P.keys[a] == k;
            else if (P.dev[p] >= D_JOY) hit = (a == 7 && P.dev[p] == D_JOY && P.start[p] == k) || (a == 8 && P.dev[p] == D_JOY && P.keys[8] == k);
            if (hit) lamp_key[p][a] = (UBYTE)down;
        }
}
static void dev_changed(int p, int d)
{
    P.dev[p] = d;
    if (P.dev[0] == D_KEYB && P.dev[1] == D_KEYB) {   /* jedna klawiatura: drugi gracz na joystick */
        int o = 1 - p;
        P.dev[o] = D_JOY;
        GT_SetGadgetAttrs(g_dev[o], win, NULL, GTCY_Active, o == 0 ? P.dev[0] - 1 : P.dev[1], TAG_DONE);
    }
    wait_cancel();
    ports_setup();
    memset(lamp_key, 0, sizeof lamp_key);
    show_fields(); draw_frames(); draw_lamps(1);
}

static int run_game(void)
{
    char cmd[900], dir[256] = "";
    /* Pełna ścieżka katalogu gry: „PROGDIR:” w poleceniu dla SystemTags rozwiązuje nowa powłoka,
       nie ten program – wtedy system prosił o „volume PROGDIR” (Amiga 2, 30.11.2026). */
    BPTR pd = GetProgramDir();
    if (!pd || !NameFromLock(pd, (STRPTR)dir, sizeof dir - 2)) strcpy(dir, "PROGDIR:");
    int dl = strlen(dir);
    if (dl && dir[dl - 1] != ':' && dir[dl - 1] != '/') { dir[dl++] = '/'; dir[dl] = 0; }
    static const char *const romname[3] = { "rom/sor2.md", "rom/Streets of Rage 2 (USA).md", "sor2.md" };
    char rom[300] = "";
    for (int i = 0; i < 3 && !rom[0]; i++) {
        char p[300];
        snprintf(p, sizeof p, "%s%s", dir, romname[i]);
        BPTR l = Lock((STRPTR)p, ACCESS_READ);
        if (!l) continue;
        struct FileInfoBlock *fib = AllocDosObject(DOS_FIB, NULL);
        if (fib && Examine(l, fib) && fib->fib_DirEntryType < 0 && fib->fib_Size == 2097152) strcpy(rom, p);
        if (fib) FreeDosObject(DOS_FIB, fib);
        UnLock(l);
    }
    if (!rom[0]) return 2;
    snprintf(cmd, sizeof cmd,
             "\"%sSoR2Native\" \"%s\" bootstart 20000000 2000000000 NODEAD "
             "TRACE=none CLUT \"SOUND=%ssounds\" SNDOUT=%s CONTROL=%s CONTROL2=%s "
             "KEYS=%02X,%02X,%02X,%02X,%02X,%02X,%02X,%02X,%02X STARTKEY1=%02X STARTKEY2=%02X "
             "JOYPORT=%d JOYPORT2=%d PADBTN=%d,%d,%d,%d,%d PADBTN2=%d,%d,%d,%d,%d",
             dir, rom, dir, P.ahi ? "AHI" : "PAULA", P.dev[0] == D_KEYB ? "KEYBOARD" : dev_opt[P.dev[0]],
             dev_opt[P.dev[1]],
             P.keys[0], P.keys[1], P.keys[2], P.keys[3], P.keys[4], P.keys[5], P.keys[6], P.keys[7], P.keys[8],
             P.start[0], P.start[1], port_of(0), port_of(1),
             P.pad[0][0], P.pad[0][1], P.pad[0][2], P.pad[0][3], P.pad[0][4],
             P.pad[1][0], P.pad[1][1], P.pad[1][2], P.pad[1][3], P.pad[1][4]);
    /* Start asynchroniczny (użytkownik 1.12.2026): okno startowe zamyka się zaraz po starcie gry.
       Przy SYS_Asynch oba uchwyty zamyka system po końcu gry, więc muszą być osobne. */
    BPTR in = Open("NIL:", MODE_OLDFILE), out = Open("NIL:", MODE_NEWFILE);
    if (!in || !out) { if (in) Close(in); if (out) Close(out); return 0; }
    LONG rc = SystemTags(cmd, SYS_Input, (ULONG)in, SYS_Output, (ULONG)out,
                         SYS_Asynch, TRUE, NP_StackSize, 65536, TAG_DONE);
    if (rc == -1) { Close(in); Close(out); return 0; }
    return 1;
}

int main(void)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    GadToolsBase = OpenLibrary("gadtools.library", 39);
    LocaleBase = (struct LocaleBase *)OpenLibrary("locale.library", 38);
    if (!IntuitionBase || !GfxBase || !GadToolsBase) goto out;
    if (LocaleBase) {
        struct Locale *loc = OpenLocale(NULL);
        if (loc) {
            const char *n = (const char *)loc->loc_LanguageName;
            if (n && (n[0] == 'p' || n[0] == 'P') && (n[1] == 'o' || n[1] == 'O')) { T = txt_pl; ACT = act_pl; }
            CloseLocale(loc);
        }
    }
    prefs_load();
    if (!open_window()) goto out;
    int done = 0;
    /* przełącznik testowy: ENV:SoR2AutoPlay = od razu „Graj” (bez zapisu ustawień);
       po teście koniecznie UnSetEnv SoR2AutoPlay */
    { char ap[8]; if (GetVar((STRPTR)"SoR2AutoPlay", (STRPTR)ap, sizeof ap, GVF_GLOBAL_ONLY) > 0 && run_game() == 1) done = 1; }
    while (!done) {
        /* Ctrl-C (AmiAgent stop, Break) zamyka okno jak gadżet zamknięcia */
        ULONG got = Wait((1UL << win->UserPort->mp_SigBit) | SIGBREAKF_CTRL_C);
        if (got & SIGBREAKF_CTRL_C) break;
        struct IntuiMessage *m;
        while ((m = GT_GetIMsg(win->UserPort))) {
            ULONG cls = m->Class; UWORD code = m->Code;
            struct Gadget *gad = (struct Gadget *)m->IAddress;
            GT_ReplyIMsg(m);
            if (cls == IDCMP_REFRESHWINDOW) {
                GT_BeginRefresh(win); draw_frames(); draw_lamps(1); GT_EndRefresh(win, TRUE);
            } else if (cls == IDCMP_CLOSEWINDOW) done = 1;
            else if (cls == IDCMP_RAWKEY && wait_p >= 0 && !wait_pad && !(code & 0x80)) {
                int p = wait_p, a = wait_a;
                UBYTE k = (UBYTE)(code & 0x7F);
                wait_p = wait_a = -1;
                if (!key_reserved(k)) key_assign(p, a, k);   /* Esc = anuluj */
                show_fields();
            } else if (cls == IDCMP_RAWKEY && wait_p >= 0 && wait_pad && !(code & 0x80) && (code & 0x7F) == 0x45) {
                wait_cancel();
            } else if (cls == IDCMP_RAWKEY && wait_p < 0) {
                key_lamps((UBYTE)(code & 0x7F), !(code & 0x80));
                draw_lamps(0);
            } else if (cls == IDCMP_INTUITICKS && wait_p < 0) {
                poll_joy(); draw_lamps(0);
            } else if (cls == IDCMP_INTUITICKS && wait_pad && LowLevelBase) {
                ULONG st = ReadJoyPort(port_of(wait_p));   /* przycisk pada: nowo wciśnięty */
                ULONG rise = st & ~pad_prev; pad_prev = st;
                for (int b = 0; b < 7; b++) if (rise & padbit[b]) {
                    P.pad[wait_p][wait_a - 4] = (UBYTE)b;
                    wait_p = wait_a = -1; wait_pad = 0;
                    show_fields();
                    break;
                }
            } else if (cls == IDCMP_GADGETUP || cls == IDCMP_GADGETDOWN) {
                int id = gad->GadgetID;
                if (id == G_OUT) P.ahi = code;
                else if (id == G_DEV0) dev_changed(0, code + 1);
                else if (id == G_DEV1) dev_changed(1, code);
                else if (id >= G_CHG && id < G_CHG + 40) {
                    int p = (id - G_CHG) / 20, a = (id - G_CHG) % 20;
                    wait_cancel();
                    wait_p = p; wait_a = a; wait_pad = 0;
                    if (P.dev[p] == D_CD32 && a >= 4 && LowLevelBase) {   /* pad CD32: czekaj na przycisk */
                        pad_prev = ReadJoyPort(port_of(p));
                        wait_pad = 1;
                    }
                    GT_SetGadgetAttrs(g_fld[p][a], win, NULL, GTTX_Text, (ULONG)fld_text(p, a), TAG_DONE);
                }
                else if (id == G_DEFAULT) {
                    int d0 = P.dev[0], d1 = P.dev[1], ahi = P.ahi;
                    prefs_default();
                    P.dev[0] = d0; P.dev[1] = d1; P.ahi = ahi;   /* urządzenia i dźwięk zostają */
                    wait_p = wait_a = -1; wait_pad = 0;
                    show_fields();
                }
                else if (id == G_SAVE) prefs_save();
                else if (id == G_PLAY) {
                    /* gra startuje asynchronicznie, okno startowe się zamyka (użytkownik 1.12.2026) */
                    prefs_save();
                    wait_p = wait_a = -1; wait_pad = 0;
                    int ok = run_game();
                    if (ok != 1) {                        /* 0 nie ruszyła, 2 brak ROM-u */
                        struct EasyStruct es = { sizeof(struct EasyStruct), 0, (UBYTE *)"Streets of Rage 2",
                                                 (UBYTE *)T[ok == 2 ? T_NOROM : T_NOGAME], (UBYTE *)"OK" };
                        EasyRequestArgs(win, &es, NULL, NULL);
                        ActivateWindow(win);
                        break;
                    }
                    done = 1;
                    break;
                }
                else if (id == G_QUIT) done = 1;
            }
        }
    }
out:
    close_window();
    if (LowLevelBase) {                            /* porty z powrotem do systemu */
        for (int p = 0; p < 2; p++)
            if (P.dev[p] >= D_JOY) SetJoyPortAttrs(port_of(p), SJA_Reinitialize, TRUE, TAG_DONE);
        CloseLibrary(LowLevelBase);
    }
    if (LocaleBase) CloseLibrary((struct Library *)LocaleBase);
    if (GadToolsBase) CloseLibrary(GadToolsBase);
    if (GfxBase) CloseLibrary((struct Library *)GfxBase);
    if (IntuitionBase) CloseLibrary((struct Library *)IntuitionBase);
    return 0;
}
