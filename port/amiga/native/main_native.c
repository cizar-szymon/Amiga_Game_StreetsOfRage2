/* Urban Strike – sposób C natywny (68060 bez Musashi).
 *
 * Pierwsza iteracja (29.11.2026): skeleton + weryfikacja podstaw.
 * Kolejne iteracje dodają MMU, bus error handler, HAL i uruchomienie gry.
 *
 * Model (ze szczegółowym opisem w docs/KROK5B_HAL_DESIGN.md):
 *   - Fast RAM 2 MB dla ROM-u gry + 64 KB dla game RAM
 *   - MMU remap virtualne $0-$1FFFFF → rom_base, $FF0000-$FFFFFF → game_ram_base
 *   - Bus error handler dla dostępów do $A00000+ (Z80) i $C00000+ (VDP) → HAL
 *   - Coop VBlank przez timer.device SoftInt
 *
 * Status obecny: tylko alokacje i checki środowiska. Gra nie uruchamia się
 * jeszcze (brak MMU, brak bus error, brak HAL).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdarg.h>
#include "../../../game/sor2_game.h"
#include "report.h"
#include "font57.h"
#include <setjmp.h>

#include <exec/exec.h>
#include <exec/memory.h>
#include <exec/interrupts.h>
#include <hardware/intbits.h>
#include <devices/timer.h>
#include <proto/timer.h>
#include <dos/dostags.h>
#include <intuition/intuition.h>
#include <graphics/gfxbase.h>
#include <graphics/displayinfo.h>
#include <cybergraphx/cybergraphics.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <proto/intuition.h>
#include <proto/graphics.h>
#include <libraries/lowlevel.h>
#include <proto/lowlevel.h>
#include <proto/keymap.h>
#include <proto/expansion.h>
#include <libraries/locale.h>
#include <proto/locale.h>
#include <devices/inputevent.h>
struct Library *KeymapBase = NULL;
#include <proto/cybergraphics.h>
#include <proto/Picasso96.h>
#include <libraries/Picasso96.h>
#include "../../../md/md.h"
#include "snd_paula.h"

/* Rozgrywka trwa (Ranger X): gra ostatnio czekała na klatkę z miejsca rozgrywki albo pauzy
   (adres powrotu, game/sor2_game.h) w ciągu ostatnich 30 tyknięć. Od tego zależą: joystick
   poza grą = Start, AUTOSTART, Esc (w grze RESET, poza grą wyjście). */
static uint8_t *gram_base_rc(void);
static int sor2_in_game_wait(void);
static int rc_in_game(void) { return sor2_in_game_wait(); }

static void nlog(const char *fmt, ...);
static const char *g_snd_dir = NULL;   /* SOUND=katalog z index.txt i *.snd; brak = cisza */
static int g_snd_on = 0;
static volatile int g_snd_out = 0;     /* 0 brak, 1 Paula, 2 AHI */

struct IntuitionBase *IntuitionBase = NULL;
struct GfxBase       *GfxBase = NULL;
struct Library       *CyberGfxBase = NULL;
#include <mmu/mmubase.h>
#include <mmu/context.h>
#include <proto/mmu.h>

#define ROM_SIZE   0x200000u    /* 2 MB */
#define GRAM_SIZE  0x10000u     /* 64 KB game RAM */
#define CHK_ADDR   0x1FF0D4u    /* ROM checksum skip patch */

/* Zmienne stanu natywnego. rom_base / gram_base to adresy WYRÓWNANE do strony MMU
   (potrzebne dla SetProperties z MAPP_REMAPPED). rom_raw / gram_raw to adresy
   z AllocMem używane przez FreeMem. */
static uint8_t  *rom_base = NULL;
static uint8_t  *rom_raw  = NULL;
static ULONG     rom_raw_size = 0;
static uint8_t  *gram_base = NULL;
static uint8_t *gram_base_rc(void) { return gram_base; }   /* rc_in_game (zdefiniowane wyżej) */
static uint8_t  *gram_raw  = NULL;
static ULONG     gram_raw_size = 0;
static ULONG     g_pagesize = 0;
struct Library *MMUBase = NULL;   /* publiczna – używana w mmu_setup.c, bus_err.c */

/* --- bootstart exit (używane przez bus_err.c) --- */
static jmp_buf g_bootstart_jmp;
extern volatile ULONG g_us_fault_limit;
extern volatile ULONG g_us_fault_counter;
extern volatile ULONG g_us_exit_trampoline;
extern volatile ULONG g_us_exit_fired;
extern volatile ULONG g_us_instr_fault_addr;
void us_bootstart_exit_c(void);

/* --- trap handler (priv_trap.c / bus_err_asm.s) --- */
extern void  us_trap_entry(void);
extern void  us_call_on_stack(void (*fn)(void), void *stack_top);
extern APTR  g_us_old_trapcode;
extern volatile ULONG g_md_usp;
extern volatile UWORD g_md_sr_hi;
extern volatile ULONG g_priv_count[8];
extern volatile ULONG g_priv_last_pc, g_priv_last_op;
extern volatile ULONG g_us_priv_exit_pc, g_us_priv_exit_reason;
extern volatile ULONG g_us_phys_p0, g_us_phys_rom, g_us_phys_gram;
extern volatile ULONG g_us_trap_armed, g_priv_last_vec;
extern volatile ULONG g_vb_pending, g_vb_handler_addr, g_vb_delivered_trap;
/* szybki bus error (bus_fast.c / bus_err_asm.s) */
extern void  us_fast_bus_entry(void);
extern ULONG us_set_vec2_super(void);
ULONG g_us_old_vec2 = 0, g_us_new_vec2 = 0;
static int g_fast_on = 1;                 /* opcja NOFAST = 0 */
extern volatile ULONG g_fast_handled, g_fast_fallback, g_fast_mismatch, g_fast_last_op, g_fast_last_pc;
extern volatile ULONG g_fast_fb_pc[], g_fast_fb_op[], g_fast_fb_count;
extern volatile UWORD g_priv_last_frame[8];
extern void *g_us_page0_shadow;
extern void *g_us_z80ram;
extern int   g_us_md_hal;

/* --- proces-logger: ślad faultów i trapów na dysk, przeżywa crash gry --- */
extern volatile ULONG g_us_trace_flush_pc;
extern int g_us_trace_each;
struct fault_log_entry { ULONG fault_addr, return_pc, data; UWORD flags_lo, count; };
extern struct fault_log_entry fault_log[];
extern volatile ULONG fault_log_count;
extern volatile ULONG g_priv_ring_pc[], g_priv_ring_op[], g_priv_ring_usp[], g_priv_ring_count;

static const char *g_trace_path = NULL;
/* Notatka tekstowa do pliku śladu (Open/Seek/Write/Close – przeżywa crash). */
static void trace_note(const char *s)
{
    if (!g_trace_path || strcmp(g_trace_path, "none") == 0) return;
    BPTR fh = Open((CONST_STRPTR)g_trace_path, MODE_READWRITE);
    if (!fh) return;
    Seek(fh, 0, OFFSET_END);
    Write(fh, (APTR)s, (LONG)strlen(s));
    Close(fh);
}
static ULONG g_wd_exit_sp = 0;
static ULONG g_wd_exit_stack[12];
static volatile int g_in_flush = 0;      /* 1 = trwa zrzut śladu (DOS) w tasku gry */
static volatile int g_wd_pending = 0;    /* timer odpalił w czasie zrzutu – wyjdź po nim */
static volatile int g_wd_armed;          /* definicja niżej (sekcja timer) */
#define LOGGER_FAULT_MAX 8192
static volatile int g_logger_quit = 0, g_logger_done = 0;

/* Formatowanie bez libc – proces potomny bez startupu libnix. */
static char *put_hex(char *p, ULONG v, int digits)
{
    static const char hx[] = "0123456789ABCDEF";
    for (int i = digits - 1; i >= 0; i--) p[i] = hx[v & 15], v >>= 4;
    return p + digits;
}
static char *put_dec(char *p, ULONG v, int width)
{
    char tmp[12]; int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = n; i < width; i++) *p++ = ' ';
    while (n) *p++ = tmp[--n];
    return p;
}
static char *put_str(char *p, const char *s) { while (*s) *p++ = *s++; return p; }

#define LOGGER_MAX_BYTES (2UL << 20)
static ULONG g_tr_done_f = 0, g_tr_done_p = 0, g_tr_total = 0;

/* Jedna partia: Open/Seek(END)/Write/Close – WinUAE spuszcza dane na dysk
   hosta dopiero przy Close, a ślad ma przeżyć crash emulowanej Amigi.
   Wołane z procesu-loggera albo (TRACEFAULT) z user-mode rutyny w tasku gry. */
static int trace_flush_batch(void)
{
    char buf[96];
    int wrote = 0;
    BPTR fh = 0;
    if ((g_tr_done_f < fault_log_count && g_tr_done_f < LOGGER_FAULT_MAX) ||
        (g_tr_done_p < g_priv_ring_count && g_tr_done_p < 1024)) {
        fh = Open((CONST_STRPTR)g_trace_path, MODE_READWRITE);
        if (fh) Seek(fh, 0, OFFSET_END);
    }
    while (fh && g_tr_done_f < fault_log_count && g_tr_done_f < LOGGER_FAULT_MAX && g_tr_total < LOGGER_MAX_BYTES) {
        struct fault_log_entry *e = &fault_log[g_tr_done_f];
        char *p = buf;
        p = put_str(p, "F "); p = put_dec(p, g_tr_done_f, 5); *p++ = ' ';
        p = put_hex(p, e->fault_addr, 8); p = put_str(p, " PC="); p = put_hex(p, e->return_pc, 8);
        *p++ = ' '; p = put_hex(p, e->data, 8); *p++ = ' ';
        *p++ = (e->flags_lo & 1) ? 'W' : 'R';
        if (e->flags_lo & 2) p = put_str(p, " FETCH");
        *p++ = '\n';
        g_tr_total += (ULONG)(p - buf);
        Write(fh, buf, (LONG)(p - buf)); g_tr_done_f++; wrote = 1;
    }
    while (fh && g_tr_done_p < g_priv_ring_count && g_tr_done_p < 1024 && g_tr_total < LOGGER_MAX_BYTES) {
        char *p = buf;
        p = put_str(p, "P "); p = put_dec(p, g_tr_done_p, 5); p = put_str(p, " vec=");
        p = put_dec(p, g_priv_ring_op[g_tr_done_p] >> 16, 1); p = put_str(p, " PC=");
        p = put_hex(p, g_priv_ring_pc[g_tr_done_p], 8); p = put_str(p, " op=");
        p = put_hex(p, g_priv_ring_op[g_tr_done_p] & 0xFFFF, 4);
        p = put_str(p, " usp="); p = put_hex(p, g_priv_ring_usp[g_tr_done_p], 8); *p++ = '\n';
        g_tr_total += (ULONG)(p - buf);
        Write(fh, buf, (LONG)(p - buf)); g_tr_done_p++; wrote = 1;
    }
    if (fh) Close(fh);
    return wrote;
}

static void logger_entry(void)
{
    ULONG ticks = 0;
    for (;;) {
        int wrote = trace_flush_batch();
        if (g_logger_quit && !wrote) break;
        if (++ticks > 3000) break;        /* 60 s bez quit = główny task padł */
        Delay(1);
    }
    g_logger_done = 1;
}

/* TRACEFAULT: biblioteka woła to w user mode (EXDF_CALL) po każdym faulcie.
   Zrzut partii na dysk poza kontekstem MMU, powrót → retry dostępu.
   Stos gry musi być w Fast RAM (po Leave gameRAM znika spod stosu). */
extern struct MMUContext *g_us_ctx;
void us_trace_flush_user(void)
{
    ULONG sp;
    __asm__ volatile ("move.l %%sp,%0" : "=r"(sp));
    if ((sp & 0xFFFF0000UL) == 0x00FF0000UL || sp >= 0xFFFF0000UL) return;
    g_in_flush = 1;
    LeaveMMUContext(FindTask(NULL));
    trace_flush_batch();
    EnterMMUContext(g_us_ctx, FindTask(NULL));
    g_in_flush = 0;
    if (g_wd_pending) {               /* timer odpalił w czasie zrzutu */
        g_wd_pending = 0;
        g_wd_armed = 0;
        g_us_exit_fired = 1;
        longjmp(g_bootstart_jmp, 2);
    }
}

static int logger_start(const char *path)
{
    g_trace_path = path; g_logger_quit = 0; g_logger_done = 0;
    g_tr_done_f = g_tr_done_p = g_tr_total = 0;
    { BPTR fh = Open((CONST_STRPTR)path, MODE_NEWFILE); if (!fh) return 1; Close(fh); }
    if (g_us_trace_each) {
        extern void us_trace_flush_asm(void);
        g_us_trace_flush_pc = (ULONG)&us_trace_flush_asm;
        return 0;                          /* bez procesu – zrzut po każdym faulcie */
    }
    struct Process *p = CreateNewProcTags(NP_Entry, (ULONG)logger_entry,
                                          NP_Name, (ULONG)"sor2-logger",
                                          NP_StackSize, 16000, NP_Priority, 1,
                                          TAG_DONE);
    return p ? 0 : 1;
}

static void logger_stop(void)
{
    if (g_us_trace_each) { g_us_trace_flush_pc = 0; trace_flush_batch(); g_logger_done = 1; return; }
    g_logger_quit = 1;
    for (int i = 0; i < 250 && !g_logger_done; i++) Delay(1);
}

/* --- proces bezczynności: ile CPU zostaje (kalibracja vs w grze) --- */
static volatile ULONG g_idle_count = 0;
static volatile int   g_idle_quit = 0, g_idle_done = 0;
static ULONG          g_idle_cal = 0;   /* obrotów na 1 s bez gry */
/* Czas rzeczywisty (E-Clock tykacza) i wolne CPU w oknach po 5 s. Wcześniej
   dzielono przez limit czasu z wiersza poleceń, więc po wcześniejszym wyjściu
   (Esc) wynik był zaniżony do 0% (Amiga 2, 30.11.2026). */
static volatile ULONG g_run_ec = 0, g_cal_ec = 0;
static ULONG          g_tick_gap_max = 0, g_tick_gap_late = 0;   /* E-Clock, liczba odstępów > 50 ms */
#define IDLE_WIN_MAX 720
typedef struct { UBYTE ms10[4]; UBYTE empty[2]; UBYTE frames; UBYTE logic; } rwin_t;   /* B, A, sprite'y+high, blit; logika % tyknięć */
static rwin_t         g_rwin[IDLE_WIN_MAX];
extern uint32_t md_stat_cells[2], md_stat_empty[2], md_stat_unaligned[2], md_stat_frames;
static UBYTE          g_idle_win[IDLE_WIN_MAX];
static int            g_idle_win_n = 0;
static ULONG          g_idle_win_last = 0;
static void idle_entry(void)
{
    while (!g_idle_quit) {
        g_idle_count++;
    }
    g_idle_done = 1;
}

/* --- timer watchdog + VBlank: Exec task exception --- */
extern void us_wd_except_asm(void);
extern void us_vblank_call(ULONG handler, ULONG sr_word);
static struct MsgPort     *g_wd_port = NULL;
static struct timerequest *g_wd_req  = NULL;   /* watchdog: jednorazowy */
static int                 g_wd_open = 0;
static APTR                g_wd_old_except = NULL;
static volatile int        g_wd_armed = 0;   /* 1 = jesteśmy w kodzie MD, wolno longjmp (deklaracja wyżej) */
static int                 g_vb_enabled = 1;  /* opcja NOVBLANK = 0 */
static ULONG               g_vb_handler = 0;  /* wektor $78 z ROM-u ($7D30) */
static volatile ULONG      g_vb_delivered = 0, g_vb_skipped_ipl = 0, g_vb_skipped_flush = 0;
static ULONG               g_vb_period_us = 20000;
static BYTE                g_vb_sig = -1;     /* sygnał taska gry = wyjątek VBlank */
static ULONG               g_vb_mask = 0;
static BYTE                g_wake_sig = -1;   /* sygnał „wake" dla HAL wait (bez wyjątku) */
static ULONG               g_wake_mask = 0;
static int                 g_halwait_on = 1;  /* opcja NOHALWAIT = 0 (spinlock gry) */
static volatile ULONG      g_halwait_calls = 0, g_halwait_sleeps = 0;

/* Próbkowanie PC gry z tykacza: Exec Switch() zapisuje na stosie taska
   d0-d7/a0-a6 (60 B), potem SR.w i PC.l (ramka wyjątku skopiowana z SSP).
   Histogram adresów → gdzie gra spędza czas (spinlock VBlank). */
#define PCH_N 48
static ULONG g_pch_addr[PCH_N], g_pch_cnt[PCH_N];
static int   g_pch_used = 0;
static ULONG g_pch_raw[24];        /* surowy zrzut stosu z pierwszej próbki (diagnostyka układu) */
static int   g_pch_raw_done = 0;
static volatile ULONG g_pch_total = 0, g_pch_game = 0, g_pch_super = 0, g_pch_other = 0;
/* Z serwera VERTB (supervisor, przerwanie): skan stosu supervisora w górę
   w poszukiwaniu ramki przerwanego kodu [SR z S=0][PC w ROM gry]. */
/* Oddawanie procesora z obsług w trybie nadzorcy (bus_err_asm.s,
   _us_rte_maybe_yield): co g_yield_n-te wyjście przez Forbid()+Permit(). */
volatile LONG g_yield_cnt = 32;
LONG          g_yield_n = 32;              /* opcja NOYIELD → 0, YIELD=n */
volatile ULONG g_yield_done = 0;
static ULONG g_stall_key[48], g_stall_cnt[48], g_stall_samples = 0;
static int   g_stall_used = 0;
static volatile ULONG g_last_game_pc = 0;
void us_pc_sample_c(UBYTE *sp)
{
    g_pch_total++;
    if (!g_us_trap_armed) return;
    if (!g_pch_raw_done && g_pch_total > 100) { for (int i = 0; i < 24; i++) g_pch_raw[i] = ((ULONG *)sp)[i]; g_pch_raw_done = 1; }
    /* Ramka 060 dla autowektora poziomu 3: [SR][PC.l][$006C] – wymagamy słowa
       formatu, inaczej para [0000][dana] ze stosu daje fałszywe PC. */
    ULONG pc = 0; UWORD srf = 0;
    for (int o = 0; o <= 120; o += 2) {
        UWORD sr  = *(UWORD *)(sp + o);
        UWORD fmt = *(UWORD *)(sp + o + 6);
        if (fmt != 0x006C) continue;
        ULONG cand = *(ULONG *)(sp + o + 2);
        if (cand & 1) continue;
        pc = cand; srf = sr; break;
    }
    if (!pc) return;
    {   /* Przestój systemu (tykacz stoi ≥ 3 VBlanki chipsetu = 60 ms): gdzie jest
           CPU? Koszyki 32 B z trybem (S = supervisor). Przerwy Pauli powstają
           tylko w takich chwilach (30.11.2026). */
        static ULONG last_tick = 0, same = 0;
        if (snd_now_tick == last_tick) same++; else same = 0;
        last_tick = snd_now_tick;
        if (same >= 3 && snd_now_tick > 0) {
            ULONG key = (pc & ~0x1FUL) | ((srf & 0x2000) ? 1 : 0);
            int i;
            for (i = 0; i < g_stall_used; i++) if (g_stall_key[i] == key) { g_stall_cnt[i]++; break; }
            if (i == g_stall_used && g_stall_used < 48) { g_stall_key[i] = key; g_stall_cnt[i] = 1; g_stall_used++; }
            g_stall_samples++;
        }
    }
    if (srf & 0x2000) { g_pch_super++; return; }   /* przerwany supervisor: handlery, OS */
    if (pc >= 0x200000UL) { g_pch_other++; return; } /* user poza ROM: tykacz, HAL, OS */
    g_pch_game++;
    g_last_game_pc = pc;
    pc &= ~0x1FUL;                           /* koszyki 32 B */
    for (int i = 0; i < g_pch_used; i++) if (g_pch_addr[i] == pc) { g_pch_cnt[i]++; return; }
    if (g_pch_used < PCH_N) { g_pch_addr[g_pch_used] = pc; g_pch_cnt[g_pch_used] = 1; g_pch_used++; }
}
extern void us_vertb_server(void);
static struct Interrupt g_vertb_is;
static int g_vertb_added = 0;

/* Zastępuje spinlock gry ($7D26: cmp.l ($FF2EF8).l,d0 ; bge.b): śpi do
   tyknięcia, dopóki licznik klatek < cel. Wołane z user mode w kontekście
   gry (Exec Wait() – kod exec.library leży na początku Kickstartu, poza
   naszym remapem $FF0000). Wyjątek VBlank budzi task i zwiększa licznik. */
/* Pętla gry: `bclr #0,$FF0420 ; loop: btst.b #0,($FF0420).l ; beq.b loop` –
   czeka, aż procedura VBlank ustawi bit „nowa klatka". Łatane wszędzie
   (10 B → jsr + 2×nop). 78% czasu gry w rozgrywce siedziało w tej pętli. */
static volatile ULONG g_halflag_calls = 0;
static int   g_frameskip = 1;                 /* FRAMESKIP=AUTO (domyślnie), FRAMESKIP=0 wyłącza */
static ULONG g_vb_at_wait_exit = 0;          /* g_vb_delivered przy wyjściu z czekania na klatkę */
static ULONG g_frames_skipped = 0;
static void game_render_snapshot(void);
static int  g_snap_on;
static ULONG g_snap_vb = 0;
/* Ostatnie miejsce w kodzie gry, które czekało na klatkę (adres powrotu
   jsr z łatki), i kiedy: rozpoznanie ekranu, np. menu główne ($206A → $2070). */
static volatile ULONG g_wait_ret = 0, g_wait_tick = 0;
static volatile ULONG g_tick_count;          /* definicja niżej */
/* RESET gry (Esc w misji, użytkownik 30.11.2026): jak przycisk RESET konsoli –
   nowy stan HAL-u, stos gry od nowa i skok pod $200. Wykonywany tu, w łatce
   czekania na klatkę (zwykły kod zadania gry w jego kontekście MMU), a nie
   longjmp-em z wyjątku zadania: tamto zawieszało Amigę (30.11.2026). Tykacz
   potem sam przewija logo i intro do menu głównego (g_restart_skip). */
static volatile int g_restart_req = 0;       /* RESET gry przy najbliższym czekaniu na klatkę */
static volatile ULONG g_mission_tick;
static volatile int g_paused;
static ULONG g_restart_count, g_restart_skip;
static void *g_game_stack_top = NULL;
extern void us_game_jump(void (*pc)(void), void *sp);
static void game_reset(void)
{
    g_restart_req = 0;
    Forbid();                                 /* tykacz nie rysuje w trakcie zerowania */
    int ntsc = md.ntsc;
    md_init(rom_base, ROM_SIZE);
    md.ram = gram_base; md.ntsc = ntsc;
    Permit();
    g_md_usp = 0; g_md_sr_hi = 0x27; g_vb_pending = 0;
    g_mission_tick = 0;
    g_paused = 0; snd_paused = 0;
    g_restart_count++;
    g_restart_skip = 0;
    us_game_jump((void (*)(void))SOR2_RESET_PC, g_game_stack_top);
}

/* --- Contra: pętla główna i VBlank (1.12.2026) ---------------------------------
 * Pętla główna gry ($3E6) tylko czeka na $FFA1B8 ≠ 0; cała gra jest w handlerze
 * VBlank ($3FA), który po części VDP obniża maskę ($46E) i wykonuje logikę.
 * Łatka $3E6 → ct_hal_idle: zadanie gry śpi, a gdy przyjdzie VBlank, HAL sam woła
 * handler gry w ZWYKŁYM kontekście zadania (nie w wyjątku Exec – logika trwa kilka ms).
 * Wyjątek taska dostarcza VBlank tylko wtedy, gdy gra nie czeka w tej pętli
 * (start, spóźnienie logiki) – jak przerwanie zagnieżdżone na Mega Drive. */
static volatile int  g_in_idle = 0;          /* zadanie gry śpi w ct_hal_idle_c */
static volatile int  g_vb_due = 0;           /* VBlanki do dostarczenia z pętli czekania (licznik, najwyżej 4) */
static volatile int  g_main_seen = 0;        /* gra doszła do pętli głównej (odkładanie VBlanków) */
static volatile ULONG g_vb_defer_since = 0;  /* tyknięcie pierwszego odłożonego VBlanku */
static ULONG g_vb_deferred = 0, g_vb_defer_fallback = 0, g_vb_dropped = 0;
static ULONG         g_idle_vb = 0;          /* VBlanki dostarczone z pętli czekania */
static void vb_deliver_now(void);
void us_hal_waitflag_c(ULONG ret) { (void)ret; }   /* zaślepka RoboCopa (bus_err_asm.s), w Contrze nieużywana */
static md_line_state_t g_ls_raw[MD_LS_MAX + 1];
static md_line_state_t *g_ls = g_ls_raw;     /* wyrównane do 16 w main (struktura 240 B = 15 linii L1) */
static int   g_ls_vis = 224;
static volatile int g_render_req = 0;       /* stan linii z $468 czeka na render */
static volatile int g_fallback_req = 0;     /* tykacz: długo bez migawki – render bieżącego stanu */
static ULONG g_snap_fallback;               /* definicja niżej (statystyka) */
static ULONG g_snap_tick = 0;               /* tyknięcie przy $468 */
static ULONG g_hint_unknown_logged = 0;
static ULONG g_t_hint = 0, g_t_hint_n = 0;   /* E-Clock: symulacja HBlanku + migawka linii */

/* Render bieżącego stanu VDP (bez HBlanku – Ranger X ma HBlank = RTE): stan każdej linii
   (przewinięcie co 8 linii / co linię z tablicy w VRAM) i render linia po linii. */
static void sor2_render_now(void)
{
    g_ls_vis = (md.vdp.regs[1] & 0x08) ? 240 : 224;
    for (int y = 0; y < g_ls_vis; y++) md_line_capture(&g_ls[y], y);
    int old = g_in_idle;
    g_in_idle = 1;                     /* VBlank w trakcie renderu tylko liczony (g_vb_due) */
    game_render_snapshot();
    g_in_idle = old;
}

/* SoR2: czekanie na klatkę – pętla `tst.b $FC10 / bne` ($1A4E w $1A18, $1A6C w $1A5E,
   game/sor2_game.h). Zadanie gry śpi; VBlank z tykacza (g_vb_due) HAL dostarcza tu, w zwykłym
   kontekście zadania (handler $49A: pady, DMA, kasuje bity $FC10, sterownik dźwięku), aż
   $FC10 = 0 (zwykle 1 VBlank). Po VBlanku stan VDP jest obrazem klatki – render tutaj
   (FRAMESKIP=AUTO: przy spóźnieniu, gdy czekają już kolejne VBlanki, bez renderu,
   najwyżej 3 pod rząd). */
static ULONG g_sor2_waits = 0, g_sor2_wait_vb = 0;
static volatile ULONG g_sor2_aux_ret = 0, g_sor2_aux_n = 0;
static volatile ULONG g_sor2_stage = 0;      /* etap zadania gry (puls): 1 czeka, 2 VBlank, 3 render, 0 gra */
static ULONG g_sor2_wret[32], g_sor2_wret_n[32];
static int sor2_in_game_wait(void)
{
    ULONG r = g_wait_ret;
    if (g_tick_count - g_wait_tick > 30) return 0;
    return r == SOR2_RET_GAME || r == SOR2_RET_PAUSE;
}
void sor2_hal_wait_c(ULONG ret)
{
    static int skipped = 0;
    g_halflag_calls++; g_sor2_waits++;
    g_main_seen = 1;
    g_wait_ret = ret; g_wait_tick = g_tick_count;
    {   /* miejsca czekania (adres powrotu) do logu */
        int i;
        for (i = 0; i < 32 && g_sor2_wret_n[i]; i++) if (g_sor2_wret[i] == ret) { g_sor2_wret_n[i]++; break; }
        if (i < 32 && !g_sor2_wret_n[i]) { g_sor2_wret[i] = ret; g_sor2_wret_n[i] = 1; }
    }
    g_sor2_stage = 1;
    while (gram_base[SOR2_FLAG_FC10]) {
        if (g_restart_req && g_game_stack_top) game_reset();
        if (g_vb_due) {
            g_vb_due--; g_idle_vb++; g_sor2_wait_vb++;
            g_sor2_stage = 2;
            vb_deliver_now();
            g_sor2_stage = 1;
            continue;
        }
        if (g_fallback_req) { g_fallback_req = 0; g_sor2_stage = 4; sor2_render_now(); g_sor2_stage = 1; g_snap_fallback++; continue; }
        if (!g_wake_mask) break;
        g_in_idle = 1;
        if (!g_vb_due) { g_halwait_sleeps++; Wait(g_wake_mask); }
        g_in_idle = 0;
    }
    g_sor2_stage = 0;
    if (!g_snap_on) return;
    if (g_frameskip && g_vb_due && skipped < 3) { skipped++; g_frames_skipped++; return; }
    skipped = 0;
    g_sor2_stage = 3;
    sor2_render_now();
    g_sor2_stage = 0;
}

/* Pętla w locie ($6E70): `btst.b #0,($FF12FA).l ; beq.b -8`. Niełatana
   zjadała w locie cały wolny czas (PC ~$6E60: 83% próbek kodu gry). */
static ULONG g_halflag2_calls = 0;
static volatile ULONG g_mission_tick = 0;    /* ostatnie tyknięcie w pętli lotu */
void us_hal_waitflag2_c(void)
{
    g_halflag2_calls++;
    if (g_restart_req && g_game_stack_top) game_reset();
    g_mission_tick = g_tick_count;              /* pętla lotu = trwa misja (napis broni) */
    while (!(*(volatile UBYTE *)0x00FF12FAUL & 1)) {
        if (!g_wake_mask) break;
        g_halwait_sleeps++;
        Wait(g_wake_mask);
        if (g_restart_req && g_game_stack_top) game_reset();
    }
}

void us_hal_wait_c(ULONG target)
{
    g_halwait_calls++;
    while ((LONG)*(volatile LONG *)0x00FF2EF8UL < (LONG)target) {
        if (!g_wake_mask) break;
        g_halwait_sleeps++;
        Wait(g_wake_mask);
    }
}
static struct Task        *g_game_task = NULL;
static volatile int        g_tick_quit = 0, g_tick_done = 0;
static volatile ULONG      g_tick_count = 0;
static volatile int        g_user_quit = 0;      /* okno zamknięte / Esc */
static int                 g_window_on = 1;      /* opcja NOWINDOW = 0 */
static volatile ULONG      g_frames_drawn = 0;
struct Device *TimerBase = NULL;              /* dla ReadEClock w tykaczu */
static volatile ULONG      g_t_render = 0, g_t_conv = 0, g_t_blit = 0, g_t_n = 0;   /* tiki E-Clock */
static ULONG               g_probe_t[10], g_t_stage[6], g_t_sub[3], g_t_sub_n;   /* memset, plan B, plan A, S-low, B/A-high, S-high */
static void render_probe(int stage)
{
    struct EClockVal ev;
    if (!TimerBase) return;
    ReadEClock(&ev);
    g_probe_t[stage] = ev.ev_lo;
}
#define PEN_BLACK 67
#define PEN_WHITE 68
static int                 g_clut = 0;        /* opcja CLUT: ekran P96 8-bit zamiast okna ARGB */
static ULONG               g_disp_hz10 = 0;   /* zmierzone odświeżanie ekranu RTG × 10 */
static ULONG               g_mode_id = 0;
static char                g_mode_name[40];
/* Synchronizacja z odświeżaniem ekranu RTG (30.11.2026). HDMI Warpa bywa 60 Hz,
   a gra PAL 50 Hz: co piąta klatka pokazana 2× („bujanie” tła, zgłoszenie
   użytkownika). Dwa bufory ekranu (AllocScreenBuffer) i ChangeScreenBuffer:
   odpowiedź dbi_DispMessage przychodzi przy odświeżeniu – z niej pomiar Hz
   i takt gry. SYSTEM=AUTO (domyślnie): 50 Hz → PAL, 60 Hz → NTSC (decyzja
   użytkownika), PAL/NTSC wymusza; program uruchamiający poda wybór. */
static int                 g_system = 0;           /* 0 AUTO, 1 PAL, 2 NTSC */
static int                 g_vsync = 0;            /* 1 = takt z odświeżania ekranu */
static int                 g_novsync = 0;          /* opcja NOVSYNC */
static volatile int        g_disp_ready = 0;       /* pomiar ekranu zakończony */
static struct ScreenBuffer *g_sb[3];                   /* potrójne buforowanie */
static struct RastPort     g_sb_rp[3];
static int                 g_sb_disp = 0, g_sb_prev = -1, g_sb_ready = -1;
static struct MsgPort     *g_sb_port = NULL;           /* dbi_DispMessage (tylko odbierane) */
static struct MsgPort     *g_sb_sport = NULL;          /* dbi_SafeMessage (takt) */
static struct RastPort    *g_out_rp = NULL;        /* cel WriteChunkyPixels w trybie vsync */
static ULONG               g_vs_flips = 0, g_vs_fail = 0, g_vs_timeouts = 0;
/* Diagnostyka bujania: przesunięcie planu B i odstęp w tyknięciach między
   kolejnymi migawkami (ostatnie SCROLL_RING). */
#define SCROLL_RING 400
static BYTE  g_sr_dx[SCROLL_RING], g_sr_dy[SCROLL_RING];
static UBYTE g_sr_dt[SCROLL_RING];
static ULONG g_sr_n = 0;
struct Library            *P96Base = NULL;   /* nagłówek proto/Picasso96.h deklaruje extern */
static struct Screen      *g_screen = NULL;
static ULONG               g_pal_prev[64];
static ULONG               g_loadrgb[4 + 66 * 3 + 2 + 2 + 69 * 3 + 8];   /* + kopia 128..196 (bit 7 = plan wysoki), pióro pasów */
#define SCR_W 320
#define SCR_H 224
/* Tryb RTG bywa wyższy niż 224 linie (Amiga 1: „csgfx:320x240 8bit”): ekran ma wtedy wysokość trybu, obraz gry
   na środku, pasy u góry i u dołu piórem 255 (czarne). Bez tego linie pod obrazem pokazywały pamięć spoza
   bitmapy. Wspólna poprawka portów MD (BattleTech c8d245e, 3.12.2026). */
#define PEN_BORDER 255
static int g_scr_h = SCR_H, g_scr_y0 = 0;
static uint8_t g_border_raw[SCR_W * 16 + 16];
static uint8_t *g_border = NULL;              /* SCR_W × 16, wyrównane do 16, pióro PEN_BORDER */
static uint8_t g_indexed_own[SCR_W * SCR_H];   /* render w tykaczu (zapas: VBlank z trapu) */
static ULONG   g_rgb[SCR_W * SCR_H];
static ULONG   g_pal_own[64];
static uint8_t *g_indexed = g_indexed_own;
static ULONG   *g_pal = g_pal_own;

/* Migawka klatki zaraz po handlerze VBlank gry (30.11.2026). Wcześniej tykacz
   rysował w chwili tyknięcia, a przy 0% wolnego CPU w locie gra była wtedy
   w połowie aktualizacji VRAM / przewinięcia – tło „bujało się” (zgłoszenie
   użytkownika). Na Mega Drive obraz klatki to stan VDP po przerwaniu VBlank,
   więc rysujemy w zadaniu gry tuż po handlerze, do jednego z dwóch buforów;
   tykacz (wyższy priorytet, gra go nie przerywa) wysyła ostatni gotowy. */
/* Wyrównane do 16 B (MOVE16); loader hunków daje tylko 8, więc ręcznie. */
static uint8_t  g_snap_raw[2 * SCR_W * SCR_H + (MD_LS_MAX + 1) * sizeof(md_line_state_t) + 8192];   /* strony 4 KB: write-through (faza 4): 2 klatki + stany linii */
static uint8_t *g_snap_idx[2];
static ULONG   g_snap_pal[2][64];
static volatile int   g_snap_ready = -1;
static volatile ULONG g_snap_seq = 0;
static int            g_snap_on = 0;          /* okno otwarte i opcja nie wyłączona */
static ULONG          g_snap_last_tick = 0;   /* tyknięcie ostatniej migawki (zapas po 5 bez) */
static int            g_snap_disabled = 0;    /* opcja NOSNAP: stare zachowanie */
static ULONG          g_snap_fallback = 0;    /* klatek rysowanych jeszcze w tykaczu */
static ULONG g_snap_gen = 0xFFFFFFFFUL, g_snap_same = 0;
static ULONG g_snap_scroll_prev = 0, g_snap_scroll_moves = 0;
static ULONG g_burn_us = 0;                   /* opcja testowa BURN=µs: wolniejszy CPU po każdej migawce */
static void game_render_snapshot(void)
{
    /* Bez zmian w VDP od poprzedniej migawki: obraz byłby identyczny – pomiń
       render (oszczędza ~10 ms CPU dla gry na klatkach, gdy gra nie zdążyła). */
    g_snap_last_tick = g_tick_count;           /* tykacz: migawki są, bez zapasowego renderu */
    if (g_burn_us && TimerBase) {
        struct EClockVal b0, b1;
        ReadEClock(&b0);
        do ReadEClock(&b1); while ((b1.ev_lo - b0.ev_lo) * 1000UL / 709UL < g_burn_us);
    }
    if (md.vdp.gen == g_snap_gen && g_snap_ready >= 0) { g_snap_same++; return; }
    g_snap_gen = md.vdp.gen;
    {   /* diagnostyka płynności: czy przewinięcie planu B zmieniło się */
        ULONG hb = ((ULONG)md.vdp.regs[13] & 0x3F) << 10;
        ULONG sc = ((ULONG)md.vdp.vram[hb + 2] << 24) | ((ULONG)md.vdp.vram[hb + 3] << 16)
                 | ((ULONG)md.vdp.vsram[2] << 8) | md.vdp.vsram[3];
        if (sc != g_snap_scroll_prev) g_snap_scroll_moves++;
        static ULONG prev_tick = 0;
        WORD dx = (WORD)((sc >> 16) & 0xFFFF) - (WORD)((g_snap_scroll_prev >> 16) & 0xFFFF);
        WORD dy = (WORD)(sc & 0xFFFF) - (WORD)(g_snap_scroll_prev & 0xFFFF);
        ULONG k = g_sr_n % SCROLL_RING;
        g_sr_dx[k] = (BYTE)(dx > 127 ? 127 : dx < -127 ? -127 : dx);
        g_sr_dy[k] = (BYTE)(dy > 127 ? 127 : dy < -127 ? -127 : dy);
        g_sr_dt[k] = (UBYTE)(g_tick_count - prev_tick > 255 ? 255 : g_tick_count - prev_tick);
        prev_tick = g_tick_count;
        g_sr_n++;
        g_snap_scroll_prev = sc;
    }
    int w = (g_snap_ready == 0) ? 1 : 0;
    struct EClockVal t0, t1;
    if (TimerBase) ReadEClock(&t0);
    /* Contra: paleta z CRAM linii 0 zapisanej przy $468 (logika gry mogła już zmienić
       CRAM dla następnej klatki), render linia po linii ze stanem linii z $468. */
    {
        uint8_t keep[0x80];
        memcpy(keep, md.vdp.cram, 0x80);
        memcpy(md.vdp.cram, g_ls[0].cram, 0x80);
        md_render_palette(g_snap_pal[w]);
        memcpy(md.vdp.cram, keep, 0x80);
    }
    md_render_probe = render_probe;
    g_probe_t[6] = g_probe_t[7] = 0;
    md_render_frame_lines(g_snap_idx[w], g_ls, g_ls_vis);
    if (!(g_ls[0].regs[12] & 0x81))               /* H32 (intro Ranger X): obraz na środek */
        md_h32_center(g_snap_idx[w], g_ls_vis, md_render_index_lut[g_ls[0].regs[7] & 0x3F]);
    if (g_probe_t[6] && g_probe_t[7]) {          /* droga szybka: aktualizacja B, aktualizacja A, B+A */
        g_t_sub[0] += g_probe_t[6] - g_probe_t[0];
        g_t_sub[1] += g_probe_t[7] - g_probe_t[6];
        g_t_sub[2] += g_probe_t[1] - g_probe_t[7];
        g_t_sub_n++;
    }
    if (TimerBase) {
        ReadEClock(&t1);
        g_t_stage[0] += g_probe_t[0] - t0.ev_lo;
        g_t_stage[1] += g_probe_t[1] - g_probe_t[0];
        g_t_stage[2] += g_probe_t[2] - g_probe_t[1];
        g_t_stage[3] += g_probe_t[3] - g_probe_t[2];
        g_t_stage[4] += g_probe_t[4] - g_probe_t[3];
        g_t_stage[5] += g_probe_t[5] - g_probe_t[4];
        g_t_render += t1.ev_lo - t0.ev_lo;
    }
    g_snap_ready = w;
    g_snap_seq++;
}

/* Okno ARGB na Workbenchu (jak MVP z Musashi), renderowanie w procesie-tykaczu
   = default context, więc Intuition/CyberGfx bez przełączania MMU. */
static UWORD *g_blank_ptr = NULL;            /* pusty wskaźnik myszy (Chip RAM) */
static struct Window *tick_open_window(void)
{
    IntuitionBase = (struct IntuitionBase *)OpenLibrary("intuition.library", 39);
    GfxBase       = (struct GfxBase *)OpenLibrary("graphics.library", 39);
    CyberGfxBase  = OpenLibrary("cybergraphics.library", 40);
    if (!IntuitionBase || !GfxBase || !CyberGfxBase) return NULL;
    if (g_clut) {
        /* Reguła D3: cała droga obrazu 8-bit. Ekran P96 320×224×8, okno
           backdrop; paleta LoadRGB32 (kolory 17-19 zostają dla wskaźnika). */
        P96Base = OpenLibrary("Picasso96API.library", 2);
        if (P96Base) {
            ULONG modeID = p96BestModeIDTags(P96BIDTAG_NominalWidth, SCR_W,
                                             P96BIDTAG_NominalHeight, SCR_H,
                                             P96BIDTAG_Depth, 8, TAG_DONE);
            if (modeID != INVALID_ID) {
                struct NameInfo ni;
                struct DimensionInfo di;
                g_mode_id = modeID;
                if (GetDisplayInfoData(NULL, (UBYTE *)&ni, sizeof ni, DTAG_NAME, modeID) > 0)
                    strncpy(g_mode_name, (char *)ni.Name, sizeof g_mode_name - 1);
                if (GetDisplayInfoData(NULL, (UBYTE *)&di, sizeof di, DTAG_DIMS, modeID) > 0) {
                    int mh = di.Nominal.MaxY - di.Nominal.MinY + 1;
                    if (mh > SCR_H && mh <= SCR_H + 32) { g_scr_h = mh; g_scr_y0 = (mh - SCR_H) / 2; }
                }
            }
            g_border = (uint8_t *)(((ULONG)g_border_raw + 15) & ~15UL);
            memset(g_border, PEN_BORDER, SCR_W * 16);
            /* Ekran przez intuition OpenScreenTags z trybem P96, nie p96OpenScreenTags:
               tylko na takim AllocScreenBuffer/ChangeScreenBuffer działa i odpowiedź
               dbi_DispMessage przychodzi przy odświeżeniu HDMI (vsynctest na Amidze 2,
               30.11.2026: 59,9 Hz; na ekranie p96OpenScreenTags AllocScreenBuffer = NULL). */
            if (modeID != INVALID_ID)
                g_screen = OpenScreenTags(NULL, SA_DisplayID, modeID,
                                          SA_Width, SCR_W, SA_Height, g_scr_h,
                                          SA_Depth, 8, SA_Quiet, TRUE,
                                          SA_ShowTitle, FALSE, SA_Type, CUSTOMSCREEN,
                                          SA_Title, (ULONG)"Streets of Rage 2", TAG_DONE);
        }
        if (g_screen) {
            memset(g_pal_prev, 0xFF, sizeof(g_pal_prev));
            /* Kolory 17-19 ekranu należą do wskaźnika myszy: kolory gry 17-19
               idą na wolne pióra 64-66 (gra ma 64 kolory). Wcześniej → 16: gradient
               napisów z drugiej linii palety (OPTIONS, menu) miał czarny pas
               (użytkownik 30.11.2026). */
            md_render_index_lut[17] = 64; md_render_index_lut[18] = 65; md_render_index_lut[19] = 66;
            struct Window *fw = OpenWindowTags(NULL,
                WA_CustomScreen, (ULONG)g_screen,
                WA_Left, 0, WA_Top, 0, WA_Width, SCR_W, WA_Height, g_scr_h,
                WA_Backdrop, TRUE, WA_Borderless, TRUE, WA_Activate, TRUE,
                WA_RMBTrap, TRUE, WA_IDCMP, IDCMP_RAWKEY | IDCMP_CLOSEWINDOW,
                TAG_DONE);
            /* Gra nie używa myszy: pusty wskaźnik na ekranie gry (użytkownik
               30.11.2026). Obrazek wskaźnika musi leżeć w Chip RAM. */
            if (fw) {
                g_blank_ptr = (UWORD *)AllocVec(16, MEMF_CHIP | MEMF_CLEAR);
                if (g_blank_ptr) SetPointer(fw, g_blank_ptr, 1, 16, 0, 0);
            }
            return fw;
        }
        g_clut = 0;   /* brak P96 / trybu – okno ARGB */
        { extern int md_render_hibit; md_render_hibit = 0; }   /* bit 7 tylko z paletą 128+ ekranu CLUT */
    }
    struct Screen *pub = LockPubScreen(NULL);
    if (!pub) return NULL;
    struct Window *w = OpenWindowTags(NULL,
        WA_Title,       (ULONG)"Streets of Rage 2",
        WA_InnerWidth,  SCR_W, WA_InnerHeight, SCR_H,
        WA_DragBar, TRUE, WA_DepthGadget, TRUE, WA_CloseGadget, TRUE,
        WA_Activate, TRUE, WA_PubScreen, (ULONG)pub,
        WA_IDCMP, IDCMP_CLOSEWINDOW | IDCMP_RAWKEY,
        TAG_DONE);
    UnlockPubScreen(NULL, pub);
    return w;
}

static void tick_close_window(struct Window *w)
{
    if (w && g_blank_ptr) ClearPointer(w);
    if (w) CloseWindow(w);
    if (g_blank_ptr) { FreeVec(g_blank_ptr); g_blank_ptr = NULL; }
    if (g_screen) { CloseScreen(g_screen); g_screen = NULL; }
    if (P96Base) { CloseLibrary(P96Base); P96Base = NULL; }
    if (CyberGfxBase) { CloseLibrary(CyberGfxBase); CyberGfxBase = NULL; }
    if (GfxBase) { CloseLibrary((struct Library *)GfxBase); GfxBase = NULL; }
    if (IntuitionBase) { CloseLibrary((struct Library *)IntuitionBase); IntuitionBase = NULL; }
}

/* Kopia klatki do bitmapy RTG przez MOVE16 (Warp: ~60 MB/s zamiast 35 MB/s
   WriteChunkyPixels). Warunki: CLUT, adres i BytesPerRow podzielne przez 16,
   źródło wyrównane; inaczej 0 i WriteChunkyPixels. Źródło w Fast RAM jest
   w cache copyback, a MOVE16 czyta pamięć – najpierw CacheClearE. */
extern void us_copy_rows16(const void *src, void *dst, ULONG bytesPerRow, ULONG rows, ULONG dstModulo);
static int   g_move16 = 1;                /* opcja NOMOVE16 */
static int   g_noclr = 0;                 /* opcja NOCCLR (pomiar): bez CacheClearE przed MOVE16 */
static volatile int g_paused = 0;         /* P: pauza portu (standard klawiszy) */
static ULONG g_bc_toggles = 0;            /* naciśnięcia F9 */
static ULONG g_blit_m16 = 0, g_blit_wcp = 0;
static int blit_move16(struct BitMap *bm, const uint8_t *src)
{
    if (!g_move16 || !bm || ((ULONG)src & 15)) return 0;
    struct RenderInfo ri;
    LONG lock = p96LockBitMap(bm, (UBYTE *)&ri, sizeof ri);
    if (!lock) return 0;
    int ok = 0;
    if (ri.RGBFormat == RGBFB_CLUT && ri.Memory && ((ULONG)ri.Memory & 15) == 0
        && ri.BytesPerRow >= SCR_W && (ri.BytesPerRow & 15) == 0) {
        if (!g_noclr) CacheClearE((APTR)src, SCR_W * SCR_H, CACRF_ClearD);
        UBYTE *dm = (UBYTE *)ri.Memory;
        us_copy_rows16(src, dm + g_scr_y0 * ri.BytesPerRow, SCR_W, SCR_H, (ULONG)ri.BytesPerRow);
        if (g_scr_y0 && g_border) {                  /* pasy nad i pod obrazem */
            us_copy_rows16(g_border, dm, SCR_W, g_scr_y0, (ULONG)ri.BytesPerRow);
            us_copy_rows16(g_border, dm + (g_scr_y0 + SCR_H) * ri.BytesPerRow, SCR_W, g_scr_h - SCR_H - g_scr_y0, (ULONG)ri.BytesPerRow);
        }
        ok = 1;
        g_blit_m16++;
    }
    p96UnlockBitMap(bm, lock);
    return ok;
}

/* Sterowanie ze skryptu (pomiary bez gracza, 30.11.2026): AUTOPAD=plik
   "tyknięcie:przycisk+/-" (up down left right a b c start), ten sam format co
   skrypt wersji PC (tools/autopad/); AUTOQUIT=n – wyjście po n tyknięciach. */
typedef struct { ULONG f; UBYTE btn, down; } ap_evt_t;
#define AP_MAX 4096
static ap_evt_t g_ap[AP_MAX];
static int      g_ap_n = 0, g_ap_i = 0;
static UBYTE    g_ap_pad[16];
static ULONG    g_autoquit = 0;
/* SOR2DMG=tyknięcie (diagnostyka poziomu trudności, 3.12.2026; jak US_SOR2_GOD + US_SOR2_DMG na PC):
   od tego tyknięcia liczy trafienia gracza 1 (zdrowie $FFEF80) i przywraca pełne zdrowie ($68)
   i życia (+$83 >= 5); wynik w dzienniku [dmg] (co 600 tyknięć i na końcu). */
static ULONG    g_dmg_from = 0, g_dmg_hits = 0, g_dmg_lost = 0, g_dmg_seg[64];
/* AUTOPOKE=tyknięcie:adres:wartość:rozmiar[,...] (hex adres/wartość) – zapis do
   RAM gry, np. numer kampanii $FF10C0 (long, 0 = Hawaii ... 8 = Casino). */
typedef struct { ULONG f, a, v; int sz; } poke_t;
static poke_t g_poke[32];
static int    g_poke_n = 0;
static void autopoke_parse(const char *s)
{
    while (*s && g_poke_n < 32) {
        unsigned long f, a, v; int sz = 4;
        if (sscanf(s, "%lu:%lx:%lx:%d", &f, &a, &v, &sz) >= 3) {
            g_poke[g_poke_n].f = f; g_poke[g_poke_n].a = a; g_poke[g_poke_n].v = v;
            g_poke[g_poke_n].sz = sz; g_poke_n++;
        }
        const char *c = strchr(s, ',');
        if (!c) break;
        s = c + 1;
    }
}
static void autopoke_apply(void)
{
    for (int i = 0; i < g_poke_n; i++) {
        if (g_poke[i].f != g_tick_count || !md.ram) continue;
        ULONG o = g_poke[i].a & 0xFFFF, v = g_poke[i].v;
        if (g_poke[i].sz == 1) md.ram[o] = (UBYTE)v;
        else if (g_poke[i].sz == 2) { md.ram[o] = (UBYTE)(v >> 8); md.ram[(o + 1) & 0xFFFF] = (UBYTE)v; }
        else { md.ram[o] = (UBYTE)(v >> 24); md.ram[(o + 1) & 0xFFFF] = (UBYTE)(v >> 16);
               md.ram[(o + 2) & 0xFFFF] = (UBYTE)(v >> 8); md.ram[(o + 3) & 0xFFFF] = (UBYTE)v; }
    }
}
static int ap_button(const char *s, int n)
{
    static const char *names[8] = { "up", "down", "left", "right", "a", "b", "c", "start" };
    if (n > 1 && s[0] == '2') { int b = ap_button(s + 1, n - 1); return b >= 0 && b < 8 ? b + 8 : -1; }   /* pad 2 */
    for (int i = 0; i < 8; i++)
        if ((int)strlen(names[i]) == n && strncmp(s, names[i], n) == 0) return i;
    return -1;
}
static void autopad_load(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return;
    char tok[64]; int tl = 0, c;
    for (;;) {
        c = fgetc(f);
        if (c == EOF || c == ' ' || c == '\n' || c == '\r' || c == '\t') {
            if (tl > 0) {
                tok[tl] = 0;
                char *colon = strchr(tok, ':');
                char sign = tok[tl - 1];
                if (colon && (sign == '+' || sign == '-') && g_ap_n < AP_MAX) {
                    int b = ap_button(colon + 1, (int)(tok + tl - 1 - (colon + 1)));
                    if (b >= 0) {
                        g_ap[g_ap_n].f = (ULONG)atol(tok);
                        g_ap[g_ap_n].btn = (UBYTE)b;
                        g_ap[g_ap_n].down = (sign == '+');
                        g_ap_n++;
                    }
                }
                tl = 0;
            }
            if (c == EOF) break;
        } else if (tl < (int)sizeof tok - 1) tok[tl++] = (char)c;
    }
    fclose(f);
    /* sortowanie po tyknięciu, stabilne (kolejność z pliku przy równych) */
    for (int i = 1; i < g_ap_n; i++) {
        ap_evt_t e = g_ap[i]; int j = i - 1;
        while (j >= 0 && g_ap[j].f > e.f) { g_ap[j + 1] = g_ap[j]; j--; }
        g_ap[j + 1] = e;
    }
}

/* --- Warstwa wejścia (30.11.2026, docs/LAUNCHER.md) ----------------------
   Działania: 0 góra, 1 dół, 2 lewo, 3 prawo, 4 strzał w lewo, 5 strzał w prawo, 6 broń specjalna, 7 Start,
   8 pauza, 9 zmiana broni. KEYS=9 kodów hex (działania 0-8), KEY_NEXTWEAPON=,
   CONTROL=KEYBOARD|JOY1|JOY2A|JOY2B|CD32, JOYPORT=n (lowlevel: 1 = port
   joysticka), WEAPONHUD=0/1. Klawiatura działa zawsze; Esc = koniec. */
enum { CTL_KEYBOARD = 0, CTL_JOY1, CTL_JOY2A, CTL_JOY2B, CTL_CD32 };
static int   g_control = CTL_KEYBOARD;
static UBYTE g_keys[10] = { 0x4C, 0x4D, 0x4F, 0x4E, 0x31, 0x32, 0x20, 0x44, 0x19, 0x7F };
/* SoR2: działania 4-6 to funkcje gry: 4 cios (Z), 5 skok (X), 6 cios specjalny (A);
   Return = Start, P = pauza. Na A/B/C pada przelicza je sor2_pad_buttons(). */
static UBYTE g_kb_phys[3];                 /* joystick: klawisze A/B/C = przyciski A/B/C pada wprost */
static UBYTE g_key_action[128];            /* kod klawisza → działanie + 1 */
static int   g_joyport = 1;
static int   g_weapon_hud = 0;          /* RoboCop: bez napisów broni Urban Strike */
static int   g_weapon = 0;                 /* wybrana broń dla joysticka: 0 A, 1 B, 2 C */
static ULONG g_joy_prev = 0;
/* pad CD32: przycisk (0 czerwony, 1 niebieski, 2 zielony, 3 żółty, 4 Play, 5 L, 6 R)
   dla działań A, B, C, Start, pauza – PADBTN= z okna startowego */
static UBYTE g_padbtn[5] = { 0, 1, 2, 4, 3 };
static const ULONG g_padbit[7] = { JPF_BUTTON_RED, JPF_BUTTON_BLUE, JPF_BUTTON_GREEN, JPF_BUTTON_YELLOW,
                                   JPF_BUTTON_PLAY, JPF_BUTTON_REVERSE, JPF_BUTTON_FORWARD };
struct Library *LowLevelBase = NULL;

/* SoR2: działania 4-6 okna startowego to funkcje gry: 4 cios (Z) = B, 5 skok (X) = C,
   6 cios specjalny (A) = A (domyślny układ pada w grze). Układ z menu gry – do sprawdzenia. */
static void sor2_pad_buttons(int punch, int jump, int special, uint8_t *btn)
{
    btn[0] = (uint8_t)!!special;
    btn[1] = (uint8_t)!!punch;
    btn[2] = (uint8_t)!!jump;
}

/* SoR2 3.3 (2.12.2026): dwóch graczy. Każdy gracz ma urządzenie (CONTROL= / CONTROL2=):
   klawiatura, joystick albo pad CD32; gracz 2 może być wyłączony. Klawiatura (KEYS=) należy do
   jednego gracza – pierwszego z urządzeniem KEYBOARD (gdy żaden, do gracza 1). Porty lowlevel:
   JOYPORT= / JOYPORT2= (1 = port joysticka, 0 = port myszy); okno startowe daje graczowi 1 port
   joysticka, a graczowi 2 port myszy, gdy gracz 1 też ma joystick / pad.
   Joystick: przycisk 1 = cios, 2 = skok, 1 i 2 naraz (w ciągu 6 tyknięć) = cios specjalny;
   poza walką przycisk 1 = Start; Start w walce (dołączenie, pauza gry) klawiszem STARTKEY1= /
   STARTKEY2= (domyślnie 1 i 2). Pad CD32: PADBTN= / PADBTN2= (cios, skok, specjalny, Start, pauza). */
enum { DEV_OFF = 0, DEV_KEYBOARD, DEV_JOY, DEV_CD32 };
static int   g_dev[2] = { DEV_KEYBOARD, DEV_OFF };
static int   g_jport[2] = { 1, -1 };
static UBYTE g_padbtn2[5] = { 0, 1, 2, 4, 3 };
static UBYTE g_startkey[2] = { 0x01, 0x02 };
static UBYTE g_kstart[2];
static int   g_kb_player = 0;
static ULONG g_jprev[2], g_jprev2[2], g_jt_red[2], g_jt_blue[2];
static ULONG g_dbg_cd32_glitch = 0, g_dbg_cd32_type = 0;   /* odrzucone odczyty pada CD32 (dziennik) */
/* Pauza – jedno zachowanie dla P, przycisku pauzy pada i Startu (użytkownik 5.12.2026): w walce pauza
   gry (Start oryginału, napis PAUSE, drugie naciśnięcie wznawia), poza walką (menu, ekrany między
   etapami – tam Start nie pauzuje) pauza portu (gra stoi, dźwięk cichnie). */
static int g_esc_start_pulse;
static void pause_request(void)
{
    if (g_paused) { g_paused = 0; snd_paused = 0; return; }        /* pauza portu: wznowienie */
    if (rc_in_game()) g_esc_start_pulse = 6;                       /* walka (i pauza gry): Start */
    else { g_paused = 1; snd_paused = 1; }
}
static int   g_jspec[2];
static int dev_parse(const char *v)
{
    if (!strcmp(v, "KEYBOARD")) return DEV_KEYBOARD;
    if (!strcmp(v, "CD32")) return DEV_CD32;
    if (!strcmp(v, "OFF")) return DEV_OFF;
    return DEV_JOY;                                     /* JOY, JOY1, JOY2A, JOY2B */
}
static void players_setup(void)
{
    g_dev[0] = g_control == CTL_KEYBOARD ? DEV_KEYBOARD : g_control == CTL_CD32 ? DEV_CD32 : DEV_JOY;
    if (g_dev[0] == DEV_KEYBOARD && g_dev[1] == DEV_KEYBOARD) g_dev[1] = DEV_OFF;   /* jedna klawiatura */
    g_jport[0] = g_joyport;
    if (g_jport[1] < 0) g_jport[1] = g_dev[0] == DEV_KEYBOARD ? 1 : 0;
    if (g_dev[0] >= DEV_JOY && g_dev[1] >= DEV_JOY && g_jport[1] == g_jport[0]) g_jport[1] = 1 - g_jport[0];
    g_kb_player = g_dev[0] == DEV_KEYBOARD ? 0 : g_dev[1] == DEV_KEYBOARD ? 1 : 0;
}

static void input_build_keymap(void)
{
    memset(g_key_action, 0, sizeof g_key_action);
    for (int a = 9; a >= 0; a--) g_key_action[g_keys[a] & 0x7F] = (UBYTE)(a + 1);
}

/* Broń na początek misji (użytkownik 30.11.2026): działko (GUN = A); przy
   JOY2A działko jest pod przyciskiem 1, drugi zaczyna od Hellfire (C). */
static int weapon_default(void) { return g_control == CTL_JOY2A ? 2 : 0; }

static void weapon_next(void)
{
    if (g_control == CTL_JOY2A) g_weapon = (g_weapon == 2) ? 1 : 2;   /* przycisk 1 = A (Gun), drugi: C/B */
    else g_weapon = (g_weapon + 1) % 3;
}

/* Esc nie kończy gry od razu (użytkownik 30.11.2026): pierwsze Esc zatrzymuje
   grę i pokazuje pytanie, drugie Esc kończy, ogień / inny klawisz wraca. */
static volatile int g_esc_ask = 0;
/* Esc zależnie od ekranu (użytkownik 30.11.2026): w misji pytanie i RESET gry do
   menu głównego (g_esc_mode 2), w menu głównym pytanie i koniec gry (1), gdzie
   indziej (OPTIONS, kampania, pilot, mapa, intro) Esc = Start. */
static int g_esc_mode = 1;
static int g_autostart = 0;                  /* opcja AUTOSTART (testy): Start poza rozgrywką */
static const char *g_vdpdump = NULL;         /* opcja VDPDUMP=plik: stan VDP przy wyjściu (porównanie z PC) */
static int g_esc_start_pulse = 0;            /* tyknięcia trzymania Startu (Esc w podmenu, pauza w walce) */
/* g_restart_req, g_restart_count, g_restart_skip: przy game_reset() wyżej */
static ULONG g_keep_camp = 0; static UBYTE g_keep_pilot = 0;
static int g_in_mission_sticky = 0;          /* misja (zamrożona w pauzie P) */
static int g_esc_was_paused = 0;
static void esc_cancel(void)
{
    g_esc_ask = 0;
    g_paused = g_esc_was_paused; snd_paused = g_paused;
}

/* Menu główne gry ($206A, powrót $2070) przy joysticku: kreska jak w OPTIONS
   przed A / B / C / „Press Start”, góra-dół ją przesuwa, ogień 1 naciska
   wybrany przycisk (użytkownik 30.11.2026). */
#define MENU_MAIN_RET 0xFFFFFFFFUL   /* RoboCop: menu głównego z kreską nie ma */
static int g_menu_sel = 3;                    /* 0 A, 1 B, 2 C, 3 Start */
static int g_menu_btn = 0;                    /* przycisk MD trzymany od naciśnięcia w menu */
static int menu_main_now(void)
{
    /* joystick i klawiatura (strzałki + Spacja); pad CD32 ma wszystkie przyciski */
    return g_control != CTL_CD32 &&
           g_wait_ret == MENU_MAIN_RET && g_tick_count - g_wait_tick < 10;
}

static ULONG g_dbg_joy_n = 0, g_dbg_red_n = 0, g_dbg_mis_n = 0, g_dbg_menu_n = 0, g_dbg_type = 0;

/* stan okienka zgłoszenia F10 (pełna obsługa niżej, przy tick_frame) */
enum { BUG_NONE = 0, BUG_EDIT, BUG_SEND, BUG_DONE };
static volatile int g_bug = BUG_NONE;
static int g_bug_close_req = 0;            /* joystick zamyka okienko wyniku */

static void input_key(UWORD code, uint8_t *kb)
{
    int down = !(code & 0x80);
    int key = code & 0x7F;
    if (key == 0x45) {                                             /* Esc zależnie od ekranu */
        if (!down) return;
        if (g_esc_ask) {                                           /* drugie Esc = tak */
            if (g_esc_mode == 2) {
                g_esc_ask = 0;
                g_restart_req = 1;
                g_paused = 0; snd_paused = 0;                  /* gra dojdzie do pętli czekania */
            } else g_user_quit = 1;
            return;
        }
        int mm = 1;                                   /* RoboCop: poza grą zawsze pytanie o koniec */
        if (g_in_mission_sticky || mm) {
            g_esc_mode = g_in_mission_sticky ? 2 : 1;
            g_esc_ask = 1; g_esc_was_paused = g_paused; g_paused = 1; snd_paused = 1;
        } else g_esc_start_pulse = 6;                              /* podmenu, mapa, intro: Start */
        return;
    }
    if (g_esc_ask && down) { esc_cancel(); return; }               /* inny klawisz = nie kończ */
    if (key == 0x58) {                                             /* F9: pomiar planu B */
        if (down) { extern int md_render_bcache; md_render_bcache ^= 1; g_bc_toggles++; }
        return;
    }
    int a = g_key_action[key] - 1;
    if (g_control == CTL_KEYBOARD) {
        /* Klawiatura poza misją jak joystick (użytkownik 30.11.2026): w menu głównym
           strzałki góra/dół przesuwają kreskę, Spacja wybiera; w innych menu
           (demo, OPTIONS, mapa) Spacja = Start. W misji Spacja jak dotąd. */
        static int space_btn = 0;                    /* przycisk MD trzymany Spacją (4..7) */
        int mis = rc_in_game();
        if (key == 0x40) {
            if (!down && space_btn) { kb[space_btn] = 0; space_btn = 0; return; }
            if (down && !space_btn && !mis) {
                space_btn = menu_main_now() ? (g_menu_sel < 3 ? 4 + g_menu_sel : 7) : 7;
                kb[space_btn] = 1;
                return;
            }
        }
        if (down && menu_main_now() && (a == 0 || a == 1)) {
            g_menu_sel = (g_menu_sel + (a == 0 ? 3 : 1)) % 4;
            return;
        }
    }
    /* Joystick 2-przyciskowy (użytkownik 1.12.2026): Spacja = trzecie działanie –
       JOY2A (1 strzał, 2 broń) skok, JOY2B (1 strzał, 2 skok) zmiana broni */
    /* Ranger X: układ 1 (JOY2A) Spacja = broń specjalna, układ 2 (JOY2B) Spacja = strzał w prawo */
    for (int p = 0; p < 2; p++)                                   /* Start gracza z joystickiem / padem */
        if (g_dev[p] >= DEV_JOY && key == g_startkey[p]) { g_kstart[p] = (uint8_t)down; return; }
    if (a < 0) {
        /* Joystick: klawisze A, B, C = przyciski A, B, C pada (menu gry: kampania,
           drugi pilot, OPTIONS; użytkownik 30.11.2026), gdy nie mają innej funkcji */
        if ((g_control == CTL_JOY1 || g_control == CTL_JOY2A || g_control == CTL_JOY2B) && g_kb_player == 0) {
            if (key == 0x20) g_kb_phys[0] = (uint8_t)down;          /* A */
            else if (key == 0x35) g_kb_phys[1] = (uint8_t)down;     /* B */
            else if (key == 0x33) g_kb_phys[2] = (uint8_t)down;     /* C */
        }
        return;
    }
    if (a <= 7) kb[a] = (uint8_t)down;
    else if (a == 8) { if (down) pause_request(); }
    else if (a == 9) { if (down) weapon_next(); }
}

/* Joystick / pad CD32 gracza p → działania (0-3 kierunki, 4 cios, 5 skok, 6 specjalny, 7 Start),
   raz na tyknięcie (ReadJoyPort jest wolny). */
static void joy_player(int p, uint8_t *jp)
{
    memset(jp, 0, 8);
    int dev = g_dev[p];
    if ((dev != DEV_JOY && dev != DEV_CD32) || !LowLevelBase) return;
    ULONG st = ReadJoyPort(g_jport[p]);
    /* Pad CD32 (5.12.2026, zgłoszenie: pauza sama się włączyła przy dwóch padach): pojedynczy błędny
       odczyt (wszystkie 7 przycisków naraz albo przyciski CD32 przy typie innym niż pad) odrzucony –
       zostaje poprzedni stan; Start i pauza dopiero, gdy przycisk jest w dwóch kolejnych odczytach. */
    const ULONG cd32btn = JPF_BUTTON_GREEN | JPF_BUTTON_YELLOW | JPF_BUTTON_PLAY | JPF_BUTTON_REVERSE | JPF_BUTTON_FORWARD;
    if (dev == DEV_CD32) {
        const ULONG all = JPF_BUTTON_RED | JPF_BUTTON_BLUE | cd32btn;
        if ((st & all) == all) { g_dbg_cd32_glitch++; st = g_jprev[p]; }
        else if ((st & JP_TYPE_MASK) != JP_TYPE_GAMECTLR && (st & cd32btn)) { g_dbg_cd32_type++; st &= ~cd32btn; }
    }
    ULONG stable = st & g_jprev[p];                   /* przycisk w dwóch kolejnych odczytach */
    ULONG rise = st & ~g_jprev[p];
    ULONG rise2 = stable & ~g_jprev2[p];              /* narastanie stanu stabilnego */
    g_jprev2[p] = stable;
    g_jprev[p] = st;
    if ((st & JP_TYPE_MASK) == JP_TYPE_NOTAVAIL) return;
    jp[0] = (st & JPF_JOY_UP) != 0;   jp[1] = (st & JPF_JOY_DOWN) != 0;
    jp[2] = (st & JPF_JOY_LEFT) != 0; jp[3] = (st & JPF_JOY_RIGHT) != 0;
    int red = (st & JPF_BUTTON_RED) != 0, blue = (st & JPF_BUTTON_BLUE) != 0;
    if (p == 0) { g_dbg_joy_n++; if (red) g_dbg_red_n++; g_dbg_type = st & JP_TYPE_MASK; if (rc_in_game()) g_dbg_mis_n++; }
    if (g_bug != BUG_NONE) {                                  /* okienko zgłoszenia: joystick tylko zamyka wynik */
        if ((rise & (JPF_BUTTON_RED | JPF_BUTTON_BLUE)) && g_bug == BUG_DONE) g_bug_close_req = 1;
        memset(jp, 0, 8);
        return;
    }
    if (g_esc_ask) {                                          /* pytanie po Esc: ogień = nie kończ */
        if (rise & (JPF_BUTTON_RED | JPF_BUTTON_BLUE | JPF_BUTTON_PLAY)) esc_cancel();
        memset(jp, 0, 8);
        return;
    }
    if (dev == DEV_CD32) {
        const UBYTE *pb = p ? g_padbtn2 : g_padbtn;
        for (int k = 0; k < 3; k++) jp[4 + k] = (st & g_padbit[pb[k]]) != 0;   /* cios, skok, specjalny */
        jp[7] = (stable & g_padbit[pb[3]]) != 0;                                /* Start: dwa odczyty */
        if (rise2 & g_padbit[pb[4]]) pause_request();                           /* pauza: dwa odczyty */
        return;
    }
    /* poza walką (menu, wybór postaci, ekrany między etapami) przycisk 1 = Start */
    if (!rc_in_game()) { jp[7] = (uint8_t)red; g_jspec[p] = 0; return; }
    if (rise & JPF_BUTTON_RED)  g_jt_red[p] = g_tick_count;
    if (rise & JPF_BUTTON_BLUE) g_jt_blue[p] = g_tick_count;
    if (red && blue && !g_jspec[p]) {
        ULONG d = g_jt_red[p] > g_jt_blue[p] ? g_jt_red[p] - g_jt_blue[p] : g_jt_blue[p] - g_jt_red[p];
        if (d <= 6) g_jspec[p] = 1;                           /* oba naraz = specjalny do puszczenia obu */
    }
    if (!red && !blue) g_jspec[p] = 0;
    if (g_jspec[p]) jp[6] = 1;
    else { jp[4] = (uint8_t)red; jp[5] = (uint8_t)blue; }
}

/* Napisy z bronią przycisków joysticka w prawym górnym rogu klatki
   (30.11.2026, prośba użytkownika: małe, jeden pod drugim, bez tła):
   jeden przycisk albo „Fire + Change” – „FIRE1: <wybrana>”, dwa przyciski
   A + B/C – „FIRE1: GUN” i pod nim „FIRE2: <B/C>”, oba od tego samego X. Czcionka 3×4,
   najjaśniejszy kolor palety gry z cieniem w najciemniejszym (+1, +1). */
static const char g_hud_chars[] = "ADEFGHILNRUY12: ";
static const uint8_t g_hud_font[16][4] = {          /* 3×4 */
    { 2, 5, 7, 5 },   /* A */
    { 6, 5, 5, 6 },   /* D */
    { 7, 6, 4, 7 },   /* E */
    { 7, 4, 6, 4 },   /* F */
    { 3, 4, 5, 3 },   /* G */
    { 5, 7, 5, 5 },   /* H */
    { 7, 2, 2, 7 },   /* I */
    { 4, 4, 4, 7 },   /* L */
    { 6, 5, 5, 5 },   /* N */
    { 6, 5, 6, 5 },   /* R */
    { 5, 5, 5, 7 },   /* U */
    { 5, 5, 2, 2 },   /* Y */
    { 2, 6, 2, 2 },   /* 1 */
    { 6, 1, 2, 7 },   /* 2 */
    { 0, 2, 0, 2 },   /* : */
    { 0, 0, 0, 0 },   /* spacja */
};
/* przyciski portu (w misji A i C zamienione względem gry, patrz md_pad1_set):
   A = GUN, B = HYDRA, C = HELLFIRE (użytkownik 30.11.2026) */
static const char *const g_hud_name[3] = { "GUN", "HYDRA", "HELLFIRE" };

static void hud_text(uint8_t *fb, int x0, int y0, const char *txt, int col)
{
    int n = (int)strlen(txt);
    for (int k = 0; k < n; k++) {
        const char *cp = strchr(g_hud_chars, txt[k]);
        const uint8_t *g = g_hud_font[cp ? (int)(cp - g_hud_chars) : 15];
        for (int y = 0; y < 4; y++)
            for (int x = 0; x < 3; x++)
                if (g[y] & (4 >> x)) fb[(y0 + y) * 320 + x0 + k * 4 + x] = (uint8_t)col;
    }
}

/* SoR2 faza 4: nakładka narysowana w buforze klatki – renderer z zachowanymi planami musi
   następnym razem skopiować do niego całe tło (md_render_pk_forget). */
static int g_ov_drawn = 0;
static void weapon_hud(uint8_t *fb, const ULONG *pal)
{
    if (!g_weapon_hud || g_control == CTL_KEYBOARD || g_control == CTL_CD32) return;
    /* tylko w trakcie misji: gra była w pętli lotu w ostatnich 25 tyknięciach
       (menu, odprawy, mapa – pętla $FF0420) */
    if (!rc_in_game()) return;
    g_ov_drawn = 1;
    int hi = 1, lo = 1; ULONG lhi = 0, llo = 0xFFFFFFFFUL;
    for (int i = 1; i < 64; i++) {                 /* najjaśniejszy / najciemniejszy kolor palety */
        if (i >= 17 && i <= 19) continue;          /* kolory wskaźnika myszy */
        ULONG c = pal[i], l = ((c >> 16) & 0xFF) * 3 + ((c >> 8) & 0xFF) * 6 + (c & 0xFF);
        if (l > lhi) { lhi = l; hi = i; }
        if (l < llo) { llo = l; lo = i; }
    }
    if (g_clut) { hi = PEN_WHITE; lo = PEN_BLACK; }    /* stałe kolory nakładek */
    char l1[24], l2[24];
    l2[0] = 0;
    if (g_control == CTL_JOY2A) {
        snprintf(l1, sizeof l1, "FIRE1: %s", g_hud_name[0]);
        snprintf(l2, sizeof l2, "FIRE2: %s", g_hud_name[g_weapon]);
    } else
        snprintf(l1, sizeof l1, "FIRE1: %s", g_hud_name[g_weapon]);
    /* oba wiersze od tego samego X, dosunięte do prawej według dłuższego */
    int n = (int)strlen(l1), n2 = (int)strlen(l2);
    if (n2 > n) n = n2;
    int x0 = 320 - 4 - (n * 4 - 1), y0 = 4;
    hud_text(fb, x0 + 1, y0 + 1, l1, lo);
    hud_text(fb, x0, y0, l1, hi);
    if (l2[0]) {
        hud_text(fb, x0 + 1, y0 + 7, l2, lo);
        hud_text(fb, x0, y0 + 6, l2, hi);
    }
}

/* Najjaśniejszy i najciemniejszy kolor palety gry (bez 17-19 wskaźnika). */
static void pal_hi_lo(const ULONG *pal, int *hi, int *lo)
{
    ULONG lhi = 0, llo = 0xFFFFFFFFUL;
    *hi = *lo = 1;
    for (int i = 1; i < 64; i++) {
        if (i >= 17 && i <= 19) continue;
        ULONG c = pal[i], l = ((c >> 16) & 0xFF) * 3 + ((c >> 8) & 0xFF) * 6 + (c & 0xFF);
        if (l > lhi) { lhi = l; *hi = i; }
        if (l < llo) { llo = l; *lo = i; }
    }
}

/* Nakładki portu (napis broni, okienka Esc i F10): na ekranie 8-bit stałe pióra
   67 = czarny, 68 = biały (ustawiane razem z paletą gry), bo jasność palety gry
   bywa wyrównana i tekst ginął (menu główne, 30.11.2026). Okno ARGB: z palety gry. */
static void overlay_pens(const ULONG *pal, int *hi, int *lo)
{
    if (g_clut) { *hi = PEN_WHITE; *lo = PEN_BLACK; }
    else pal_hi_lo(pal, hi, lo);
}

/* Kreska wyboru w menu głównym: przed „A:”, „B:”, „C:” (kolumna 4, wiersze
   8 / 13 / 18 skryptu ekranu $7CA2C, litery 16 px) i przed „Press Start To
   Play” (kolumna 9, wiersz 24, litery 8 px). */
static void menu_cursor(uint8_t *fb, const ULONG *pal)
{
    /* kreska 9×3 jak w OPTIONS; przy „Press Start” 8×2 (mniejsze litery) –
       wcześniej 6×2 przy Start była niewidoczna (użytkownik 30.11.2026) */
    static const short cx[4] = { 30, 30, 30, 69 }, cy[4] = { 70, 110, 150, 195 };
    static const short cw[4] = { 9, 9, 9, 8 }, ch[4] = { 3, 3, 3, 2 };
    int hi, lo;
    if (!menu_main_now()) return;
    g_ov_drawn = 1;
    pal_hi_lo(pal, &hi, &lo);
    int x0 = cx[g_menu_sel], y0 = cy[g_menu_sel];
    for (int y = 0; y < ch[g_menu_sel]; y++)
        for (int x = 0; x < cw[g_menu_sel]; x++) {
            fb[(y0 + y + 1) * 320 + x0 + x + 1] = (uint8_t)lo;
            fb[(y0 + y) * 320 + x0 + x] = (uint8_t)hi;
        }
}

/* Pytanie po Esc, czcionka 5×7, okienko na środku klatki. */
static const char g_f57_chars[] = "ACEFGIKMNOQRSTUY?: ";
static const uint8_t g_f57[19][7] = {
    { 0x0E,0x11,0x11,0x1F,0x11,0x11,0x11 }, { 0x0E,0x11,0x10,0x10,0x10,0x11,0x0E },   /* A C */
    { 0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F }, { 0x1F,0x10,0x10,0x1E,0x10,0x10,0x10 },   /* E F */
    { 0x0E,0x11,0x10,0x17,0x11,0x11,0x0F }, { 0x0E,0x04,0x04,0x04,0x04,0x04,0x0E },   /* G I */
    { 0x11,0x12,0x14,0x18,0x14,0x12,0x11 }, { 0x11,0x1B,0x15,0x15,0x11,0x11,0x11 },   /* K M */
    { 0x11,0x19,0x15,0x13,0x11,0x11,0x11 }, { 0x0E,0x11,0x11,0x11,0x11,0x11,0x0E },   /* N O */
    { 0x0E,0x11,0x11,0x11,0x15,0x12,0x0D }, { 0x1E,0x11,0x11,0x1E,0x14,0x12,0x11 },   /* Q R */
    { 0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E }, { 0x1F,0x04,0x04,0x04,0x04,0x04,0x04 },   /* S T */
    { 0x11,0x11,0x11,0x11,0x11,0x11,0x0E }, { 0x11,0x11,0x0A,0x04,0x04,0x04,0x04 },   /* U Y */
    { 0x0E,0x11,0x01,0x02,0x04,0x00,0x04 }, { 0x00,0x0C,0x0C,0x00,0x0C,0x0C,0x00 },   /* ? : */
    { 0,0,0,0,0,0,0 },                                                                 /* spacja */
};
static void f57_text(uint8_t *fb, int x0, int y0, const char *t, int col)
{
    for (int k = 0; t[k]; k++) {
        const char *cp = strchr(g_f57_chars, t[k]);
        const uint8_t *g = g_f57[cp ? (int)(cp - g_f57_chars) : 18];
        for (int y = 0; y < 7; y++)
            for (int x = 0; x < 5; x++)
                if (g[y] & (0x10 >> x)) fb[(y0 + y) * 320 + x0 + k * 6 + x] = (uint8_t)col;
    }
}
static void f57_str(uint8_t *fb, int x0, int y0, const char *t, int n, int col);
static void esc_box(uint8_t *fb, const ULONG *pal)
{
    static const char *const lq[3] = { "QUIT THE GAME?", "ESC: YES", "FIRE OR KEY: NO" };
    static const char *const lm[3] = { "QUIT THIS GAME?", "ESC: YES, BACK TO THE START", "FIRE OR KEY: NO" };
    const char *const *ln = g_esc_mode == 2 ? lm : lq;
    int hi, lo;
    if (!g_esc_ask) return;
    g_ov_drawn = 1;
    overlay_pens(pal, &hi, &lo);
    int w = 26 * 6 - 1 + 16, h = 3 * 11 - 4 + 16;
    int x0 = (320 - w) / 2, y0 = (224 - h) / 2;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int edge = (y == 0 || y == h - 1 || x == 0 || x == w - 1);
            fb[(y0 + y) * 320 + x0 + x] = (uint8_t)(edge ? hi : lo);
        }
    for (int i = 0; i < 3; i++) {
        int tw = (int)strlen(ln[i]) * 6 - 1;
        f57_str(fb, x0 + (w - tw) / 2, y0 + 8 + i * 11, ln[i], 40, hi);
    }
}

/* ===================== Zgłoszenie błędu (F10) =====================
   (użytkownik 30.11.2026; PORTING_PLAN faza 5, GAME_SERVER.md)
   F10 zatrzymuje grę i zapisuje w <katalog gry>/user/bugNNN/: bugNNN.txt (wersja,
   Amiga, ustawienia, stan gry, opis gracza), bugNNN-screen.bmp (klatka 8 bit)
   i bugNNN.bin (stan maszyny: RAM gry, VRAM, CRAM, VSRAM, rejestry VDP, RAM Z80).
   Gdy działa TCP/IP: okienko w grze (e-mail, opis do 1000 znaków), Return =
   wysłanie na serwer gier (report.c, osobny proces), Esc = bez wysyłania. */
static void nlog(const char *fmt, ...);
#include "../version.h"
static const char us_vers[] __attribute__((used)) = "$VER: SoR2Native " US_VERSION " (" US_DATE ")";
static char g_gamedir[256] = "";              /* katalog gry, z ':' lub '/' na końcu */
static char g_report_host[64] = "83.12.152.135";
static int  g_report_port = 6810;
static int  g_bug_mission = 0;              /* czy w misji w chwili F10 */
static ULONG g_bug_tick = 0;
static int  g_bug_was_paused = 0, g_bug_field = 1, g_bug_n = 0, g_bug_net = 0;
static char g_bug_email[81] = "", g_bug_text[1001] = "", g_bug_msg[96] = "", g_bug_msg2[64] = "";
static char g_bug_file[3][300];
static const char *const g_ctl_name[5] = { "keyboard", "joystick 1 button", "joystick 2 buttons (gun + hellfire/hydra)",
                                           "joystick 2 buttons (fire + change)", "CD32 pad" };

static void bug_machine(char *b, int n)
{
    UWORD af = SysBase->AttnFlags;
    const char *cpu = (af & AFF_68060) ? "68060" : (af & AFF_68040) ? "68040" : (af & AFF_68030) ? "68030" : "68020";
    int warp = 0;
    struct Library *eb = OpenLibrary("expansion.library", 37);
    if (eb) {
        struct Library *ExpansionBase = eb;
        warp = FindConfigDev(NULL, 0x1400, 101) != NULL;     /* Warp: producent $1400, produkt 101 */
        CloseLibrary(eb);
    }
    snprintf(b, n, "%s%s, Kickstart %d.%d, Fast %lu MB, Chip %lu KB, %s %lu.%lu Hz, sound %s, control %s",
             cpu, warp ? " Warp" : "", (int)SysBase->LibNode.lib_Version, (int)SysBase->SoftVer,
             (unsigned long)(AvailMem(MEMF_FAST | MEMF_TOTAL) >> 20),
             (unsigned long)(AvailMem(MEMF_CHIP | MEMF_TOTAL) >> 10),
             g_clut ? "RTG 8-bit screen" : "window", (unsigned long)(g_disp_hz10 / 10), (unsigned long)(g_disp_hz10 % 10),
             snd_use_ahi == 1 ? "AHI" : "Paula", g_ctl_name[g_control]);
}

static int bug_write(const char *path, const void *d, ULONG len)
{
    BPTR f = Open((STRPTR)path, MODE_NEWFILE);
    if (!f) return 0;
    LONG w = Write(f, (APTR)d, len);
    Close(f);
    return w == (LONG)len;
}

static void bug_mkdir(const char *path)
{
    BPTR l = Lock((STRPTR)path, ACCESS_READ);
    if (!l) l = CreateDir((STRPTR)path);
    if (l) UnLock(l);
}

static void put_le32(uint8_t *p, ULONG v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }

/* klatka 8 bit (indeksy portu, kolory 17-19 gry w 64-66) jako BMP */
static int bug_save_bmp(const char *path, const uint8_t *idx, const ULONG *pal)
{
    static uint8_t hdr[54 + 1024];
    memset(hdr, 0, sizeof hdr);
    hdr[0] = 'B'; hdr[1] = 'M';
    put_le32(hdr + 2, sizeof hdr + SCR_W * SCR_H);
    put_le32(hdr + 10, sizeof hdr);
    put_le32(hdr + 14, 40); put_le32(hdr + 18, SCR_W); put_le32(hdr + 22, SCR_H);
    hdr[26] = 1; hdr[28] = 8;
    put_le32(hdr + 34, SCR_W * SCR_H); put_le32(hdr + 46, 256);
    for (int i = 0; i < 69; i++) {
        ULONG c = i < 64 ? pal[i] : i < 67 ? pal[17 + (i - 64)] : i == PEN_BLACK ? 0 : 0xFFFFFF;
        for (int j = i; j < 256; j += 128) {             /* 128+ = to samo (bit 7 = plan wysoki) */
            hdr[54 + j * 4 + 0] = c & 0xFF; hdr[54 + j * 4 + 1] = (c >> 8) & 0xFF; hdr[54 + j * 4 + 2] = (c >> 16) & 0xFF;
        }
    }
    BPTR f = Open((STRPTR)path, MODE_NEWFILE);
    if (!f) return 0;
    int ok = Write(f, hdr, sizeof hdr) == (LONG)sizeof hdr;
    for (int y = SCR_H - 1; y >= 0 && ok; y--) ok = Write(f, (APTR)(idx + y * SCR_W), SCR_W) == SCR_W;
    Close(f);
    return ok;
}

/* stan maszyny (big endian jak na Amidze): "USBUG1\0\0", potem kolejno
   RAM gry 64 KB, VRAM 64 KB, CRAM 128, VSRAM 80, rejestry VDP 24, RAM Z80 8 KB */
static int bug_save_bin(const char *path)
{
    BPTR f = Open((STRPTR)path, MODE_NEWFILE);
    if (!f) return 0;
    int ok = Write(f, "USBUG1\0\0", 8) == 8;
    if (ok && gram_base) ok = Write(f, gram_base, 0x10000) == 0x10000;
    if (ok) ok = Write(f, md.vdp.vram, sizeof md.vdp.vram) == (LONG)sizeof md.vdp.vram;
    if (ok) ok = Write(f, md.vdp.cram, sizeof md.vdp.cram) == (LONG)sizeof md.vdp.cram;
    if (ok) ok = Write(f, md.vdp.vsram, sizeof md.vdp.vsram) == (LONG)sizeof md.vdp.vsram;
    if (ok) ok = Write(f, md.vdp.regs, sizeof md.vdp.regs) == (LONG)sizeof md.vdp.regs;
    if (ok) ok = Write(f, md.z80_ram, sizeof md.z80_ram) == (LONG)sizeof md.z80_ram;
    Close(f);
    return ok;
}

static void bug_save_txt(void)
{
    static char t[2400];
    char mach[200];
    bug_machine(mach, sizeof mach);
    int n = snprintf(t, sizeof t,
        "Streets of Rage 2 for Amiga %s - bug report bug%03d\n"
        "Machine: %s\n"
        "System: %s%s, frameskip %s, skipped frames %lu\n"
        "Game: tick %lu, in game (life bar) %s, VBlanks %lu\n"
        "\nWhat happened:\n%s\n",
        US_VERSION, g_bug_n, mach, md.ntsc ? "NTSC 60 Hz" : "PAL 50 Hz",
        g_system == 3 ? " (PAL60: VBlank 60 Hz)" : "", g_frameskip ? "AUTO" : "off",
        (unsigned long)g_frames_skipped, (unsigned long)g_bug_tick,
        g_bug_mission ? "yes" : "no", (unsigned long)g_vb_delivered,
        g_bug_text[0] ? g_bug_text : "(not written)");
    bug_write(g_bug_file[0], t, n > 0 ? (ULONG)n : 0);
}

static void bug_prefs_path(char *b, int n) { snprintf(b, n, "%suser/report.prefs", g_gamedir); }

static int wr_start(void);
static void bug_start(void)
{
    char dir[300], p[300];
    if (g_bug != BUG_NONE) return;
    if (g_esc_ask) esc_cancel();
    g_bug_mission = rc_in_game();
    g_bug_tick = g_tick_count;
    g_bug_was_paused = g_paused; g_paused = 1; snd_paused = 1;
    snprintf(dir, sizeof dir, "%suser", g_gamedir);
    bug_mkdir(dir);
    for (g_bug_n = 1; g_bug_n < 1000; g_bug_n++) {             /* pierwsza wolna szuflada bugNNN */
        snprintf(p, sizeof p, "%suser/bug%03d", g_gamedir, g_bug_n);
        BPTR l = Lock((STRPTR)p, ACCESS_READ);
        if (!l) break;
        UnLock(l);
    }
    bug_mkdir(p);
    snprintf(g_bug_file[0], sizeof g_bug_file[0], "%s/bug%03d.txt", p, g_bug_n);
    snprintf(g_bug_file[1], sizeof g_bug_file[1], "%s/bug%03d-screen.bmp", p, g_bug_n);
    snprintf(g_bug_file[2], sizeof g_bug_file[2], "%s/bug%03d.bin", p, g_bug_n);
    g_bug_text[0] = 0;
    int ok = bug_save_bmp(g_bug_file[1], g_indexed, g_pal) & bug_save_bin(g_bug_file[2]);
    bug_save_txt();
    nlog("[bug] F10: %s (%s)\n", p, ok ? "zapisane" : "BŁĄD zapisu");
    if (ok) {                                                   /* wspólny program zgłoszeń, jeśli jest */
        snprintf(g_bug_msg, sizeof g_bug_msg, "BUG REPORT ON THE WORKBENCH SCREEN...");
        g_bug_msg2[0] = 0;
        if (wr_start()) return;
    }
    g_bug_net = us_report_network();
    if (g_bug_net && ok) {
        BPTR f;                                                 /* zapamiętany e-mail */
        bug_prefs_path(p, sizeof p);
        g_bug_email[0] = 0;
        if ((f = Open((STRPTR)p, MODE_OLDFILE))) {
            LONG r = Read(f, g_bug_email, sizeof g_bug_email - 1);
            g_bug_email[r > 0 ? r : 0] = 0;
            for (char *c = g_bug_email; *c; c++) if (*c == '\n' || *c == '\r') { *c = 0; break; }
            Close(f);
        }
        g_bug_field = 1;                                        /* od razu opis */
        g_bug = BUG_EDIT;
    } else {
        snprintf(g_bug_msg, sizeof g_bug_msg, ok ? "SAVED AS USER/BUG%03d." : "COULD NOT SAVE USER/BUG%03d!", g_bug_n);
        snprintf(g_bug_msg2, sizeof g_bug_msg2, ok ? "NO TCP/IP: SEND THE FILES BY E-MAIL." : "");
        g_bug = BUG_DONE;
    }
}

static void bug_close(void)
{
    g_bug = BUG_NONE;
    g_paused = g_bug_was_paused; snd_paused = g_paused;
}

/* --- Wspólny program zgłoszeń WarpReport (MegaDrive_REPORT.md, decyzja użytkownika 1.12.2026) ---
   F10 / Help: pauza (bez VBlanków gry, dźwięk wyciszony), pliki bugNNN, Workbench na wierzch,
   PROGDIR:WarpReport w osobnym procesie (kontekst domyślny, nie MMU gry) z czekaniem na koniec,
   potem ekran gry z powrotem i koniec pauzy. Bez programu WarpReport – stare okienko w grze. */
enum { BUG_EXT = 10 };
static volatile int  g_wr_done = 0;
static volatile LONG g_wr_rc = -1;
static char          g_wr_cmd[1400];
static ULONG         g_wr_runs = 0;
static void wr_proc(void)
{
    struct Library *ib = OpenLibrary("intuition.library", 39);
    if (ib) { struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)ib; WBenchToFront(); CloseLibrary(ib); }
    BPTR in = Open((STRPTR)"NIL:", MODE_OLDFILE), out = Open((STRPTR)"NIL:", MODE_NEWFILE);
    g_wr_rc = SystemTags((STRPTR)g_wr_cmd, SYS_Input, (ULONG)in, SYS_Output, (ULONG)out,
                         SYS_Asynch, FALSE, NP_StackSize, 65536, TAG_DONE);
    if (in) Close(in);
    if (out) Close(out);
    g_wr_done = 1;
}
static int wr_available(char *path, int n)
{
    snprintf(path, n, "%sWarpReport", g_gamedir);
    BPTR l = Lock((STRPTR)path, ACCESS_READ);
    if (!l) return 0;
    UnLock(l);
    return 1;
}
/* po bug_start (pliki zapisane, pauza): zamiast okienka w grze – WarpReport */
static int wr_start(void)
{
    char prog[320];
    if (!wr_available(prog, sizeof prog)) return 0;
    int n = snprintf(g_wr_cmd, sizeof g_wr_cmd,
                     "\"%s\" GAME=\"Streets of Rage 2\" VERSION=SoR2-%s FILE \"%s\" \"%s\" \"%s\"",
                     prog, US_VERSION, g_bug_file[0], g_bug_file[1], g_bug_file[2]);
    if (n <= 0 || n >= (int)sizeof g_wr_cmd) return 0;
    g_wr_done = 0; g_wr_rc = -1;
    if (!CreateNewProcTags(NP_Entry, (ULONG)wr_proc, NP_Name, (ULONG)"sor2-report",
                           NP_StackSize, 16384, NP_Priority, 0, TAG_DONE)) return 0;
    g_wr_runs++;
    g_bug = BUG_EXT;
    nlog("[bug] WarpReport: %s\n", g_wr_cmd);
    return 1;
}
/* tykacz: WarpReport skończony → ekran gry na wierzch, okno aktywne, koniec pauzy */
static void wr_poll(struct Window *w)
{
    if (g_bug != BUG_EXT || !g_wr_done) return;
    nlog("[bug] WarpReport zakończony, kod %ld (0 wysłane, 5 bez wysyłania, 10 błąd)\n", (long)g_wr_rc);
    if (g_screen) ScreenToFront(g_screen);
    if (w) ActivateWindow(w);
    bug_close();
}

static void bug_send(void)
{
    char p[300], mach[200], ver[24];
    bug_save_txt();                                             /* z opisem gracza */
    bug_prefs_path(p, sizeof p);
    bug_write(p, g_bug_email, strlen(g_bug_email));
    bug_machine(mach, sizeof mach);
    snprintf(ver, sizeof ver, "SoR2-%s", US_VERSION);
    const char *files[3] = { g_bug_file[0], g_bug_file[1], g_bug_file[2] };
    if (us_report_send(g_report_host, g_report_port, ver, g_bug_email, g_bug_text, mach, files, 3)) {
        g_bug = BUG_SEND;
        nlog("[bug] wysyłka bug%03d na %s:%d\n", g_bug_n, g_report_host, g_report_port);
    } else {
        snprintf(g_bug_msg, sizeof g_bug_msg, "COULD NOT START SENDING.");
        snprintf(g_bug_msg2, sizeof g_bug_msg2, "THE FILES ARE IN USER/BUG%03d.", g_bug_n);
        g_bug = BUG_DONE;
    }
}

static void bug_key(UWORD code, UWORD qual)
{
    int key = code & 0x7F;
    if (code & 0x80) return;
    if (g_bug == BUG_DONE) { bug_close(); return; }
    if (g_bug != BUG_EDIT) return;
    if (key == 0x45) { bug_save_txt(); bug_close(); return; }  /* Esc: bez wysyłania */
    if (key == 0x42) { g_bug_field ^= 1; return; }             /* Tab */
    if (key == 0x44 || key == 0x43) { bug_send(); return; }    /* Return / Enter */
    char *s = g_bug_field ? g_bug_text : g_bug_email;
    int max = g_bug_field ? 1000 : 80, len = strlen(s);
    if (key == 0x41) { if (len) s[len - 1] = 0; return; }      /* Backspace */
    struct InputEvent ie;
    char buf[8];
    memset(&ie, 0, sizeof ie);
    ie.ie_Class = IECLASS_RAWKEY; ie.ie_Code = code; ie.ie_Qualifier = qual;
    LONG n = KeymapBase ? MapRawKey(&ie, (STRPTR)buf, sizeof buf, NULL) : 0;
    for (LONG i = 0; i < n && len < max; i++) {
        unsigned char c = (unsigned char)buf[i];
        if (c < 32 || c > 126) continue;                        /* czcionka: ASCII */
        if (!g_bug_field && !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                              c == '@' || c == '.' || c == '_' || c == '-' || c == '+')) continue;
        s[len++] = (char)c; s[len] = 0;
    }
}

static void f57_str(uint8_t *fb, int x0, int y0, const char *t, int n, int col)
{
    for (int k = 0; k < n && t[k]; k++) {
        unsigned char c = (unsigned char)t[k];
        const unsigned char *g = g_font57[(c >= 32 && c < 128) ? c - 32 : '?' - 32];
        for (int y = 0; y < 7; y++)
            for (int x = 0; x < 5; x++)
                if (g[y] & (0x10 >> x)) fb[(y0 + y) * 320 + x0 + k * 6 + x] = (uint8_t)col;
    }
}

static void bug_box(uint8_t *fb, const ULONG *pal)
{
    if (g_bug == BUG_NONE) return;
    g_ov_drawn = 1;
    int hi, lo;
    char t[64];
    overlay_pens(pal, &hi, &lo);
    const int X0 = 6, Y0 = 20, W = 308, H = 192;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            fb[(Y0 + y) * 320 + X0 + x] = (uint8_t)((y == 0 || y == H - 1 || x == 0 || x == W - 1) ? hi : lo);
    snprintf(t, sizeof t, "BUG REPORT BUG%03d - SOR2 %s", g_bug_n, US_VERSION);
    f57_str(fb, X0 + 6, Y0 + 6, t, 50, hi);
    if (g_bug == BUG_EDIT) {
        int blink = (g_tick_count / 20) & 1;
        f57_str(fb, X0 + 6, Y0 + 22, "YOUR E-MAIL (OPTIONAL):", 50, hi);
        int el = strlen(g_bug_email), es = el > 48 ? el - 48 : 0;
        f57_str(fb, X0 + 6, Y0 + 32, g_bug_email + es, 48, hi);
        if (g_bug_field == 0 && blink) f57_str(fb, X0 + 6 + (el - es) * 6, Y0 + 32, "_", 1, hi);
        if (g_bug_field == 0) f57_str(fb, X0, Y0 + 32, ">", 1, hi);
        snprintf(t, sizeof t, "WHAT HAPPENED? (%d / 1000)", (int)strlen(g_bug_text));
        f57_str(fb, X0 + 6, Y0 + 48, t, 50, hi);
        if (g_bug_field == 1) f57_str(fb, X0, Y0 + 58, ">", 1, hi);
        /* zawijanie między słowami po 49 znaków, widać ostatnie 11 wierszy */
        static short ls[40], ll[40];
        int nl = 0, pos = 0, tl = strlen(g_bug_text);
        while (nl < 40) {
            int rem = tl - pos, len = rem > 49 ? 49 : rem;
            if (rem > 49) { int k = len; while (k > 0 && g_bug_text[pos + k] != ' ') k--; if (k > 0) len = k; }
            ls[nl] = pos; ll[nl] = len; nl++;
            pos += len;
            while (pos < tl && g_bug_text[pos] == ' ' && rem > 49) pos++;
            if (pos >= tl) break;
        }
        int first = nl > 11 ? nl - 11 : 0;
        for (int i = first; i < nl; i++) f57_str(fb, X0 + 6, Y0 + 58 + (i - first) * 10, g_bug_text + ls[i], ll[i], hi);
        if (g_bug_field == 1 && blink) {
            int i = nl - 1;
            f57_str(fb, X0 + 6 + ll[i] * 6 + (ll[i] == 49 ? -6 : 0), Y0 + 58 + (i - first) * 10, "_", 1, hi);
        }
        f57_str(fb, X0 + 6, Y0 + H - 12, "RETURN: SEND  TAB: E-MAIL/TEXT  ESC: CANCEL", 50, hi);
    } else if (g_bug == BUG_SEND) {
        f57_str(fb, X0 + 6, Y0 + 80, "SENDING THE REPORT TO THE GAME SERVER...", 50, hi);
    } else {
        f57_str(fb, X0 + 6, Y0 + 70, g_bug_msg, 50, hi);
        f57_str(fb, X0 + 6, Y0 + 82, g_bug_msg2, 50, hi);
        f57_str(fb, X0 + 6, Y0 + H - 12, "PRESS ANY KEY TO GO ON PLAYING.", 50, hi);
    }
}

static void bug_poll(void)
{
    char r[64];
    int ok;
    if (g_bug != BUG_SEND || !us_report_result(r, sizeof r, &ok)) return;
    if (ok) {
        snprintf(g_bug_msg, sizeof g_bug_msg, "REPORT NO. %s SENT. THANK YOU!", r);
        g_bug_msg2[0] = 0;
    } else {
        snprintf(g_bug_msg, sizeof g_bug_msg, "NOT SENT: %.50s", r);
        snprintf(g_bug_msg2, sizeof g_bug_msg2, "THE FILES ARE IN USER/BUG%03d.", g_bug_n);
    }
    nlog("[bug] wynik wysyłki: %s %s\n", ok ? "OK nr" : "BŁĄD", r);
    g_bug = BUG_DONE;
}

/* DUMPEVERY=N (diagnostyka, Contra 1.12.2026): co N tyknięć stan VDP (rejestry, VSRAM,
   CRAM, VRAM), RAM gry i ostatnia wysłana klatka do RAM:ctdump_NN.bin (najwyżej 40). */
static ULONG g_dump_every = 0, g_dump_n = 0, g_dump_from = 0;   /* DUMPFROM=tyknięcie: od kiedy */
static uint8_t g_lastshown[SCR_W * SCR_H];
static void dump_state_tick(void)
{
    if (!g_dump_every || g_dump_n >= 40 || g_tick_count < g_dump_from || g_tick_count % g_dump_every) return;
    char name[40];
    snprintf(name, sizeof name, "RAM:rxdump_%02lu.bin", (unsigned long)g_dump_n++);
    BPTR fh = Open((STRPTR)name, MODE_NEWFILE);
    if (!fh) return;
    Write(fh, md.vdp.regs, 24); Write(fh, md.vdp.vsram, 0x50);
    Write(fh, md.vdp.cram, 0x80); Write(fh, md.vdp.vram, 0x10000);
    Write(fh, g_lastshown, SCR_W * SCR_H);
    if (gram_base) Write(fh, gram_base, 0x10000);
    ULONG t = g_tick_count; Write(fh, &t, 4);
    Close(fh);
}

static void tick_frame(struct Window *w, uint8_t *pad)
{
    struct IntuiMessage *msg;
    dump_state_tick();
    while ((msg = (struct IntuiMessage *)GetMsg(w->UserPort))) {
        ULONG cls = msg->Class; UWORD code = msg->Code, qual = msg->Qualifier;
        ReplyMsg((struct Message *)msg);
        if (cls == IDCMP_CLOSEWINDOW) g_user_quit = 1;
        if (cls == IDCMP_RAWKEY) {
            if (g_bug != BUG_NONE) bug_key(code, qual);            /* okienko zgłoszenia ma klawisze */
            else if (code == 0x59 || code == 0x5F) bug_start();     /* F10 / Help (MegaDrive_REPORT.md) */
            else input_key(code, pad);
        }
    }
    bug_poll();
    wr_poll(w);
    uint8_t jp[8], jp2[8];
    joy_player(0, jp);
    joy_player(1, jp2);
    if (g_bug_close_req) { g_bug_close_req = 0; if (g_bug == BUG_DONE) bug_close(); }
    while (g_ap_i < g_ap_n && g_ap[g_ap_i].f <= g_tick_count) {
        g_ap_pad[g_ap[g_ap_i].btn] = g_ap[g_ap_i].down;
        g_ap_i++;
    }
    if (g_autoquit && g_tick_count >= g_autoquit) g_user_quit = 1;
    if (g_poke_n) autopoke_apply();
    if (g_dmg_from && g_tick_count >= g_dmg_from && md.ram) {
        UWORD hp = (UWORD)((md.ram[0xEF80] << 8) | md.ram[0xEF81]);
        if (g_tick_count > g_dmg_from && hp < 0x68) {
            g_dmg_hits++; g_dmg_lost += 0x68 - hp;
            ULONG k = (g_tick_count - g_dmg_from) / 600; if (k < 64) g_dmg_seg[k]++;
        }
        md.ram[0xEF80] = 0; md.ram[0xEF81] = 0x68;
        if (md.ram[0xEF83] < 5) md.ram[0xEF83] = 5;
    }
    /* RoboCop: komendy dźwięku GEMS z bufora w RAM-ie Z80 → mikser Pauli */
    /* Bronie portu (użytkownik 30.11.2026): A = GUN, B = HYDRA, C = HELLFIRE.
       Gra ma A = Hellfire, C = działko (a jej ustawienie BUTTONS zna tylko
       przesunięcia, bez tego układu), więc w misji port zamienia przyciski
       A i C. W menu A / B / C zostają jak w grze (kampania, pilot, OPTIONS). */
    if (!g_paused) g_in_mission_sticky = rc_in_game();
    int start_extra = 0;
    if (g_esc_start_pulse) { g_esc_start_pulse--; start_extra = 1; }   /* Esc w podmenu = Start */
    /* AUTOSTART (testy, pomiary): poza rozgrywką Start co sekundę – logo, tytuł,
       odprawy i ekrany po stracie życia przechodzą same, w grze nic (Start = pauza) */
    /* tylko po ≥ 2 s ciągłego braku rozgrywki: pasek LIFE pojawia się chwilę po starcie
       poziomu, a Start w grze to pauza (test 1.12.2026 utknął w pauzie gry) */
    {
        /* i ≥ 5 s od poprzedniego Startu: po Starcie na odprawie poziom ładuje się dłużej
           niż sekundę przed pokazaniem paska – drugi Start pauzował grę */
        static ULONG out_since = 0, last_press = 0;
        if (rc_in_game()) out_since = g_tick_count;
        if (g_autostart && g_tick_count - out_since >= 100) {
            if (g_tick_count - last_press >= 250) last_press = g_tick_count;
            /* gra przyjmuje Start tylko bez innych przycisków (odprawa poziomu 2: Start
               przy trzymanym kierunku / B ze skryptu nie działał) – skrypt na ten czas puszczony */
            if (g_tick_count - last_press < 4) { start_extra = 1; memset(g_ap_pad, 0, sizeof g_ap_pad); }
        }
    }
    if (g_restart_skip) {
        /* po RESET gry: Start co 30 tyknięć przewija logo i intro do menu głównego;
           kampania i pilot sprzed RESET-u wpisywane, aż menu się pojawi */
        if (g_wait_ret == MENU_MAIN_RET && g_tick_count - g_wait_tick < 10) g_restart_skip = 0;
        else if (++g_restart_skip > 3000) g_restart_skip = 0;          /* zapas: ok. 50 s */
        else if ((g_restart_skip % 30) < 4) start_extra = 1;
    }
    /* funkcje (klawiatura, joystick, pad CD32) → A/B/C pada według układu gry; AUTOPAD i klawisze
       A/B/C przy joysticku to przyciski pada wprost */
    /* klawiatura do swojego gracza, joysticki / pady do swoich; AUTOPAD: przyciski 0-7 pad 1, 8-15 pad 2 */
    uint8_t k1[8], k2[8], btn[3], btn2[3];
    memset(k1, 0, 8); memset(k2, 0, 8);
    memcpy(g_kb_player ? k2 : k1, pad, 8);
    sor2_pad_buttons(k1[4] | jp[4], k1[5] | jp[5], k1[6] | jp[6], btn);
    sor2_pad_buttons(k2[4] | jp2[4], k2[5] | jp2[5], k2[6] | jp2[6], btn2);
    md_pad1_set(k1[0] | g_ap_pad[0] | jp[0], k1[1] | g_ap_pad[1] | jp[1], k1[2] | g_ap_pad[2] | jp[2],
                k1[3] | g_ap_pad[3] | jp[3], btn[0] | g_ap_pad[4] | g_kb_phys[0],
                btn[1] | g_ap_pad[5] | g_kb_phys[1], btn[2] | g_ap_pad[6] | g_kb_phys[2],
                k1[7] | g_ap_pad[7] | jp[7] | g_kstart[0] | start_extra);
    md_pad2_set(k2[0] | g_ap_pad[8] | jp2[0], k2[1] | g_ap_pad[9] | jp2[1], k2[2] | g_ap_pad[10] | jp2[2],
                k2[3] | g_ap_pad[11] | jp2[3], btn2[0] | g_ap_pad[12], btn2[1] | g_ap_pad[13],
                btn2[2] | g_ap_pad[14], k2[7] | g_ap_pad[15] | jp2[7] | g_kstart[1]);
    struct EClockVal t0, t1, t2, t3;
    if (TimerBase) ReadEClock(&t0);
    static ULONG last_seq = 0;
    if (g_snap_on && g_snap_seq != last_seq && g_snap_ready >= 0) {
        /* migawka z zadania gry (po handlerze VBlank) – spójny stan klatki */
        int r = g_snap_ready;
        last_seq = g_snap_seq;
        g_snap_last_tick = g_tick_count;
        g_pal = g_snap_pal[r];
        g_indexed = g_snap_idx[r];
    } else if (g_snap_on) {
        /* migawka jeszcze nie gotowa: bez vsync poczekaj; z vsync narysuj
           poprzednią do drugiego bufora (każde odświeżenie = zamiana buforów).
           Contra: tykacz NIE rysuje sam (wspólne pamięci podręczne renderera i rejestry
           md.vdp podmieniane na czas drogi linia po linii – obraz częściowy, 1.12.2026);
           po 5 tyknięciach bez migawki prosi zadanie gry o render bieżącego stanu. */
        if (g_tick_count - g_snap_last_tick >= 5) g_fallback_req = 1;
        if (!g_vsync) return;
    } else {
        /* zapas: VBlank dostarczony z trapu (bez migawki) albo NOSNAP */
        g_pal = g_pal_own;
        g_indexed = g_indexed_own;
        md_render_palette(g_pal);
        md_render_probe = render_probe;
        md_render_frame(g_indexed);
        if (TimerBase) {
            struct EClockVal tr;
            ReadEClock(&tr);
            g_t_stage[0] += g_probe_t[0] - t0.ev_lo;          /* paleta + memset */
            g_t_stage[1] += g_probe_t[1] - g_probe_t[0];      /* plan B */
            g_t_stage[2] += g_probe_t[2] - g_probe_t[1];      /* plan A */
            g_t_stage[3] += g_probe_t[3] - g_probe_t[2];      /* S-low */
            g_t_stage[4] += g_probe_t[4] - g_probe_t[3];      /* B/A-high */
            g_t_stage[5] += g_probe_t[5] - g_probe_t[4];      /* S-high */
            g_t_render += tr.ev_lo - t0.ev_lo;
            g_snap_fallback++;
        }
    }
    if (TimerBase) ReadEClock(&t1);
    weapon_hud(g_indexed, g_pal);
    menu_cursor(g_indexed, g_pal);
    esc_box(g_indexed, g_pal);
    bug_box(g_indexed, g_pal);
    if (g_ov_drawn) { md_render_pk_forget(g_indexed); g_ov_drawn = 0; }
    if (g_clut) {
        /* Paleta tylko gdy CRAM się zmienił; kolory 17-19 należą do wskaźnika. */
        if (memcmp(g_pal, g_pal_prev, sizeof(g_pal_prev)) != 0) {
            int k = 0;
            g_loadrgb[k++] = (17UL << 16) | 0;
            for (int i = 0; i < 17; i++) {
                ULONG c = g_pal[i];
                g_loadrgb[k++] = ((c >> 16) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ((c >>  8) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ( c        & 0xFF) * 0x01010101UL;
            }
            g_loadrgb[k++] = (44UL << 16) | 20;
            for (int i = 20; i < 64; i++) {
                ULONG c = g_pal[i];
                g_loadrgb[k++] = ((c >> 16) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ((c >>  8) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ( c        & 0xFF) * 0x01010101UL;
            }
            g_loadrgb[k++] = (3UL << 16) | 64;             /* kolory gry 17-19 → pióra 64-66 */
            for (int i = 17; i < 20; i++) {
                ULONG c = g_pal[i];
                g_loadrgb[k++] = ((c >> 16) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ((c >>  8) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ( c        & 0xFF) * 0x01010101UL;
            }
            g_loadrgb[k++] = (2UL << 16) | PEN_BLACK;      /* stałe pióra nakładek: czarny, biały */
            g_loadrgb[k++] = 0; g_loadrgb[k++] = 0; g_loadrgb[k++] = 0;
            g_loadrgb[k++] = 0xFFFFFFFFUL; g_loadrgb[k++] = 0xFFFFFFFFUL; g_loadrgb[k++] = 0xFFFFFFFFUL;
            /* kolory 128..196 = 0..68: piksele planów wysokich mają bit 7 (md_render_hibit) */
            g_loadrgb[k++] = (69UL << 16) | 128;
            for (int i = 0; i < 69; i++) {
                ULONG c = i < 64 ? g_pal[i] : i < 67 ? g_pal[17 + (i - 64)] : i == PEN_BLACK ? 0 : 0xFFFFFFUL;
                g_loadrgb[k++] = ((c >> 16) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ((c >>  8) & 0xFF) * 0x01010101UL;
                g_loadrgb[k++] = ( c        & 0xFF) * 0x01010101UL;
            }
            g_loadrgb[k++] = (1UL << 16) | PEN_BORDER;    /* pasy nad / pod obrazem */
            g_loadrgb[k++] = 0; g_loadrgb[k++] = 0; g_loadrgb[k++] = 0;
            g_loadrgb[k++] = 0;
            LoadRGB32(&g_screen->ViewPort, g_loadrgb);
            memcpy(g_pal_prev, g_pal, sizeof(g_pal_prev));
        }
        /* Kolory 17-19 → 64-66 robi renderer przez md_render_index_lut (0 ms). */
        if (TimerBase) ReadEClock(&t2);
        /* MOVE16 także bez vsync (RoboCop: PAL na ekranie 60 Hz), gdy okno gry leży
           na własnym ekranie w (0,0) bez ramek – jego bitmapa to bitmapa ekranu. */
        struct BitMap *m16bm = g_out_rp ? g_out_rp->BitMap
                             : (g_screen && w->LeftEdge == 0 && w->TopEdge == 0 && w->BorderLeft == 0
                                && w->BorderTop == 0 && w->WScreen == g_screen) ? w->RPort->BitMap : NULL;
        if (!(m16bm && blit_move16(m16bm, g_indexed))) {
            struct RastPort *orp = g_out_rp ? g_out_rp : w->RPort;
            WriteChunkyPixels(orp, 0, g_scr_y0, SCR_W - 1, g_scr_y0 + SCR_H - 1, g_indexed, SCR_W);
            if (g_scr_y0 && g_border) {
                WriteChunkyPixels(orp, 0, 0, SCR_W - 1, g_scr_y0 - 1, g_border, SCR_W);
                WriteChunkyPixels(orp, 0, g_scr_y0 + SCR_H, SCR_W - 1, g_scr_h - 1, g_border, SCR_W);
            }
            g_blit_wcp++;
        }
    } else {
        for (int i = 0; i < SCR_W * SCR_H; i++) g_rgb[i] = g_pal[g_indexed[i] & 0x3F];
        if (TimerBase) ReadEClock(&t2);
        WritePixelArray(g_rgb, 0, 0, SCR_W * 4, w->RPort,
                        w->BorderLeft, w->BorderTop, SCR_W, SCR_H, RECTFMT_ARGB);
    }
    if (TimerBase) {
        ReadEClock(&t3);
        g_t_conv   += t2.ev_lo - t1.ev_lo;
        g_t_blit   += t3.ev_lo - t2.ev_lo;
        g_t_n++;
    }
    g_frames_drawn++;
    if (g_dump_every) memcpy(g_lastshown, g_indexed, SCR_W * SCR_H);   /* DUMPEVERY: klatka w chwili wysłania */
}

/* Proces-tykacz (prio 1): co 20 ms wywłaszcza grę i sygnalizuje jej VBlank.
   Exec uruchamia wyjątek taska dopiero przy jego dispatchu – gra sama nigdy
   nie oddaje CPU, więc sygnał z przerwania timera nie wystarczał
   (29.11.2026: 2 wyjątki w 10 s). Wywłaszczenie przez wyższy priorytet
   gwarantuje dispatch gry tuż po Signal(). */
/* Proces dźwięku (30.11.2026): osobno od tykacza, bo tykacz rysuje klatkę
   (do 340 ms przy ciężkich klatkach) i w tym czasie bufory Pauli się kończyły
   (56–72 przerwy na 5 min). Priorytet 21, budzony przerwaniem AUD0 (bufor
   wziął Paula, snd_paula.c) i tyknięciem. Otwiera i zamyka Paulę sam, bo
   żądania audio.device są przypisane do procesu. */
static volatile int g_snd_quit = 0, g_snd_ready = 0, g_snd_done = 1;
static ULONG g_snd_gap_max = 0, g_snd_gap30 = 0;     /* us; przebudzenia procesu dźwięku > 30 ms */
static ULONG g_gap_ring_tick[32], g_gap_ring_ms[32];  /* przestoje tykacza > 50 ms */
static int   g_gap_ring_n = 0;
static struct Task *g_snd_task = NULL;
static ULONG        g_snd_sig = 0;
static void snd_proc_entry(void)
{
    BYTE sig = AllocSignal(-1);
    if (sig < 0) { g_snd_ready = 1; g_snd_done = 1; return; }
    g_snd_sig = 1UL << sig;
    g_snd_task = FindTask(NULL);
    int out = snd_paula_open(1);
    g_snd_out = out;
    if (out) snd_set_wake(g_snd_task, g_snd_sig);
    g_snd_ready = 1;
    struct EClockVal wprev; int have_prev = 0;
    while (out && !g_snd_quit) {
        Wait(g_snd_sig | SIGBREAKF_CTRL_C | snd_wait_mask());
        snd_proc_seen_seq = snd_irq_seq;        /* proces zdążył po tym przerwaniu */
        if (g_snd_quit) break;
        struct EClockVal m0, m1;
        int timed = TimerBase != NULL;
        if (timed) ReadEClock(&m0);
        if (timed) {                             /* odstęp między przebudzeniami procesu */
            if (have_prev) {
                ULONG gap = (m0.ev_lo - wprev.ev_lo) * 1000UL / 709UL;
                if (gap > g_snd_gap_max) g_snd_gap_max = gap;
                if (gap > 30000UL) g_snd_gap30++;
            }
            wprev = m0; have_prev = 1;
        }
        snd_tick();
        if (timed) {
            ReadEClock(&m1);
            ULONG us = (m1.ev_lo - m0.ev_lo) * 1000UL / 709UL;
            snd_stat_mix_us += us; snd_stat_mix_n++;
            if (us > snd_stat_mix_max_us) snd_stat_mix_max_us = us;
        }
    }
    snd_set_wake(NULL, 0);
    if (out) snd_paula_close();
    g_snd_task = NULL;
    FreeSignal(sig);
    g_snd_done = 1;
}

/* --- dwa bufory ekranu i czekanie na odświeżenie ------------------------- */
static void sb_free(struct timerequest *req);
static int g_sb_err = 0;   /* 1 port, 2 bufor ekranu, 3 drugi bufor (kopia), 4 drugi bufor (nowy) */
static int sb_setup(void)
{
    g_sb_port = CreateMsgPort();
    g_sb_sport = CreateMsgPort();
    if (!g_sb_port || !g_sb_sport) { g_sb_err = 1; return 0; }
    g_sb[0] = AllocScreenBuffer(g_screen, NULL, SB_SCREEN_BITMAP);
    if (!g_sb[0]) { g_sb_err = 2; return 0; }
    for (int i = 1; i < 3; i++) {
        g_sb[i] = AllocScreenBuffer(g_screen, NULL, SB_COPY_BITMAP);
        if (!g_sb[i]) {
            g_sb_err = 3;
            g_sb[i] = AllocScreenBuffer(g_screen, NULL, 0);
            if (!g_sb[i]) { g_sb_err = 4; return 0; }
        }
    }
    for (int i = 0; i < 3; i++) {
        g_sb[i]->sb_DBufInfo->dbi_DispMessage.mn_ReplyPort = g_sb_port;
        g_sb[i]->sb_DBufInfo->dbi_SafeMessage.mn_ReplyPort = g_sb_sport;
        InitRastPort(&g_sb_rp[i]);
        g_sb_rp[i].BitMap = g_sb[i]->sb_BitMap;
    }
    g_sb_disp = 0; g_sb_prev = -1; g_sb_ready = -1;
    return 1;
}

/* Bufor do rysowania: ani wyświetlany, ani ten, który dopiero zszedł z ekranu. */
static int sb_draw_index(void)
{
    if (g_sb_prev < 0) return (g_sb_disp + 1) % 3;
    return 3 - g_sb_disp - g_sb_prev;
}

/* Czeka na dbi_DispMessage (nowy bufor na ekranie) najwyżej timeout_us.
   1 = przyszła, 0 = limit czasu. */
static int port_wait(struct timerequest *req, struct MsgPort *mp, ULONG timeout_us)
{
    struct Message *m;
    if ((m = GetMsg(mp))) return 1;
    req->tr_node.io_Command = TR_ADDREQUEST;
    req->tr_time.tv_secs  = timeout_us / 1000000UL;
    req->tr_time.tv_micro = timeout_us % 1000000UL;
    SendIO((struct IORequest *)req);
    ULONG sbsig = 1UL << mp->mp_SigBit;
    ULONG tsig  = 1UL << req->tr_node.io_Message.mn_ReplyPort->mp_SigBit;
    for (;;) {
        if ((m = GetMsg(mp))) {
            if (!CheckIO((struct IORequest *)req)) AbortIO((struct IORequest *)req);
            WaitIO((struct IORequest *)req);
            return 1;
        }
        if (CheckIO((struct IORequest *)req)) { WaitIO((struct IORequest *)req); return 0; }
        Wait(sbsig | tsig);
    }
}

/* Diagnostyka zamian (us): praca od poprzedniej wiadomości do wywołania,
   czas samego ChangeScreenBuffer, czekanie na wiadomość; średnia i maks. */
static ULONG g_vs_work_sum, g_vs_work_max, g_vs_call_sum, g_vs_call_max, g_vs_wait_sum, g_vs_wait_max;
static struct EClockVal g_vs_last_msg;
static int g_vs_have_last = 0;
/* Protokół (vsynctest na Amidze 2, 30.11.2026): sterownik Warpa wykonuje
   zamianę od razu tylko, gdy ChangeScreenBuffer przyjdzie zaraz po odświeżeniu;
   wywołanie po kilku ms pracy blokuje do następnego (13,7 ms) i wychodzą 2
   odświeżenia na klatkę (30 Hz). Dlatego: czekanie na dbi_SafeMessage
   poprzedniej zamiany (= odświeżenie), NATYCHMIAST zamiana na klatkę
   narysowaną wcześniej, potem rysowanie następnej w trzecim buforze (potrójne
   buforowanie). DispMessage tylko odbierane. Wzorzec „Safe, zamiana, 3 ms
   pracy” dał 60,0 Hz i wywołanie 0,1 ms. */
static int g_safe_pending = 0;
static int sb_wait_safe(struct timerequest *req)
{
    if (!g_safe_pending) return 0;
    struct EClockVal t0, t1;
    ReadEClock(&t0);
    int ok = port_wait(req, g_sb_sport, 100000);
    g_safe_pending = 0;
    ReadEClock(&t1);
    if (!ok) { g_vs_timeouts++; return 0; }
    ULONG w = (t1.ev_lo - t0.ev_lo) * 1000UL / 709UL;
    g_vs_wait_sum += w; if (w > g_vs_wait_max) g_vs_wait_max = w;
    g_vs_last_msg = t1; g_vs_have_last = 1;
    return 1;
}

/* Na ekran klatkę z g_sb_ready. Zwraca 1, gdy takt dało odświeżenie
   (SafeMessage), 0 gdy nie było czego czekać / zamiana się nie udała. */
static int sb_present(struct timerequest *req)
{
    if (g_sb_ready < 0) return 0;
    int paced = sb_wait_safe(req);
    struct EClockVal t0, t1;
    ReadEClock(&t0);
    if (g_vs_have_last) {
        ULONG w = (t0.ev_lo - g_vs_last_msg.ev_lo) * 1000UL / 709UL;
        g_vs_work_sum += w; if (w > g_vs_work_max) g_vs_work_max = w;
    }
    if (!ChangeScreenBuffer(g_screen, g_sb[g_sb_ready])) { g_vs_fail++; g_sb_ready = -1; return 0; }
    ReadEClock(&t1);
    while (GetMsg(g_sb_port)) ;
    ULONG c = (t1.ev_lo - t0.ev_lo) * 1000UL / 709UL;
    g_vs_call_sum += c; if (c > g_vs_call_max) g_vs_call_max = c;
    g_sb_prev = g_sb_disp;
    g_sb_disp = g_sb_ready;
    g_sb_ready = -1;
    g_safe_pending = 1;
    g_vs_flips++;
    return paced;
}

static void sb_free(struct timerequest *req)
{
    if (g_safe_pending) sb_wait_safe(req);
    if (g_sb[0] && g_sb_disp != 0) {             /* na ekranie inny bufor: wróć do 0 */
        if (ChangeScreenBuffer(g_screen, g_sb[0])) { g_safe_pending = 1; sb_wait_safe(req); }
        g_sb_disp = 0;
    }
    while (g_sb_port && GetMsg(g_sb_port)) ;
    while (g_sb_sport && GetMsg(g_sb_sport)) ;
    for (int i = 2; i >= 0; i--)
        if (g_sb[i]) { FreeScreenBuffer(g_screen, g_sb[i]); g_sb[i] = NULL; }
    if (g_sb_port) { DeleteMsgPort(g_sb_port); g_sb_port = NULL; }
    if (g_sb_sport) { DeleteMsgPort(g_sb_sport); g_sb_sport = NULL; }
    g_out_rp = NULL;
}

/* Pomiar odświeżania (30 zamian) i wybór systemu MD: SYSTEM=AUTO → 50 Hz PAL,
   60 Hz NTSC; takt z odświeżania tylko, gdy zgadza się z systemem. */
static void disp_decide(struct timerequest *req)
{
    int vs_ok = 0;
    /* SoR2 faza 5 (Amiga 1, 2.12.2026): raz na kilka startów pomiar tuż po otwarciu ekranu dał
       49,9 Hz na ekranie 60 Hz (monitor HDMI jeszcze się synchronizował?) i gra szła bez vsync.
       Wynik niepasujący do 60 Hz – do dwóch powtórek pomiaru po 0,2 s. */
    if (g_screen && !g_novsync && sb_setup()) {
        for (int tries = 0; tries < 3; tries++) {
            struct EClockVal a, b;
            if (tries) { Delay(10); nlog("[ekran] pomiar %d: %lu.%lu Hz - powtórka\n", tries,
                                         (unsigned long)(g_disp_hz10 / 10), (unsigned long)(g_disp_hz10 % 10)); }
            vs_ok = 1; g_vs_fail = 0; g_disp_hz10 = 0;
            /* 32 zamiany bez rysowania; czas mierzony od pierwszej zamiany z taktem */
            for (int i = 0; i < 32 && vs_ok; i++) {
                g_sb_ready = sb_draw_index();
                int paced = sb_present(req);
                if (g_vs_fail) vs_ok = 0;
                if (i == 1) { if (!paced) vs_ok = 0; ReadEClock(&a); }
                else if (i > 1 && !paced) vs_ok = 0;
            }
            if (vs_ok) {
                ReadEClock(&b);
                ULONG us = (b.ev_lo - a.ev_lo) * 1000UL / 709UL;   /* 30 odświeżeń */
                g_disp_hz10 = us ? 300000000UL / us : 0;
                if (g_disp_hz10 < 400 || g_disp_hz10 > 800) vs_ok = 0;   /* bez prawdziwego czekania */
            }
            if (vs_ok && g_disp_hz10 >= 550) break;
        }
    }
    /* Contra (USA) działa tylko jako konsola NTSC (na PAL staje na logu Konami).
       Decyzja D1 (1.12.2026): zawsze NTSC 60 Hz, VBlank gry z odświeżania ekranu
       (vsync), bez sygnału z karty z timer.device 60 Hz. SYSTEM= bez znaczenia. */
    int ntsc = 1, hz60 = 1;
    md.ntsc = ntsc;
    g_vb_period_us = hz60 ? 16683 : 20000;
    /* takt z ekranu tylko, gdy częstotliwość pasuje do taktu gry */
    if (vs_ok && ((hz60 && g_disp_hz10 >= 550) || (!hz60 && g_disp_hz10 < 550))) {
        g_vsync = 1;
        g_out_rp = &g_sb_rp[sb_draw_index()];
    } else {
        g_vsync = 0;
        if (g_sb_port) sb_free(req);
    }
    g_disp_ready = 1;
}

/* Puls do pliku (opcja HEARTBEAT=ścieżka): co 250 tyknięć tykacz nadpisuje
   jeden wiersz stanu. Po zawieszeniu / resecie Amigi zostaje ostatni stan
   (dziennik w RAM: ginie). 30.11.2026: gra przestała reagować na AUTOQUIT. */
static const char *g_hb_path = NULL;
static ULONG g_hb_every = 250;
                                           /* HBEVERY=N: co ile tyknięć */
static volatile ULONG g_exc_count;
static void tick_heartbeat(void)
{
    /* istniejący plik nadpisywany w miejscu (MODE_OLDFILE): przy restarcie Amigi nowy plik
       (MODE_NEWFILE co 25 tyknięć) ginął razem z wpisem w katalogu */
    BPTR f = Open((STRPTR)g_hb_path, MODE_OLDFILE);
    if (!f) f = Open((STRPTR)g_hb_path, MODE_NEWFILE);
    if (!f) return;
    char b[400];
    int n = snprintf(b, sizeof b, "tick %lu vb %lu wyjatkow %lu klatek %lu quit %d flush %d ipl %lu"
                     " czeka $%06lX pc $%06lX R1 %02X R12 %02X gra %d etap %lu buspc $%06lX op %04lX bus %lu ap %d"
                     " | due %d idle %d sr %04X pend %d pauza %d esc %d bug %d aux $%06lX x%lu vint %d\n",
                     (unsigned long)g_tick_count, (unsigned long)g_vb_delivered,
                     (unsigned long)g_exc_count, (unsigned long)g_frames_drawn,
                     (int)g_user_quit, (int)g_in_flush, (unsigned long)g_vb_skipped_ipl,
                     (unsigned long)g_wait_ret, (unsigned long)g_last_game_pc,
                     md.vdp.regs[1], md.vdp.regs[12], rc_in_game(), (unsigned long)g_sor2_stage,
                     (unsigned long)g_fast_last_pc, (unsigned long)g_fast_last_op, (unsigned long)g_fast_handled, g_ap_i,
                     (int)g_vb_due, (int)g_in_idle, (unsigned)g_md_sr_hi, (int)g_vb_pending, (int)g_paused,
                     (int)g_esc_ask, (int)g_bug, (unsigned long)g_sor2_aux_ret, (unsigned long)g_sor2_aux_n,
                     (md.vdp.regs[1] & 0x20) != 0);
    if (n > (int)sizeof b - 2) n = (int)sizeof b - 2;
    while (n < 200) b[n++] = ' ';               /* stała długość: stare znaki nadpisane */
    b[n++] = '\n';
    Write(f, b, n);
    Close(f);
}

static void tick_entry(void)
{
    struct MsgPort *port = CreateMsgPort();
    struct timerequest *req = port ? (struct timerequest *)CreateIORequest(port, sizeof(struct timerequest)) : NULL;
    if (!req || OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)req, 0)) {
        if (req) DeleteIORequest((struct IORequest *)req);
        if (port) DeleteMsgPort(port);
        g_tick_done = 1; return;
    }
    struct Window *win = g_window_on ? tick_open_window() : NULL;
    uint8_t pad[8] = {0};
    TimerBase = req->tr_node.io_Device;
    disp_decide(req);                  /* pomiar odświeżania, PAL/NTSC, vsync */
    int paula = 0;
    if (g_snd_on) {
        g_snd_quit = 0; g_snd_ready = 0; g_snd_done = 0;
        if (CreateNewProcTags(NP_Entry, (ULONG)snd_proc_entry, NP_Name, (ULONG)"sor2-sound",
                              NP_StackSize, 16000, NP_Priority, 21, TAG_DONE)) {
            for (int i = 0; i < 200 && !g_snd_ready; i++) Delay(1);
            paula = g_snd_out != 0;
        } else g_snd_done = 1;
    }
    struct EClockVal ts, te;
    ULONG last_rendered_vb = 0, s_tick_seq = 0;
    ReadEClock(&ts);
    while (!g_tick_quit) {
        int flipped = 0;
        if (g_vsync) {
            /* odświeżenie (SafeMessage poprzedniej zamiany) = takt gry; zaraz
               po nim zamiana na klatkę z poprzedniego obrotu, rysowanie
               następnej w trzecim buforze */
            flipped = sb_present(req);
            g_out_rp = &g_sb_rp[sb_draw_index()];
        }
        if (!flipped) {
            /* Okres liczony od początku tyknięcia: czekamy tylko resztę 20 ms
               (gdy render trwa dłużej, min. 1 ms – kwant dla innych tasków). */
            ReadEClock(&te);
            ULONG elapsed_us = (te.ev_lo - ts.ev_lo) * 1000UL / 709UL;
            ULONG wait_us = (elapsed_us < g_vb_period_us) ? g_vb_period_us - elapsed_us : 0;
            /* Gra (prio 0) dostaje CPU tylko gdy tykacz śpi: minimum 4 ms na obrót,
               inaczej render dłuższy niż okres zagładza grę (29.11: 4% CPU, 0 VBlanków). */
            if (wait_us < 4000) wait_us = 4000;
            req->tr_node.io_Command = TR_ADDREQUEST;
            req->tr_time.tv_secs  = 0;
            req->tr_time.tv_micro = wait_us;
            DoIO((struct IORequest *)req);
        }
        if (g_tick_quit) break;
        {
            ULONG prev_lo = ts.ev_lo;
            ReadEClock(&ts);
            ULONG gap = ts.ev_lo - prev_lo;
            g_run_ec += gap;
            if (g_tick_count > 50) {                  /* odstępy tyknięć (spóźnienia tykacza) */
                if (gap > g_tick_gap_max) g_tick_gap_max = gap;
                if (gap > 709UL * 50) {               /* > 50 ms */
                    g_tick_gap_late++;
                    if (g_gap_ring_n < 32) {
                        g_gap_ring_tick[g_gap_ring_n] = g_tick_count;
                        g_gap_ring_ms[g_gap_ring_n++] = gap / 709;
                    }
                }
            }
        }
        g_tick_count++;
        snd_now_tick = g_tick_count;
        if (g_hb_path && (g_tick_count % g_hb_every) == 0) tick_heartbeat();
        if ((g_tick_count % 250) == 0) {             /* co 5 s: wolne CPU w oknie */
            ULONG c = g_idle_count, d = c - g_idle_win_last;
            g_idle_win_last = c;
            if (g_idle_cal >= 20 && g_idle_win_n < IDLE_WIN_MAX) {
                ULONG p = d / (g_idle_cal / 20);     /* d*100 / (cal*5) */
                /* etapy rysowania w tym oknie: średnio na klatkę, w 0,1 ms */
                static ULONG ps[4], pb, pn, pc[2], pe[2];
                ULONG fn = g_t_n - pn;
                rwin_t *rw = &g_rwin[g_idle_win_n];
                for (int s = 0; s < 4; s++) {
                    ULONG v = s < 2 ? g_t_stage[s + 1] : s == 2 ? g_t_stage[3] + g_t_stage[4] + g_t_stage[5] : g_t_blit;
                    ULONG dv = v - ps[s]; ps[s] = v;
                    rw->ms10[s] = (UBYTE)(fn ? (dv / fn) / 71 > 255 ? 255 : (dv / fn) / 71 : 0);
                }
                (void)pb;
                for (int q = 0; q < 2; q++) {
                    ULONG dc = md_stat_cells[q] - pc[q], de = md_stat_empty[q] - pe[q];
                    pc[q] = md_stat_cells[q]; pe[q] = md_stat_empty[q];
                    rw->empty[q] = (UBYTE)(dc ? de * 100 / dc : 0);
                }
                rw->frames = (UBYTE)(fn > 255 ? 255 : fn);
                pn = g_t_n;
                {   /* klatki logiki gry = wejścia do pętli czekania na klatkę */
                    static ULONG pl;
                    ULONG lc = g_halflag_calls + g_halflag2_calls + g_halwait_calls;
                    ULONG dl = lc - pl; pl = lc;
                    dl = dl * 100 / 250;
                    rw->logic = (UBYTE)(dl > 255 ? 255 : dl);
                }
                g_idle_win[g_idle_win_n++] = (UBYTE)(p > 100 ? 100 : p);
            }
        }
        /* Render tylko gdy gra obsłużyła VBlank od ostatniego renderu (nowa
           klatka); w init (IPL=7) nie ma czego rysować. */
        if (win && g_vsync) {
            /* vsync: każdy takt rysuje do ukrytego bufora (inaczej po zamianie
               pokazałby klatkę sprzed dwóch taktów – skok wstecz) */
            last_rendered_vb = g_vb_delivered;
            tick_frame(win, pad);
        } else if (win && (g_vb_delivered != last_rendered_vb || g_snap_seq != s_tick_seq)) {
            /* Ranger X: nowa migawka z zadania gry też jest nową klatką – gra czeka na
               VBlank także z zamaskowanymi przerwaniami (intro, IPL 7: handler nie idzie) */
            last_rendered_vb = g_vb_delivered;
            s_tick_seq = g_snap_seq;
            tick_frame(win, pad);
        } else if (win && (g_paused || g_esc_ask || g_bug != BUG_NONE)) {
            /* pauza / pytanie po Esc / okienko F10: gra nie dostaje VBlanków, ale klawisze
               (IDCMP w tick_frame) i nakładki muszą działać. Bez tego (gra PAL bez vsync na
               ekranie 60 Hz) z pauzy nie dało się wyjść (Amiga 1, 1.12.2026). */
            tick_frame(win, pad);
        } else if (win && g_tick_count < 3) {
            tick_frame(win, pad);              /* pierwsza klatka: wyczyść okno */
        }
        if (g_vsync && win) g_sb_ready = sb_draw_index();   /* narysowana: na ekran przy następnym odświeżeniu */
        /* pauza (P): gra nie dostaje VBlanków, więc staje w pętli czekania na klatkę */
        /* sygnał także w pauzie: wyjątek sprawdza wtedy tylko wyjście (drugie
           Esc, Ctrl-C) i nie daje grze klatki */
        if (g_game_task && g_vb_mask) Signal(g_game_task, g_vb_mask | (g_paused ? 0 : g_wake_mask));
        if (paula && g_snd_task) Signal(g_snd_task, g_snd_sig);   /* komendy gry co tyknięcie */
    }
    if (!g_snd_done) {                                 /* koniec procesu dźwięku przed timerem */
        g_snd_quit = 1;
        if (g_snd_task) Signal(g_snd_task, g_snd_sig);
        for (int i = 0; i < 200 && !g_snd_done; i++) Delay(1);
    }
    us_report_quit();                  /* proces wysyłki zgłoszenia (zaczęty w tym procesie) */
    if (g_sb_port) sb_free(req);       /* bufory ekranu przed zamknięciem ekranu */
    g_vsync = 0;
    tick_close_window(win);
    TimerBase = NULL;
    CloseDevice((struct IORequest *)req);
    DeleteIORequest((struct IORequest *)req);
    DeleteMsgPort(port);
    g_tick_done = 1;
}

/* Prostego logu do RAM:sor2_native.log – tak jak w main_amiga.c */
static FILE *g_log = NULL;
static void nlog(const char *fmt, ...)
{
    if (!g_log) return;
    va_list a; va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    va_end(a);
    fflush(g_log);
}

/* EXDF_CALL: biblioteka wywołuje tę funkcję W USER MODE, z własnym stosem,
   pełny dostęp do exec. Wymagany longjmp – jeśli wrócimy, biblioteka retry
   fault na nieskończoność. */
/* Wszystkie trzy wyjścia TYLKO longjmp – LeaveMMUContext robi main po
   powrocie z setjmp. Powód: te funkcje działają na stosie gry (może być
   w gameRAM, który po Leave znika spod stosu). longjmp najpierw przywraca
   stos C, dopiero potem Leave. */
void us_bootstart_exit_c(void)
{
    g_wd_armed = 0;
    longjmp(g_bootstart_jmp, 1);
}

/* Exec task exception – wołane przez stub asm w user mode naszego taska,
   gdy timer.device odpowiedział sygnałem ustawionym w tc_SigExcept.
   Działa niezależnie od tego, czy kod MD fault'uje. */
/* Zwraca sygnały do ponownego włączenia jako wyjątek (stub asm → d0). */
static volatile ULONG g_exc_count = 0;
/* VBlank gry: z wyjątku taska (gra zajęta) albo z pętli czekania (ct_hal_idle_c). */
static ULONG g_t_logic = 0, g_t_logic_n = 0, g_t_logic_max = 0;   /* E-Clock: handler VBlank gry (logika) */
static void vb_deliver_now(void)
{
    int vint = md_vblank();                 /* status VBlank + czy VINT włączony (reg1 bit5) */
    if (g_in_flush) {
        g_vb_skipped_flush++;
    } else if ((g_md_sr_hi & 7) >= 6) {
        g_vb_skipped_ipl++;                 /* gra ma zamaskowany VBlank – trap dostarczy, gdy opadnie */
        if (vint) g_vb_pending = 1;
    } else if (g_vb_handler && vint) {
        UWORD old_hi = g_md_sr_hi;
        g_md_sr_hi = (UWORD)((old_hi & ~7) | 6);   /* jak CPU: IPL=6 w handlerze */
        struct EClockVal l0, l1;
        if (TimerBase) ReadEClock(&l0);
        us_vblank_call(g_vb_handler, (ULONG)old_hi << 8);
        if (TimerBase) {
            ReadEClock(&l1);
            ULONG t = l1.ev_lo - l0.ev_lo;
            g_t_logic += t; g_t_logic_n++;
            if (t > g_t_logic_max) g_t_logic_max = t;
        }
        g_vb_delivered++;                   /* rte przywrócił SR_hi */
    }
    md_vblank_end();
}
ULONG us_wd_except_c(ULONG sigs)
{
    g_exc_count++;
    if (!g_wd_armed) return sigs;     /* za wcześnie / za późno – ignoruj */
    {   /* zrzut stosu gry (diagnostyka) */
        ULONG sp; __asm__ volatile ("move.l %%sp,%0" : "=r"(sp));
        g_wd_exit_sp = sp;
        for (int i = 0; i < 12; i++) g_wd_exit_stack[i] = ((ULONG *)sp)[i];
    }

    /* VBlank: sygnał od tykacza */
    if (sigs & g_vb_mask) {
        /* Ctrl-C (AmiAgent stop, Break w Shellu) kończy grę tak jak Esc.
           Wcześniej nie był sprawdzany: gra go ignorowała (Amiga 2, 30.11.2026). */
        if (SetSignal(0, SIGBREAKF_CTRL_C) & SIGBREAKF_CTRL_C) g_user_quit = 1;
        /* (Urban Strike zerował tu $FF10B4 – OPTIONS JOYSTICK; w RoboCopie to inna
           zmienna gry: zapis zatrzymywał grę na logo Virgin, 1.12.2026) */
        if (g_user_quit && !g_in_flush) {       /* okno zamknięte / Esc / Ctrl-C */
            g_wd_armed = 0;
            g_us_exit_fired = 1;
            longjmp(g_bootstart_jmp, 7);
        }
        if (g_paused) return sigs;              /* pauza: bez VBlanku gry */
        /* Contra: zadanie gry śpi w pętli czekania – VBlank dostarczy HAL w zwykłym
           kontekście (ct_hal_idle_c), nie tu w wyjątku. */
        if (g_in_idle) { if (g_vb_due < 4) g_vb_due++; else g_vb_dropped++; return sigs; }
        /* Gra pracuje (logika po VBlanku, render portu): VBlank odłożony do pętli
           czekania zamiast zagnieżdżonego (gra by go zbyła – $A078 – i straciła klatkę
           logiki przez spóźnienie zrobione przez render portu). Zapas: 30 tyknięć bez
           pętli czekania (gra czeka gdzie indziej) – dostarczenie jak dotąd. */
        if (g_main_seen && (!g_vb_due || g_tick_count - g_vb_defer_since < 30)) {
            if (!g_vb_due) g_vb_defer_since = g_tick_count;
            if (g_vb_due < 4) g_vb_due++; else g_vb_dropped++;
            g_vb_deferred++;
            return sigs;
        }
        if (g_main_seen) g_vb_defer_fallback++;
        vb_deliver_now();
    }

    /* Watchdog czasowy odpowiedział? */
    if ((sigs & (1UL << g_wd_port->mp_SigBit)) && g_wd_req && CheckIO((struct IORequest *)g_wd_req)) {
        if (g_in_flush) {             /* w środku DOS Write – nie wolno longjmp */
            g_wd_pending = 1;
            return sigs;
        }
        g_wd_armed = 0;
        g_us_exit_fired = 1;          /* hook bus_err ma już nie ustawiać EXDF_CALL */
        longjmp(g_bootstart_jmp, 2);
    }
    return sigs;
}

/* Trap handler (stop/rte/nieznana instrukcja uprzywilejowana) ustawia PC
   ramki na tę funkcję – RTE wraca tu w user mode. */
void us_priv_exit_user(void)
{
    g_wd_armed = 0;
    g_us_exit_fired = 1;
    longjmp(g_bootstart_jmp, (int)g_us_priv_exit_reason);
}

static int wd_timer_start(ULONG ms)
{
    struct Task *me = FindTask(NULL);
    g_wd_port = CreateMsgPort();
    if (!g_wd_port) return 1;
    g_wd_req = (struct timerequest *)CreateIORequest(g_wd_port, sizeof(struct timerequest));
    if (!g_wd_req) return 2;
    if (OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)g_wd_req, 0)) return 3;
    g_wd_open = 1;

    g_wd_old_except = me->tc_ExceptCode;
    me->tc_ExceptCode = (APTR)us_wd_except_asm;
    me->tc_ExceptData = NULL;
    SetExcept(1UL << g_wd_port->mp_SigBit, 1UL << g_wd_port->mp_SigBit);

    g_wd_req->tr_node.io_Command = TR_ADDREQUEST;
    g_wd_req->tr_time.tv_secs  = ms / 1000;
    g_wd_req->tr_time.tv_micro = (ms % 1000) * 1000;
    SendIO((struct IORequest *)g_wd_req);
    nlog("[wd] timer %lu ms wysłany, sygnał bit %d jako wyjątek taska\n",
         (unsigned long)ms, (int)g_wd_port->mp_SigBit);

    if (g_vb_enabled) {
        g_vb_sig = AllocSignal(-1);
        if (g_vb_sig >= 0) {
            g_vb_mask = 1UL << g_vb_sig;
            g_game_task = me;
            if (g_halwait_on) {
                g_wake_sig = AllocSignal(-1);
                g_wake_mask = (g_wake_sig >= 0) ? (1UL << g_wake_sig) : 0;
            }
            SetExcept(g_vb_mask, g_vb_mask);
            g_tick_quit = 0; g_tick_done = 0; g_tick_count = 0;
            g_disp_ready = 0;
            if (CreateNewProcTags(NP_Entry, (ULONG)tick_entry, NP_Name, (ULONG)"sor2-vblank",
                                  NP_StackSize, 32000, NP_Priority, 1, TAG_DONE)) {
                /* gra startuje dopiero po pomiarze ekranu (PAL/NTSC czytany przy starcie) */
                for (int i = 0; i < 300 && !g_disp_ready; i++) Delay(1);
                nlog("[ekran] odświeżanie %lu.%lu Hz, system %s%s, takt %s\n",
                     (unsigned long)(g_disp_hz10 / 10), (unsigned long)(g_disp_hz10 % 10),
                     md.ntsc ? "NTSC 60 Hz" : "PAL 50 Hz",
                     g_system == 0 ? " (AUTO)" : " (wymuszony)",
                     g_vsync ? "z odświeżania ekranu (vsync)" : "timer.device (bez synchronizacji)");
                nlog("[vb] tykacz co %lu us, sygnał %d → handler $%08lX\n",
                     (unsigned long)g_vb_period_us, (int)g_vb_sig, (unsigned long)g_vb_handler);
            }
            else { nlog("[vb] tykacz FAIL\n"); g_tick_done = 1; g_disp_ready = 1; }
        } else {
            nlog("[vb] AllocSignal FAIL\n");
        }
    }
    return 0;
}

static void wd_timer_stop(void)
{
    struct Task *me = FindTask(NULL);
    g_wd_armed = 0;
    if (g_wd_port) SetExcept(0, 1UL << g_wd_port->mp_SigBit);
    if (g_vb_mask) {
        SetExcept(0, g_vb_mask);
        g_tick_quit = 1;
        for (int i = 0; i < 100 && !g_tick_done; i++) Delay(1);
        SetSignal(0, g_vb_mask);
        FreeSignal(g_vb_sig); g_vb_sig = -1; g_vb_mask = 0; g_game_task = NULL;
        if (g_wake_sig >= 0) { SetSignal(0, g_wake_mask); FreeSignal(g_wake_sig); g_wake_sig = -1; g_wake_mask = 0; }
    }
    if (g_wd_req && g_wd_open) {
        if (!CheckIO((struct IORequest *)g_wd_req)) AbortIO((struct IORequest *)g_wd_req);
        WaitIO((struct IORequest *)g_wd_req);
        CloseDevice((struct IORequest *)g_wd_req);
        g_wd_open = 0;
    }
    if (g_wd_old_except || me->tc_ExceptCode == (APTR)us_wd_except_asm)
        me->tc_ExceptCode = g_wd_old_except;
    if (g_wd_req)  { DeleteIORequest((struct IORequest *)g_wd_req); g_wd_req = NULL; }
    if (g_wd_port) { DeleteMsgPort(g_wd_port); g_wd_port = NULL; }
    nlog("[wd] timer zatrzymany, wyjątek odpięty\n");
}

/* -------------------------------------------- pamięć przed startem */

#define MEM_NEED_KB    (16UL * 1024UL)             /* wolnej pamięci Fast razem */
#define MEM_BLOCK_KB   (4UL * 1024UL)              /* największy blok (ROM 2 MB + strona, bufory) */
#define MEM_MUSIC_KB   (40UL * 1024UL)             /* z muzyką (dwa utwory po 3–14 MB) */
/* 1 = można grać; 0 = za mało pamięci: komunikat (okno na Workbenchu, język z locale.library:
   polski / deutsch / reszta angielski) i czyste wyjście – przed jakąkolwiek alokacją gry. */
static int mem_check(int argc, char **argv)
{
    ULONG freek = AvailMem(MEMF_FAST) >> 10, bigk = AvailMem(MEMF_FAST | MEMF_LARGEST) >> 10;
    for (int i = 2; i < argc; i++)
        if (strncmp(argv[i], "MEMTEST=", 8) == 0) { freek = (ULONG)atol(argv[i] + 8); if (bigk > freek) bigk = freek; }
    nlog("[mem] wolne Fast %lu KB, największy blok %lu KB (potrzeba %lu / %lu KB)\n",
         (unsigned long)freek, (unsigned long)bigk, (unsigned long)MEM_NEED_KB, (unsigned long)MEM_BLOCK_KB);
    if (freek >= MEM_NEED_KB && bigk >= MEM_BLOCK_KB) return 1;

    int lang = 0;                                  /* 0 EN, 1 PL, 2 DE */
    struct Library *lb = OpenLibrary("locale.library", 38);
    if (lb) {
        struct Library *LocaleBase = lb;
        struct Locale *loc = OpenLocale(NULL);
        if (loc) {
            const char *n = (const char *)loc->loc_LanguageName;
            if (n && (n[0] | 0x20) == 'p' && (n[1] | 0x20) == 'o') lang = 1;
            else if (n && (n[0] | 0x20) == 'd' && (n[1] | 0x20) == 'e') lang = 2;
            CloseLocale(loc);
        }
        CloseLibrary(lb);
    }
    static const char *const fmt[3] = {
        "Not enough free memory to start the game.\n\n"
        "Needed: at least %lu MB of free Fast RAM\n"
        "(largest block at least %lu MB; with music about %lu MB).\n"
        "Free now: %lu MB (largest block %lu MB).\n\n"
        "Close other programs or free the RAM disk and try again.",
        "Za malo wolnej pamieci, zeby uruchomic gre.\n\n"
        "Potrzeba: co najmniej %lu MB wolnej pamieci Fast\n"
        "(najwiekszy blok co najmniej %lu MB; z muzyka ok. %lu MB).\n"
        "Wolne teraz: %lu MB (najwiekszy blok %lu MB).\n\n"
        "Zamknij inne programy albo zwolnij RAM: i sprobuj ponownie.",
        "Nicht genug freier Speicher, um das Spiel zu starten.\n\n"
        "Benoetigt: mindestens %lu MB freies Fast-RAM\n"
        "(groesster Block mindestens %lu MB; mit Musik etwa %lu MB).\n"
        "Jetzt frei: %lu MB (groesster Block %lu MB).\n\n"
        "Andere Programme schliessen oder RAM: leeren und erneut versuchen." };
    static const char *const ok[3] = { "OK", "OK", "OK" };
    char msg[600];
    snprintf(msg, sizeof msg, fmt[lang], (unsigned long)(MEM_NEED_KB >> 10), (unsigned long)(MEM_BLOCK_KB >> 10),
             (unsigned long)(MEM_MUSIC_KB >> 10), (unsigned long)(freek >> 10), (unsigned long)(bigk >> 10));
    nlog("[mem] za mało pamięci – komunikat i wyjście\n");
    printf("%s\n", msg);
    struct Library *ib = OpenLibrary("intuition.library", 39);
    if (ib) {
        struct IntuitionBase *IntuitionBase = (struct IntuitionBase *)ib;
        struct EasyStruct es = { sizeof(struct EasyStruct), 0, (UBYTE *)"Streets of Rage 2", (UBYTE *)"%s",
                                 (UBYTE *)ok[lang] };
        ULONG args[1] = { (ULONG)msg };
        EasyRequestArgs(NULL, &es, NULL, args);   /* inline z lokalną IntuitionBase (globalna jeszcze NULL) */
        CloseLibrary(ib);
    }
    return 0;
}

/* -------------------------------------------- alokacja + kopia ROM */

static int load_rom_fastram(const char *rom_path)
{
    rom_raw_size = ROM_SIZE + g_pagesize;
    rom_raw = AllocMem(rom_raw_size, MEMF_FAST | MEMF_CLEAR);
    if (!rom_raw) {
        nlog("[err] AllocMem ROM %lu B Fast nieudane\n", (unsigned long)rom_raw_size);
        return 1;
    }
    rom_base = (uint8_t*)(((ULONG)rom_raw + g_pagesize - 1) & ~(g_pagesize - 1));
    nlog("[alloc] ROM raw=%p aligned=%p (page %lu, %lu B Fast)\n",
         rom_raw, rom_base, (unsigned long)g_pagesize, (unsigned long)rom_raw_size);

    FILE *f = fopen(rom_path, "rb");
    if (!f) { nlog("[err] fopen %s nieudane\n", rom_path); return 2; }
    size_t rd = fread(rom_base, 1, ROM_SIZE, f);
    fclose(f);
    if (rd != ROM_SIZE && rd != ROM_SIZE / 2) {
        nlog("[err] ROM read %zu B (oczekiwane %u albo %u)\n", rd, ROM_SIZE / 2, ROM_SIZE);
        return 3;
    }
    if (rd == ROM_SIZE / 2) memcpy(rom_base + ROM_SIZE / 2, rom_base, ROM_SIZE / 2);   /* Ranger X: 1 MB, lustro */
    nlog("[rom] wczytano %zu B\n", rd);

    return 0;
}

static int alloc_game_ram(void)
{
    gram_raw_size = GRAM_SIZE + g_pagesize;
    gram_raw = AllocMem(gram_raw_size, MEMF_FAST | MEMF_CLEAR);
    if (!gram_raw) { nlog("[err] AllocMem game RAM %lu B Fast nieudane\n", (unsigned long)gram_raw_size); return 1; }
    gram_base = (uint8_t*)(((ULONG)gram_raw + g_pagesize - 1) & ~(g_pagesize - 1));
    nlog("[alloc] game RAM raw=%p aligned=%p\n", gram_raw, gram_base);
    return 0;
}

/* -------------------------------------------- MMU sprawdzenie */

static int check_mmu_lib(void)
{
    MMUBase = OpenLibrary("mmu.library", 40);
    if (!MMUBase) {
        nlog("[mmu] OpenLibrary('mmu.library', 40) FAIL\n");
        printf("Brak mmu.library (wersja 40+). Pobierz z Aminet: util/sys/MMULib.lha\n");
        printf("Rozpakuj do SYS:Libs/. Sposób C natywny tego wymaga.\n");
        return 1;
    }
    nlog("[mmu] mmu.library opened, version %u\n",
         (unsigned)MMUBase->lib_Version);

    g_pagesize = GetPageSize(DefaultContext());
    nlog("[mmu] PageSize = %lu B\n", (unsigned long)g_pagesize);
    if (g_pagesize < 0x1000 || (g_pagesize & (g_pagesize - 1))) {
        nlog("[mmu] PageSize dziwny – przerywam\n");
        return 2;
    }
    return 0;
}

/* -------------------------------------------- cleanup */

static void cleanup(void)
{
    if (LowLevelBase) {                 /* porty joysticka z powrotem do systemu */
        for (int p = 0; p < 2; p++)
            if (g_dev[p] >= DEV_JOY && g_jport[p] >= 0) SetJoyPortAttrs(g_jport[p], SJA_Reinitialize, TRUE, TAG_DONE);
        CloseLibrary(LowLevelBase); LowLevelBase = NULL;
    }
    if (KeymapBase) { CloseLibrary(KeymapBase); KeymapBase = NULL; }
    if (MMUBase) { CloseLibrary(MMUBase); MMUBase = NULL; }
    if (gram_raw) { FreeMem(gram_raw, gram_raw_size); gram_raw = NULL; gram_base = NULL; }
    if (rom_raw) { FreeMem(rom_raw, rom_raw_size); rom_raw = NULL; rom_base = NULL; }
    if (g_log) { fclose(g_log); g_log = NULL; }
}

/* -------------------------------------------- main */

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("usage: SoR2Native <rom_path>\n");
        return 2;
    }

    /* Log: domyślnie RAM:, albo LOG=ścieżka w argumentach (na WinUAE
       URBAN: leży na dysku PC – log przeżywa crash emulowanej Amigi). */
    const char *log_path = "RAM:sor2_native.log";
    extern int g_us_no_dead, g_us_writethrough, g_us_fetch_exit, g_us_z80_flag;
    int rotorvol_given = 0;
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], "LOG=", 4) == 0) log_path = argv[i] + 4;
        if (strncmp(argv[i], "HEARTBEAT=", 10) == 0) g_hb_path = argv[i] + 10;
        if (strncmp(argv[i], "HBEVERY=", 8) == 0 && atoi(argv[i] + 8) > 0) g_hb_every = (ULONG)atoi(argv[i] + 8);
        if (strncmp(argv[i], "REPORTSERVER=", 13) == 0) {   /* host[:port] serwera gier (zgłoszenia F10) */
            strncpy(g_report_host, argv[i] + 13, sizeof g_report_host - 1);
            char *c = strchr(g_report_host, ':');
            if (c) { *c = 0; g_report_port = atoi(c + 1); }
        }
        if (strcmp(argv[i], "NODEAD") == 0)       g_us_no_dead = 1;
        if (strcmp(argv[i], "TRACEFAULT") == 0)   g_us_trace_each = 1;
        if (strcmp(argv[i], "NOVBLANK") == 0)     g_vb_enabled = 0;
        if (strcmp(argv[i], "NOWINDOW") == 0)     g_window_on = 0;
        if (strcmp(argv[i], "CLUT") == 0) {
            /* SoR2 faza 4 (2.12.2026): plany wysokie z bitem 7 w zachowanym tle – przebieg
               wysoki znika (Amiga 2: render 6,17 -> 5,13 ms); NOHIBIT wyłącza */
            extern int md_render_hibit;
            g_clut = 1; md_render_hibit = 1;
            for (int k = 1; k < argc; k++) if (strcmp(argv[k], "NOHIBIT") == 0) md_render_hibit = 0;
        }
        if (strcmp(argv[i], "NOFAST") == 0)       g_fast_on = 0;
        if (strcmp(argv[i], "NOHALWAIT") == 0)    g_halwait_on = 0;
        if (strcmp(argv[i], "NOMDHAL") == 0)      g_us_md_hal = 0;
        if (strncmp(argv[i], "VBUS=", 5) == 0)    g_vb_period_us = (ULONG)atoi(argv[i] + 5);
        if (strcmp(argv[i], "WRITETHROUGH") == 0) g_us_writethrough = 1;
        if (strcmp(argv[i], "FETCHEXIT") == 0)    g_us_fetch_exit = 1;
        if (strcmp(argv[i], "Z80FLAG") == 0)      g_us_z80_flag = 1;
        if (strncmp(argv[i], "SOUND=", 6) == 0)   g_snd_dir = argv[i] + 6;
        if (strcmp(argv[i], "SNDOUT=PAULA") == 0) snd_use_ahi = 0;
        if (strcmp(argv[i], "SNDPRELOAD") == 0) { extern int snd_lazy_music; snd_lazy_music = 0; }
        if (strcmp(argv[i], "SNDOUT=AHI") == 0)   snd_use_ahi = 1;
        if (strcmp(argv[i], "SNDDUMP") == 0) {
            snd_dump_max = 22030UL * 20;
            snd_dump_buf = AllocMem(snd_dump_max, MEMF_ANY);
        }
        if (strcmp(argv[i], "SNDOUT=AUDIODEV") == 0) snd_use_ahi = 2;
        if (strcmp(argv[i], "NOSNAP") == 0) g_snap_disabled = 1;
        if (strcmp(argv[i], "NOVSYNC") == 0) g_novsync = 1;
        if (strcmp(argv[i], "NOMOVE16") == 0) g_move16 = 0;
        if (strcmp(argv[i], "NOCCLR") == 0) g_noclr = 1;
        if (strcmp(argv[i], "NOYIELD") == 0) g_yield_n = 0;
        if (strncmp(argv[i], "AUTOPAD=", 8) == 0) autopad_load(argv[i] + 8);
        if (strncmp(argv[i], "AUTOQUIT=", 9) == 0) g_autoquit = (ULONG)atol(argv[i] + 9);
        if (strncmp(argv[i], "SOR2DMG=", 8) == 0) g_dmg_from = (ULONG)atol(argv[i] + 8);
        if (strncmp(argv[i], "AUTOPOKE=", 9) == 0) autopoke_parse(argv[i] + 9);
        /* sterowanie (okno startowe, docs/LAUNCHER.md) */
        if (strcmp(argv[i], "CONTROL=KEYBOARD") == 0) g_control = CTL_KEYBOARD;
        if (strcmp(argv[i], "CONTROL=JOY1") == 0)     g_control = CTL_JOY2B;   /* 1 przycisk usunięty */
        if (strcmp(argv[i], "CONTROL=JOY2A") == 0)    g_control = CTL_JOY2A;
        if (strcmp(argv[i], "CONTROL=JOY2B") == 0)    g_control = CTL_JOY2B;
        if (strcmp(argv[i], "CONTROL=CD32") == 0)     g_control = CTL_CD32;
        if (strcmp(argv[i], "CONTROL=JOY") == 0)      g_control = CTL_JOY2B;
        if (strncmp(argv[i], "CONTROL2=", 9) == 0)    g_dev[1] = dev_parse(argv[i] + 9);
        if (strncmp(argv[i], "JOYPORT2=", 9) == 0)    g_jport[1] = atoi(argv[i] + 9) ? 1 : 0;
        if (strncmp(argv[i], "STARTKEY1=", 10) == 0)  g_startkey[0] = (UBYTE)strtoul(argv[i] + 10, NULL, 16);
        if (strncmp(argv[i], "STARTKEY2=", 10) == 0)  g_startkey[1] = (UBYTE)strtoul(argv[i] + 10, NULL, 16);
        if (strncmp(argv[i], "PADBTN2=", 8) == 0) {
            const char *s = argv[i] + 8;
            for (int a = 0; a < 5 && *s; a++) {
                int b = atoi(s); if (b >= 0 && b < 7) g_padbtn2[a] = (UBYTE)b;
                const char *c = strchr(s, ','); if (!c) break; s = c + 1;
            }
        }
        if (strncmp(argv[i], "KEYS=", 5) == 0) {      /* 9 kodów hex po przecinku */
            const char *s = argv[i] + 5;
            for (int a = 0; a < 9 && *s; a++) {
                g_keys[a] = (UBYTE)strtoul(s, NULL, 16);
                const char *c = strchr(s, ','); if (!c) break; s = c + 1;
            }
        }
        if (strncmp(argv[i], "KEY_NEXTWEAPON=", 15) == 0) g_keys[9] = (UBYTE)strtoul(argv[i] + 15, NULL, 16);
        if (strncmp(argv[i], "JOYPORT=", 8) == 0)   g_joyport = atoi(argv[i] + 8);
        if (strncmp(argv[i], "WEAPONHUD=", 10) == 0) g_weapon_hud = atoi(argv[i] + 10);
        if (strncmp(argv[i], "PADBTN=", 7) == 0) {        /* 5 indeksów przycisków pada */
            const char *s = argv[i] + 7;
            for (int a = 0; a < 5 && *s; a++) {
                int b = atoi(s); if (b >= 0 && b < 7) g_padbtn[a] = (UBYTE)b;
                const char *c = strchr(s, ','); if (!c) break; s = c + 1;
            }
        }
        if (strncmp(argv[i], "YIELD=", 6) == 0) g_yield_n = atoi(argv[i] + 6);
        if (strcmp(argv[i], "NOBCACHE") == 0) { extern int md_render_bcache; md_render_bcache = 0; }
        if (strcmp(argv[i], "NOBCOVER") == 0) { extern int md_render_bcover; md_render_bcover = 0; }
        if (strcmp(argv[i], "NOTOUCHSKIP") == 0) { extern int md_render_touchskip; md_render_touchskip = 0; }
        if (strcmp(argv[i], "NOACACHE") == 0) { extern int md_render_acache; md_render_acache = 0; }
        if (strcmp(argv[i], "SYSTEM=PAL") == 0)  g_system = 1;
        if (strcmp(argv[i], "SYSTEM=NTSC") == 0) g_system = 2;
        if (strcmp(argv[i], "SYSTEM=AUTO") == 0) g_system = 0;
        if (strcmp(argv[i], "SYSTEM=PAL60") == 0) g_system = 3;   /* RoboCop: PAL, VBlank 60 Hz z ekranu */
        if (strcmp(argv[i], "AUTOSTART") == 0)   g_autostart = 1;
        if (strcmp(argv[i], "FRAMESKIP=0") == 0) g_frameskip = 0;
        if (strncmp(argv[i], "BURN=", 5) == 0) g_burn_us = (ULONG)atoi(argv[i] + 5);
        if (strncmp(argv[i], "VDPDUMP=", 8) == 0) g_vdpdump = argv[i] + 8;
        if (strncmp(argv[i], "DUMPEVERY=", 10) == 0) g_dump_every = (ULONG)atoi(argv[i] + 10);
        if (strncmp(argv[i], "DUMPFROM=", 9) == 0) g_dump_from = (ULONG)atoi(argv[i] + 9);
        if (strcmp(argv[i], "NOFUSED") == 0) { extern int md_render_fused; md_render_fused = 0; }
        if (strcmp(argv[i], "NOPKEEP") == 0) { extern int md_render_pkeep; md_render_pkeep = 0; }
        if (strcmp(argv[i], "NOCUSKIP") == 0) { extern int md_render_cuskip; md_render_cuskip = 0; }
        if (strcmp(argv[i], "NOVCOL") == 0) md_render_vcol = 0;          /* kolumny R11 bit 2 drogą wzorcową */
        if (strcmp(argv[i], "NOBHCACHE") == 0) { extern int md_render_bhcache; md_render_bhcache = 0; }
        if (strcmp(argv[i], "HIBIT") == 0) { extern int md_render_hibit; md_render_hibit = 1; }
        if (strcmp(argv[i], "NOHIBIT") == 0) { extern int md_render_hibit; md_render_hibit = 0; }
        if (strcmp(argv[i], "NOWCACHE") == 0) { extern int md_render_wcache; md_render_wcache = 0; }
        if (strncmp(argv[i], "BAND=", 5) == 0) { extern int md_render_band; md_render_band = atoi(argv[i] + 5); }
        if (strcmp(argv[i], "NOROWMASK") == 0) { extern int md_render_rowmask; md_render_rowmask = 0; }
        if (strcmp(argv[i], "NOSPRLIMITS") == 0) { extern int md_render_spr_limits; md_render_spr_limits = 0; }
        if (strcmp(argv[i], "NOCHGMAP") == 0) { extern int md_render_chgmap; md_render_chgmap = 0; }
        if (strcmp(argv[i], "NOSPRLAYER") == 0) { extern int md_render_spr_layer; md_render_spr_layer = 0; }
        if (strcmp(argv[i], "NOSPRITES") == 0) { extern int md_render_nosprites; md_render_nosprites = 1; }
        if (strcmp(argv[i], "SPRNODRAW") == 0) { extern int md_dbg_spr_nodraw; md_dbg_spr_nodraw = 1; }
        if (strncmp(argv[i], "SPRBAND=", 8) == 0) { extern int md_render_spr_band; md_render_spr_band = atoi(argv[i] + 8); }
        if (strcmp(argv[i], "NOEMPTYSKIP") == 0) { extern int md_render_emptyskip; md_render_emptyskip = 0; }
        if (strncmp(argv[i], "ROTORVOL=", 9) == 0) { snd_rotor_vol = atoi(argv[i] + 9); rotorvol_given = 1; }   /* % */
        if (strcmp(argv[i], "ROTOR=REAL") == 0) snd_rotor_set = 10;   /* prawdziwy śmigłowiec */
        if (strcmp(argv[i], "ROTOR=MD") == 0)   snd_rotor_set = 9;
    }
    if (snd_rotor_set == 10 && !rotorvol_given) snd_rotor_vol = 100;   /* nagranie ma już właściwy poziom */
    input_build_keymap();
    g_weapon = weapon_default();
    KeymapBase = OpenLibrary("keymap.library", 37);        /* znaki w okienku zgłoszenia (F10) */
    {   /* katalog gry: user/bugNNN dla F10 (pełna ścieżka – proces tykacza nie ma PROGDIR:) */
        BPTR pd = GetProgramDir();
        if (!pd || !NameFromLock(pd, (STRPTR)g_gamedir, sizeof g_gamedir - 2)) strcpy(g_gamedir, "PROGDIR:");
        int gl = strlen(g_gamedir);
        if (gl && g_gamedir[gl - 1] != ':' && g_gamedir[gl - 1] != '/') { g_gamedir[gl] = '/'; g_gamedir[gl + 1] = 0; }
    }
    players_setup();
    if (g_dev[0] >= DEV_JOY || g_dev[1] >= DEV_JOY) {
        LowLevelBase = OpenLibrary("lowlevel.library", 40);
        /* typ portu na stałe: port myszy bez tego bywa rozpoznany jako mysz */
        for (int p = 0; p < 2 && LowLevelBase; p++)
            if (g_dev[p] >= DEV_JOY)
                SetJoyPortAttrs(g_jport[p], SJA_Type, g_dev[p] == DEV_CD32 ? SJA_TYPE_GAMECTLR : SJA_TYPE_JOYSTK, TAG_DONE);
    }
    g_snap_on = g_window_on && !g_snap_disabled;
    g_snap_idx[0] = (uint8_t *)(((ULONG)g_snap_raw + 4095) & ~4095UL);
    g_snap_idx[1] = g_snap_idx[0] + SCR_W * SCR_H;
    g_ls = (md_line_state_t *)(g_snap_idx[1] + SCR_W * SCR_H);   /* 2 × 71680 B od strony: wyrównane do 16 */
    /* Bufory klatki write-through (faza 4, 1.12.2026): zapis renderu bez odczytu linii przy
       chybieniu (copyback czyta 16 B przed zapisem). renderbench WT: 9,70 → 9,03 ms. Opcja NOWT. */
    {
        extern ULONG g_us_wt_addr, g_us_wt_size;
        int nowt = 0;
        for (int i = 2; i < argc; i++) if (0 == strcmp(argv[i], "NOWT")) nowt = 1;
        if (!nowt) { g_us_wt_addr = (ULONG)g_snap_idx[0];
                     g_us_wt_size = (2 * SCR_W * SCR_H + MD_LS_MAX * sizeof(md_line_state_t) + 4095) & ~4095UL; }
    }
    if (!(SysBase->AttnFlags & (AFF_68040 | AFF_68060))) g_move16 = 0;   /* MOVE16 tylko 040/060 */
    g_log = fopen(log_path, "w");
    nlog("[boot] Urban Strike native skeleton 0.1\n");
    nlog("[ctl] gracz 1: urządzenie %d port %d, gracz 2: urządzenie %d port %d, klawiatura gracza %d\n",
         g_dev[0], g_jport[0], g_dev[1], g_jport[1], g_kb_player + 1);

    int rc = 0;
    /* Pamięć przed startem gry (3.12.2026): przy ok. 7–8 MB wolnej pamięci Fast gra kończyła się
       po 1 s („NIEZNANA instrukcja uprzywilejowana”), a raz wywróciła cały system (Amiga 1).
       Gra zajmuje ok. 8,5 MB bez muzyki; utwory muzyki (3–14 MB, najwyżej 2 naraz) wczytują się
       tylko, gdy jest miejsce. Próg z zapasem: 16 MB wolnej pamięci Fast, blok co najmniej 4 MB.
       MEMTEST=<KB> (opcja testowa): sprawdzenie liczy tak, jakby wolnych było tyle KB – okno
       komunikatu bez zajmowania pamięci systemu. */
    if (argc >= 3 && 0 == strcmp(argv[2], "bootstart") && !mem_check(argc, argv)) { rc = 13; goto out; }
    /* check_mmu_lib ustala g_pagesize – alokacje muszą być po nim. */
    if (check_mmu_lib())             { rc = 12; goto out; }
    if (load_rom_fastram(argv[1])) { rc = 10; goto out; }
    if (alloc_game_ram())            { rc = 11; goto out; }

    nlog("[boot] Wszystkie podstawy OK.\n");

    /* Sesja 2: konfiguracja MMU – tworzymy kontekst z naszymi mapowaniami,
       ale go NIE aktywujemy (bez bus error handlera MMU_INVALID skończyłoby
       Guru). To tylko walidacja że API działa i mapowania są akceptowane. */
    extern struct MMUContext *us_mmu_create_context(void*, void*);
    extern struct MMUContext *us_mmu_create_io_only_context(void);
    extern void us_mmu_destroy_context(void);
    extern void us_mmu_dump_properties(struct MMUContext *);
    extern int  us_bus_err_install(struct MMUContext *);
    extern void us_bus_err_remove(void);
    extern void us_bus_err_dump(FILE *);
    extern void bus_err_asm_entry(void);
    extern void bus_err_c_handler(void *);

    /* Log adresów kluczowych funkcji – żeby PC w SmartCrash można było
       zdekodować do nazwy. Główny punkt odniesienia to &main. */
    nlog("[addr] &main=%p &us_bus_err_install=%p\n",
         (void*)&main, (void*)&us_bus_err_install);
    nlog("[addr] &bus_err_asm_entry=%p &bus_err_c_handler=%p\n",
         (void*)&bus_err_asm_entry, (void*)&bus_err_c_handler);

    const char *mode = (argc >= 3) ? argv[2] : "default";
    int do_activate  = (0 == strcmp(mode, "activate"));
    int do_hooktest  = (0 == strcmp(mode, "hooktest"));
    int do_enteronly = (0 == strcmp(mode, "enteronly"));
    int do_hookenter = (0 == strcmp(mode, "hookenter"));
    int do_probes    = (0 == strcmp(mode, "probes"));
    int do_fullctx   = (0 == strcmp(mode, "fullctx"));
    int do_jumpstart = (0 == strcmp(mode, "jumpstart"));
    int do_jumpstart_wd = (0 == strcmp(mode, "jumpstart_wd"));
    int do_bootstart = (0 == strcmp(mode, "bootstart"));
    int do_sysinfo   = (0 == strcmp(mode, "sysinfo"));
    int do_loggertest = (0 == strcmp(mode, "loggertest"));
    int do_faultbench = (0 == strcmp(mode, "faultbench"));

    /* vdptest <stan VDP> <wyjście>: renderer na Amidze dla zrzutu VDPDUMP/US_VDPDUMP –
       zapis indeksów 320×224 (szybki, potem wzorcowy) do porównania z PC (US_VDPLOAD). */
    if (0 == strcmp(mode, "vdptest") && argc >= 5) {
        md_init(rom_base, ROM_SIZE);
        FILE *vf = fopen(argv[3], "rb");
        static uint8_t fi[320 * 224], si[320 * 224];
        if (vf && fread(md.vdp.regs, 1, 24, vf) == 24 && fread(md.vdp.vsram, 1, 0x50, vf) == 0x50 &&
            fread(md.vdp.cram, 1, 0x80, vf) == 0x80 && fread(md.vdp.vram, 1, 0x10000, vf) == 0x10000) {
            extern uint16_t md_tile_ver[2048];
            for (int i = 0; i < 2048; i++) md_tile_ver[i]++;
            md_render_frame(fi);
            md_render_frame_slow(si);
            int diff = 0;
            for (int i = 0; i < 320 * 224; i++) diff += fi[i] != si[i];
            FILE *of = fopen(argv[4], "wb");
            if (of) { fwrite(fi, 1, sizeof fi, of); fwrite(si, 1, sizeof si, of); fclose(of); }
            printf("vdptest: fast/slow differ %d\n", diff);
        } else printf("vdptest: cannot read %s\n", argv[3]);
        if (vf) fclose(vf);
        goto out;
    }

    /* renderbench <przedrostek> <klatek> <powtórzeń> (faza 4, stała scena, 1.12.2026):
       zrzuty DUMPEVERY=1 (<przedrostek>_NN.bin: rejestry, VSRAM, CRAM, VRAM, klatka, RAM gry)
       wczytane do pamięci, potem po kolei: stan → symulacja HBlanku → md_render_frame_lines,
       jak w grze. Zmienione 32-bajtowe bloki VRAM podbijają md_tile_ver (jak zapisy VDP).
       Czasy (E-Clock) tylko renderu, z podziałem na etapy sond. */
    if (0 == strcmp(mode, "renderbench") && argc >= 6) {
        enum { DSZ = 24 + 0x50 + 0x80 + 0x10000 + SCR_W * SCR_H + 0x10000 + 4 };
        int nf = atoi(argv[4]), reps = atoi(argv[5]);
        if (nf < 1) nf = 1;
        if (nf > 60) nf = 60;
        if (reps < 1) reps = 1;
        struct MsgPort *tp = CreateMsgPort();
        struct timerequest *tr = tp ? (struct timerequest *)CreateIORequest(tp, sizeof(*tr)) : NULL;
        if (!tr || OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)tr, 0)) { printf("renderbench: timer\n"); goto out; }
        TimerBase = tr->tr_node.io_Device;
        uint8_t *dumps = AllocVec((ULONG)nf * DSZ, MEMF_ANY);
        uint8_t *ram = AllocVec(0x10000, MEMF_ANY | MEMF_CLEAR);
        /* WT: bufor klatki na stronach write-through (bez odczytu linii przy chybionym zapisie) */
        int wt = 0;
        for (int i = 6; i < argc; i++) if (0 == strcmp(argv[i], "WT")) wt = 1;
        const ULONG ob_sz = (SCR_W * SCR_H + 4095) & ~4095UL;
        uint8_t *outb_raw = AllocVec(ob_sz + 4096, MEMF_ANY);
        uint8_t *outb = outb_raw ? (uint8_t *)(((ULONG)outb_raw + 4095) & ~4095UL) : NULL;
        if (outb && wt && MMUBase) {
            struct MMUContext *dc = DefaultContext();
            if (SetProperties(dc, 0, MAPP_COPYBACK, (ULONG)outb, ob_sz, TAG_DONE)) { RebuildTree(dc); CacheClearU(); }
            else { printf("renderbench: WT SetProperties FAIL\n"); wt = 0; }
        }
        uint8_t *outc = AllocVec(SCR_W * SCR_H + 16, MEMF_ANY);
        int check = argc >= 7 && 0 == strcmp(argv[6], "CHECK");
        ULONG ndiff_frames = 0, ndiff_px = 0;
        int ok = dumps && ram && outb && outc;
        for (int k = 0; ok && k < nf; k++) {
            char name[300];
            snprintf(name, sizeof name, "%s_%02d.bin", argv[3], k);
            FILE *f = fopen(name, "rb");
            if (!f || fread(dumps + (ULONG)k * DSZ, 1, DSZ, f) != DSZ) { printf("renderbench: %s\n", name); ok = 0; }
            if (f) fclose(f);
        }
        if (ok) {
            md_init(rom_base, ROM_SIZE);
            md.ram = ram;
            extern uint16_t md_tile_ver[2048];
            extern uint8_t md_tile_dirty[2048];
            ULONG t_hint = 0, t_lim = 0;
            ULONG tot = 0, tmin = 0xFFFFFFFFUL, tmax = 0, st[8] = {0}, n = 0, nfast = 0;
            md_render_probe = render_probe;
            extern uint32_t md_stat_bc_redraw, md_stat_ac_redraw;
            uint32_t bc_r0 = 0, ac_r0 = 0;
            for (int rp = 0; rp < reps; rp++) {
                if (rp == 1) { bc_r0 = md_stat_bc_redraw; ac_r0 = md_stat_ac_redraw; }
                for (int k = 0; k < nf; k++) {
                    const uint8_t *d = dumps + (ULONG)k * DSZ;
                    memcpy(md.vdp.regs, d, 24);
                    memcpy(md.vdp.vsram, d + 24, 0x50);
                    memcpy(md.vdp.cram, d + 24 + 0x50, 0x80);
                    const uint8_t *nv = d + 24 + 0x50 + 0x80;
                    for (int b = 0; b < 2048; b++)
                        if (memcmp(md.vdp.vram + b * 32, nv + b * 32, 32)) { memcpy(md.vdp.vram + b * 32, nv + b * 32, 32); md_tile_ver[b]++; md_tile_dirty[b] = 1; }
                    memcpy(ram, nv + 0x10000 + SCR_W * SCR_H, 0x10000);
                    md.vdp.gen++;
                    int vis = (md.vdp.regs[1] & 0x08) ? 240 : 224;
                    struct EClockVal hh0, hh1;
                    ReadEClock(&hh0);
                    md_hint_frame(g_ls, vis);
                    ReadEClock(&hh1);
                    if (rp > 0) t_hint += hh1.ev_lo - hh0.ev_lo;
                    memcpy(md.vdp.cram, g_ls[0].cram, 0x80);
                    md_render_palette(g_snap_pal[0]);
                    for (int i = 0; i < 10; i++) g_probe_t[i] = 0;
                    struct EClockVal t0, t1;
                    ULONG fast0 = md_stat_lines_fast;
                    ReadEClock(&t0);
                    md_render_frame_lines(outb, g_ls, vis);
                    ReadEClock(&t1);
                    if (check && rp == 1) {                /* CHECK: stara droga (B wysoki z VRAM, pełny przegląd) */
                        extern int md_render_bhcache, md_render_hnscan;
                        extern int md_render_hibit;
                        int hb = md_render_hibit;
                        extern int md_render_wcache;
                        extern int md_render_band;
                        int bd = md_render_band;
                        extern int md_render_chgmap, md_render_rowmask;
                        md_render_bhcache = 0; md_render_hnscan = 1; md_render_hibit = 0; md_render_wcache = 0; md_render_band = 0;
                        md_render_chgmap = 0; md_render_rowmask = 0;
                        md_render_frame_lines(outc, g_ls, vis);
                        md_render_bhcache = 1; md_render_hnscan = 0; md_render_hibit = hb; md_render_wcache = 1; md_render_band = bd;
                        md_render_chgmap = 1; md_render_rowmask = 1;
                        int dd = 0;
                        for (int i = 0; i < SCR_W * vis; i++) dd += (outb[i] & 0x7F) != outc[i];
                        if (dd) { ndiff_frames++; ndiff_px += (ULONG)dd; }
                    }
                    if (rp == 0) continue;                 /* pierwszy obieg: rozgrzanie pamięci podręcznych */
                    ULONG t = t1.ev_lo - t0.ev_lo;
                    tot += t; n++;
                    if (t < tmin) tmin = t;
                    if (t > tmax) tmax = t;
                    if (md_stat_lines_fast != fast0 && g_probe_t[6] && g_probe_t[7]) {
                        nfast++;
                        st[0] += g_probe_t[0] - t0.ev_lo; st[1] += g_probe_t[6] - g_probe_t[0];
                        st[2] += g_probe_t[7] - g_probe_t[6]; st[3] += g_probe_t[1] - g_probe_t[7];
                        st[4] += g_probe_t[2] - g_probe_t[1]; st[5] += g_probe_t[3] - g_probe_t[2];
                        st[6] += g_probe_t[4] - g_probe_t[3]; st[7] += g_probe_t[5] - g_probe_t[4];
                        if (g_probe_t[8] && g_probe_t[9]) t_lim += g_probe_t[9] - g_probe_t[8];
                    }
                }
            }
#define US_(x) ((unsigned long)((x) * 1000UL / 709UL))
            if (n) {
                printf("renderbench: %lu klatek (%d x %d, bez 1. obiegu), szybka droga %lu\n", n, nf, reps - 1, nfast);
                printf("  render srednio %lu us, min %lu, max %lu\n", US_(tot / n), US_(tmin), US_(tmax));
                if (nfast)
                    printf("  przygotowanie %lu, aktual. B %lu, aktual. A %lu, B+A nisko %lu, A nisko/okno %lu,\n"
                           "  sprite'y nisko %lu, plany wysoko %lu, sprite'y wysoko %lu (us)\n",
                           US_(st[0] / nfast), US_(st[1] / nfast), US_(st[2] / nfast), US_(st[3] / nfast),
                           US_(st[4] / nfast), US_(st[5] / nfast), US_(st[6] / nfast), US_(st[7] / nfast));
                nlog("[renderbench] %s: %lu klatek, render %lu us (min %lu max %lu)\n", argv[3], n, US_(tot / n), US_(tmin), US_(tmax));
                printf("  md_hint_frame (migawka linii + HBlank) %lu us\n", US_(t_hint / n));
                if (check) printf("  CHECK (stara droga): klatek z roznicami %lu, pikseli %lu\n", ndiff_frames, ndiff_px);
                { extern uint32_t md_dbg_cu_rows[2], md_dbg_cu_cells[2];
                  unsigned long nr_ = (unsigned long)reps * (unsigned long)nf;   /* wszystkie rendery z obiegiem 0 */
                  printf("  sprawdzone na render: wiersze B %lu A %lu, komorki B %lu A %lu\n",
                         (unsigned long)md_dbg_cu_rows[0] / nr_, (unsigned long)md_dbg_cu_rows[1] / nr_,
                         (unsigned long)md_dbg_cu_cells[0] / nr_, (unsigned long)md_dbg_cu_cells[1] / nr_); }
                { extern uint32_t md_dbg_spr_cells;
                  printf("  komorek sprite'ow narysowanych na render: %lu\n",
                         (unsigned long)md_dbg_spr_cells / ((unsigned long)reps * (unsigned long)nf));
                  if (nfast) printf("  limity sprite'ow (sprite_limits) %lu us\n", US_(t_lim / nfast)); }
                printf("  przerysowanych komorek na klatke: B %lu, A %lu\n",
                       (unsigned long)((md_stat_bc_redraw - bc_r0) / n), (unsigned long)((md_stat_ac_redraw - ac_r0) / n));
                extern int md_dbg_winl, md_dbg_wc, md_dbg_hc, md_dbg_hrows_a, md_dbg_hrows_b, md_dbg_hl_a, md_dbg_hl_b, md_dbg_bhigh;
                printf("  ostatnia klatka: plan %dx%d komorek, wiersze z wysokimi A %d B %d, linie wysokie A %d B %d (B wys. %d), linie okna %d\n",
                       md_dbg_wc, md_dbg_hc, md_dbg_hrows_a, md_dbg_hrows_b, md_dbg_hl_a, md_dbg_hl_b, md_dbg_bhigh, md_dbg_winl);
            }
#undef US_
            FILE *of = fopen("RAM:renderbench.raw", "wb");    /* ostatnia klatka (indeksy + paleta) */
            if (of) { fwrite(outb, 1, SCR_W * SCR_H, of); fwrite(g_snap_pal[0], 4, 64, of); fclose(of); }
        }
        if (outb && wt && MMUBase) {
            struct MMUContext *dc = DefaultContext();
            SetProperties(dc, MAPP_COPYBACK, MAPP_COPYBACK, (ULONG)outb, ob_sz, TAG_DONE);
            RebuildTree(dc); CacheClearU();
        }
        if (outb_raw) FreeVec(outb_raw);
        if (outc) FreeVec(outc);
        if (ram) FreeVec(ram);
        if (dumps) FreeVec(dumps);
        md_render_probe = 0;
        CloseDevice((struct IORequest *)tr); DeleteIORequest((struct IORequest *)tr); DeleteMsgPort(tp);
        TimerBase = NULL;
        goto out;
    }

    if (do_faultbench) {
        /* Koszt jednego faultu (hook mmu.library + md_write/md_read) na tym CPU:
           N zapisów słowa do $C00000 (port danych VDP) i N odczytów $A10001. */
        extern struct MMUContext *us_mmu_create_io_only_context(void);
        extern void us_mmu_destroy_context(void);
        extern int  us_bus_err_install(struct MMUContext *);
        extern void us_bus_err_remove(void);
        struct MsgPort *tp = CreateMsgPort();
        struct timerequest *tr = tp ? (struct timerequest *)CreateIORequest(tp, sizeof(*tr)) : NULL;
        if (!tr || OpenDevice("timer.device", UNIT_MICROHZ, (struct IORequest *)tr, 0)) { nlog("[fb] timer FAIL\n"); goto out; }
        TimerBase = tr->tr_node.io_Device;
        md_init(rom_base, ROM_SIZE); md.ram = gram_base;
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx || us_bus_err_install(ctx) != 0) { nlog("[fb] ctx/hook FAIL\n"); goto out; }
        const ULONG N = 5000;
        struct EClockVal t0, t1, t2, t3;
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            ReadEClock(&t0);
            for (ULONG i = 0; i < N; i++) *(volatile UWORD *)0x00C00000UL = (UWORD)i;
            ReadEClock(&t1);
            volatile UBYTE sink = 0;
            for (ULONG i = 0; i < N; i++) sink += *(volatile UBYTE *)0x00A10001UL;
            ReadEClock(&t2);
            for (ULONG i = 0; i < N; i++) *(volatile UWORD *)0x00C00004UL = 0x8F02;
            ReadEClock(&t3);
            LeaveMMUContext(FindTask(NULL));
            (void)sink;
        }
        us_bus_err_remove();
        us_mmu_destroy_context();
        nlog("[faultbench] N=%lu: zapis $C00000 %lu us/fault, odczyt $A10001 %lu us/fault, zapis $C00004 %lu us/fault (HAL %s)\n",
             (unsigned long)N,
             (unsigned long)(((t1.ev_lo - t0.ev_lo) * 1000UL / 709UL) / N),
             (unsigned long)(((t2.ev_lo - t1.ev_lo) * 1000UL / 709UL) / N),
             (unsigned long)(((t3.ev_lo - t2.ev_lo) * 1000UL / 709UL) / N),
             g_us_md_hal ? "md/" : "stuby");
        CloseDevice((struct IORequest *)tr); DeleteIORequest((struct IORequest *)tr); DeleteMsgPort(tp);
        TimerBase = NULL;
        printf("Faultbench OK. Zobacz RAM:sor2_native.log.\n");
        goto out;
    }

    if (do_loggertest) {
        const char *trace_path = "RAM:sor2_trace.log";
        for (int i = 1; i < argc; i++)
            if (strncmp(argv[i], "TRACE=", 6) == 0) trace_path = argv[i] + 6;
        nlog("[loggertest] logger → %s\n", trace_path);
        if (logger_start(trace_path) != 0) { nlog("[loggertest] start FAIL\n"); goto out; }
        for (ULONG i = 0; i < 300; i++) {
            fault_log[i].fault_addr = 0x00C00004UL + (i & 3);
            fault_log[i].return_pc  = 0x1000 + i * 2;
            fault_log[i].data       = 0x8000 | i;
            fault_log[i].flags_lo   = (UWORD)(i & 1);
            fault_log_count = i + 1;
            if ((i % 50) == 49) Delay(2);
        }
        for (ULONG i = 0; i < 5; i++) {
            g_priv_ring_pc[i] = 0x234 + i; g_priv_ring_op[i] = (8UL << 16) | 0x4E66;
            g_priv_ring_count = i + 1;
        }
        Delay(10);
        logger_stop();
        nlog("[loggertest] done=%d, wpisów F=%lu P=%lu\n", g_logger_done,
             (unsigned long)fault_log_count, (unsigned long)g_priv_ring_count);
        printf("Loggertest OK.\n");
        goto out;
    }

    if (do_sysinfo) {
        /* Czy strona 0 Chip RAM da się zastąpić cieniem ROM-u z wszytym
           ExecBase? Potrzebne: SysBase poza $0-$FFF, co żyje w $100-$FFF, VBR. */
        extern ULONG us_get_vbr_super(void);
        ULONG vbr = Supervisor((ULONG (*)())us_get_vbr_super);
        nlog("[sysinfo] SysBase=%p ThisTask=%p VBR=$%08lX AttnFlags=$%04X\n",
             (void*)SysBase, (void*)SysBase->ThisTask, (unsigned long)vbr,
             (unsigned)SysBase->AttnFlags);
        nlog("[sysinfo] MaxLocMem=$%08lX (koniec Chip)\n",
             (unsigned long)SysBase->MaxLocMem);
        nlog("[sysinfo] SysStk %p..%p  Cold/Cool/Warm=%p/%p/%p KickMem=%p\n",
             SysBase->SysStkLower, SysBase->SysStkUpper,
             SysBase->ColdCapture, SysBase->CoolCapture, SysBase->WarmCapture,
             SysBase->KickMemPtr);
        {
            struct MemHeader *mh;
            for (mh = (struct MemHeader *)SysBase->MemList.lh_Head;
                 mh->mh_Node.ln_Succ; mh = (struct MemHeader *)mh->mh_Node.ln_Succ) {
                nlog("[sysinfo] MemHeader '%s' attr=$%04X lower=%p upper=%p first=%p free=%lu\n",
                     mh->mh_Node.ln_Name ? mh->mh_Node.ln_Name : "?",
                     (unsigned)mh->mh_Attributes, mh->mh_Lower, mh->mh_Upper,
                     (void*)mh->mh_First, (unsigned long)mh->mh_Free);
            }
            int lowdata = 0;
            for (int i = 0; i < 16; i++)
                if ((ULONG)SysBase->IntVects[i].iv_Data < 0x1000 && SysBase->IntVects[i].iv_Data)
                    lowdata++;
            nlog("[sysinfo] IntVects z iv_Data w stronie 0: %d; tc_SPLower=%p tc_SPUpper=%p\n",
                 lowdata, SysBase->ThisTask->tc_SPLower, SysBase->ThisTask->tc_SPUpper);
        }
        const volatile UBYTE *p0 = (const volatile UBYTE *)0;
        ULONG nz_vec = 0, nz_rest = 0;
        for (ULONG i = 0; i < 0x100; i++)   if (p0[i]) nz_vec++;
        for (ULONG i = 0x100; i < 0x1000; i++) if (p0[i]) nz_rest++;
        nlog("[sysinfo] strona 0: niezerowe bajty $0-$FF: %lu, $100-$FFF: %lu\n",
             (unsigned long)nz_vec, (unsigned long)nz_rest);
        nlog("[sysinfo] $0=$%08lX $4(ExecBase)=$%08lX $8=$%08lX\n",
             (unsigned long)*(volatile ULONG*)0, (unsigned long)*(volatile ULONG*)4,
             (unsigned long)*(volatile ULONG*)8);
        for (ULONG i = 0x100; i < 0x1000; i += 0x100) {
            ULONG nz = 0;
            for (ULONG j = 0; j < 0x100; j++) if (p0[i + j]) nz++;
            if (nz) nlog("[sysinfo]   $%03lX-$%03lX: %lu niezerowych\n",
                         (unsigned long)i, (unsigned long)(i + 0xFF), (unsigned long)nz);
        }
        printf("Sysinfo OK. Zobacz RAM:sor2_native.log.\n");
        goto out;
    }

    if (do_jumpstart_wd) {
        /* Test watchdog+trampoline na kontrolowanym kodzie.
           Wstawiamy do $1000 pętlę: `move.b ($A10001).l, d1 ; bra.s -8` –
           nieskończenie faultuje. Watchdog=5 → po 5 faultach hook modyfikuje
           exd_ReturnPC → trampoline → LeaveMMU + longjmp → wracamy do C.
           Jeśli to zadziała, mechanizm wyjścia jest bezpieczny. */
        ULONG limit = 5;
        if (argc >= 4) { limit = (ULONG)atoi(argv[3]); if (!limit) limit = 5; }

        nlog("[jumpstart_wd] >>> watchdog test: pętla faultów + trampoline <<<\n");
        nlog("[jumpstart_wd] watchdog = %lu\n", (unsigned long)limit);

        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) { rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            us_mmu_destroy_context();
            rc = 14; goto out;
        }

        /* Pętla w rom_base+$1000:
             $1000: move.b (0x00A10001).l, d1   (6 B)
             $1006: bra.s  $1000                (2 B, offset -8)
           Nigdy nie wraca – wyjście tylko przez trampoline. */
        UBYTE *code = rom_base + 0x1000;
        static const UBYTE test_code[] = {
            0x12, 0x39, 0x00, 0xA1, 0x00, 0x01,  /* move.b (abs.l), d1 */
            0x60, 0xF8                           /* bra.s -8 (do move.b) */
        };
        memcpy(code, test_code, sizeof(test_code));
        CacheClearE(code, sizeof(test_code), CACRF_ClearI | CACRF_ClearD);

        g_us_fault_limit     = limit;
        g_us_fault_counter   = 0;
        g_us_exit_fired      = 0;
        g_us_exit_trampoline = (ULONG)&us_bootstart_exit_c;
        nlog("[jumpstart_wd] exit_c=%p (biblioteka wywoła w user mode przez EXDF_CALL)\n",
             (void*)&us_bootstart_exit_c);
        fflush(g_log);

        void (*target)(void) = (void (*)(void))0x00001000UL;
        int from_longjmp = setjmp(g_bootstart_jmp);
        if (from_longjmp == 0) {
            struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
            if (prev) {
                target();   /* nigdy nie wraca normalnie */
                LeaveMMUContext(FindTask(NULL));
                nlog("[jumpstart_wd] UPS: target() wrócił RTS-em\n");
            } else {
                nlog("[jumpstart_wd] EnterMMUContext FAIL\n");
            }
        } else {
            LeaveMMUContext(FindTask(NULL));
            nlog("[jumpstart_wd] wyjście przez EXDF_CALL po %lu faultach, Leave OK\n",
                 (unsigned long)g_us_fault_counter);
        }

        us_bus_err_remove();
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[jumpstart_wd] kontekst zwolniony.\n");
        printf("JumpstartWD zakończony. Zobacz RAM:sor2_native.log.\n");
        goto out;
    }

    if (do_bootstart) {
        /* BOOTSTART: skok do PC=$200 (prawdziwy reset vector Urban Strike).
           Kod gry nigdy nie wraca RTS-em, więc używamy watchdog: po N faultach
           hook modyfikuje exd_ReturnPC na trampoline, która odtwarza SP,
           wywołuje LeaveMMUContext i longjmp – wraca do setjmp tu.
           Log pokaże każdy fault: adres + PC kodu MD → od razu wiemy,
           które sekwencje dostępu do sprzętu gra wywołuje na starcie. */
        ULONG limit = 50;   /* watchdog na faulty */
        ULONG wd_ms = 2000; /* watchdog czasowy */
        if (argc >= 4) { limit = (ULONG)atoi(argv[3]); if (limit == 0) limit = 50; }
        if (argc >= 5) { wd_ms = (ULONG)atoi(argv[4]); if (wd_ms == 0) wd_ms = 2000; }

        nlog("[bootstart] >>> REAL JSR do PC=$200 (Urban Strike reset) <<<\n");
        nlog("[bootstart] watchdog = %lu faultów / %lu ms\n",
             (unsigned long)limit, (unsigned long)wd_ms);

        /* Strona-cień $0-$FFF: Amiga $0-$FF (wektory CPU 0-63 + ExecBase@$4)
           + ROM $100-$FFF (nagłówek MD, kod startowy Segi). */
        /* Dźwięk (SoR2, D3): nagrania z SOUND=katalog (index.txt + *.snd), przed łatkami –
           od g_snd_on zależy łatka komendy $40192. Bez SOUND= cisza. */
        if (g_snd_dir) {
            int n = snd_load(g_snd_dir);
            g_snd_on = n > 0;
            nlog("[snd] %s: %d nagrań, %lu KB%s\n", g_snd_dir, n,
                 (unsigned long)(snd_loaded_bytes >> 10), n > 0 ? "" : " – cisza");
        }

        ULONG p0_raw_size = 2 * g_pagesize;
        UBYTE *p0_raw = AllocMem(p0_raw_size, MEMF_FAST | MEMF_CLEAR);
        if (!p0_raw) { rc = 16; goto out; }
        UBYTE *p0 = (UBYTE*)(((ULONG)p0_raw + g_pagesize - 1) & ~(g_pagesize - 1));
        {
            const volatile UBYTE *chip0 = (const volatile UBYTE *)0;
            for (ULONG i = 0; i < 0x100; i++) p0[i] = chip0[i];
            memcpy(p0 + 0x100, rom_base + 0x100, 0x1000 - 0x100);
            CacheClearE(p0, 0x1000, CACRF_ClearI | CACRF_ClearD);
        }
        g_us_page0_shadow = p0;
        nlog("[bootstart] strona-cień @%p: $4=%08lX (ExecBase), $200=%02X%02X (tst.l)\n",
             p0, (unsigned long)*(ULONG*)(p0 + 4), p0[0x200], p0[0x201]);

        /* Łatka HAL wait (RoboCop): pętla $18A438 `tst.b $FF0072 ; beq.b *-6` (8 B)
           → `jsr us_hal_waitflag_asm.l ; nop`. Jedno miejsce – woła je cała gra
           przez procedurę $18A3E2. Zaślepka asm zjada 10 B (jsr + 2× nop) w Urban
           Strike; tu 8 B, więc nop tylko jeden (adres powrotu = $18A43E: rts). */
        /* Contra: łatki w kopii ROM-u (każda z kontrolą oczekiwanych bajtów).
           Strona-cień p0 ($0-$FFF) ma własną kopię ROM-u $100-$FFF – łatki w tym
           zakresie trzeba wpisać do obu. */
        {
            /* suma kontrolna ROM-u: $348 beq.w $400 → bra.w $400 (łatki zmieniają sumę);
               $348 leży w stronie-cieniu – wpis też do p0 */
            static const UBYTE pat[4] = SOR2_CHK_PAT, nw[4] = SOR2_CHK_NEW;
            UBYTE *c = rom_base + SOR2_CHK_SITE;
            if (memcmp(c, pat, 4) == 0) {
                memcpy(c, nw, 4);
                memcpy(p0 + SOR2_CHK_SITE, c, 4);
                nlog("[bootstart] patch $%06lX suma ROM-u (beq.w → bra.w)\n", (unsigned long)SOR2_CHK_SITE);
            } else nlog("[bootstart] UWAGA: $%06lX nie jest beq.w $400\n", (unsigned long)SOR2_CHK_SITE);
        }
        {
            /* Sterownik dźwięku Mucom-MD ($40000): bez emulacji YM2612 / Z80 wyłączony.
               $40000 / $40004 / $4000C (bra.w) → rts. Komenda $40008 (bra.w $40192): przy dźwięku
               $40192 → jmp _us_snd_api_asm (nagrania + Paula, D3), bez dźwięku $40008 → moveq #0,d0 ; rts. */
            static const UBYTE pe[2] = SOR2_SND_ENT_PAT;
            static const ULONG ent[4] = { SOR2_SND_PLAY, SOR2_SND_PLAY2, SOR2_SND_INIT, SOR2_SND_CMD };
            for (int k = 0; k < 4; k++) {
                UBYTE *c = rom_base + ent[k];
                if (memcmp(c, pe, 2) != 0) { nlog("[bootstart] UWAGA: $%06lX nie jest bra.w\n", (unsigned long)ent[k]); continue; }
                if (ent[k] == SOR2_SND_CMD) {
                    if (g_snd_on) {
                        extern void us_snd_api_asm(void);
                        UBYTE *h = rom_base + SOR2_SND_CMD_H;
                        ULONG ta = (ULONG)us_snd_api_asm;
                        if (h[0] != 0x40 || h[1] != 0xE7) { nlog("[bootstart] UWAGA: $%06lX nie jest move sr,-(a7)\n", (unsigned long)SOR2_SND_CMD_H); continue; }
                        h[0] = 0x4E; h[1] = 0xF9;
                        h[2] = (UBYTE)(ta >> 24); h[3] = (UBYTE)(ta >> 16); h[4] = (UBYTE)(ta >> 8); h[5] = (UBYTE)ta;
                        CacheClearE(h, 6, CACRF_ClearI | CACRF_ClearD);
                        nlog("[bootstart] patch $%06lX komenda dźwięku → jmp %p\n", (unsigned long)SOR2_SND_CMD_H, (void *)ta);
                        continue;
                    }
                    c[0] = 0x70; c[1] = 0x00; c[2] = 0x4E; c[3] = 0x75;
                }
                else { c[0] = 0x4E; c[1] = 0x75; }
                CacheClearE(c, 4, CACRF_ClearI | CACRF_ClearD);
            }
            nlog("[bootstart] patch sterownik dźwięku $40000-$4000C → rts (cisza)\n");
        }
        if (g_halwait_on) {
            /* czekanie na klatkę $1A4E / $1A6C (`tst.b $FC10.w ; bne.b`, 6 B) → jsr sor2_hal_wait_asm */
            extern void sor2_hal_wait_asm(void);
            static const UBYTE pw[] = SOR2_WAIT_PAT;
            static const ULONG sites[2] = { SOR2_WAIT_SITE, SOR2_WAIT2_SITE };
            for (int k = 0; k < 2; k++) {
                UBYTE *p = rom_base + sites[k];
                if (memcmp(p, pw, sizeof pw) != 0) {
                    nlog("[bootstart] UWAGA: $%06lX (czekanie na klatkę) – inne bajty, bez łatki\n", (unsigned long)sites[k]);
                    continue;
                }
                ULONG a = (ULONG)sor2_hal_wait_asm;
                p[0] = 0x4E; p[1] = 0xB9;
                p[2] = (UBYTE)(a >> 24); p[3] = (UBYTE)(a >> 16); p[4] = (UBYTE)(a >> 8); p[5] = (UBYTE)a;
                CacheClearE(p, SOR2_WAIT_LEN, CACRF_ClearI | CACRF_ClearD);
                nlog("[bootstart] patch $%06lX czekanie na klatkę → jsr %p\n", (unsigned long)sites[k], (void*)a);
            }
        }
        CacheClearE(rom_base, 0x1000, CACRF_ClearI | CACRF_ClearD);
        CacheClearE(p0, 0x1000, CACRF_ClearI | CACRF_ClearD);

        /* Z80 RAM 8 KB jako prawdziwa pamięć (REMAPPED). */
        ULONG z80_raw_size = 0x2000 + g_pagesize;
        UBYTE *z80_raw = AllocMem(z80_raw_size, MEMF_FAST | MEMF_CLEAR);
        if (!z80_raw) { FreeMem(p0_raw, p0_raw_size); rc = 16; goto out; }
        g_us_z80ram = (void*)(((ULONG)z80_raw + g_pagesize - 1) & ~(g_pagesize - 1));

        /* Prywatny stos 64 KB dla kodu gry (stos Shella może być za mały). */
        ULONG stack_size = 0x10000;
        UBYTE *stack_mem = AllocMem(stack_size, MEMF_FAST | MEMF_CLEAR);
        if (!stack_mem) { FreeMem(p0_raw, p0_raw_size); rc = 16; goto out; }
        void *stack_top = stack_mem + stack_size - 64;

        /* Contra nie zapisuje stałej do A7 (poza wektorem resetu): stos gry zostaje
           w Fast RAM z us_call_on_stack (skan wykonanego kodu z PC, 1.12.2026). */

        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) { FreeMem(stack_mem, stack_size); FreeMem(p0_raw, p0_raw_size); rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[bootstart] install FAIL\n");
            us_mmu_destroy_context();
            FreeMem(stack_mem, stack_size); FreeMem(p0_raw, p0_raw_size);
            rc = 14; goto out;
        }

        /* Trap handler: instrukcje uprzywilejowane kodu MD. */
        struct Task *me = FindTask(NULL);
        g_us_old_trapcode = me->tc_TrapCode;
        me->tc_TrapCode = (APTR)us_trap_entry;
        g_us_priv_exit_pc = (ULONG)&us_priv_exit_user;
        g_us_priv_exit_reason = 0;
        g_us_phys_p0 = (ULONG)p0; g_us_phys_rom = (ULONG)rom_base; g_us_phys_gram = (ULONG)gram_base;
        g_vb_handler = ((ULONG)rom_base[0x78] << 24) | ((ULONG)rom_base[0x79] << 16)
                     | ((ULONG)rom_base[0x7A] << 8)  |  (ULONG)rom_base[0x7B];
        g_vb_delivered = g_vb_skipped_ipl = g_vb_skipped_flush = 0;
        g_vb_pending = 0; g_vb_handler_addr = g_vb_handler; g_vb_delivered_trap = 0;
        g_user_quit = 0; g_frames_drawn = 0;
        /* HAL md/: VDP + pady; RAM gry = gameRAM (DMA czyta prawdziwą pamięć). */
        md_init(rom_base, ROM_SIZE);
        md.ram = gram_base;
        nlog("[md] HAL %s, okno %s\n", g_us_md_hal ? "md/" : "stuby", g_window_on ? "tak" : "nie");
        for (int i = 0; i < 8; i++) g_priv_count[i] = 0;
        g_md_usp = 0; g_md_sr_hi = 0x27;
        nlog("[bootstart] trap handler %p (stary %p), stos gry %p\n",
             (void*)&us_trap_entry, g_us_old_trapcode, stack_top);

        g_us_fault_limit     = limit;
        g_us_fault_counter   = 0;
        g_us_exit_fired      = 0;
        g_us_instr_fault_addr = 0;
        g_us_exit_trampoline = (ULONG)&us_bootstart_exit_c;
        nlog("[bootstart] exit_c=%p (EXDF_CALL w user mode)\n",
             (void*)&us_bootstart_exit_c);
        fflush(g_log);

        if (wd_timer_start(wd_ms) != 0) {
            nlog("[bootstart] timer watchdog FAIL\n");
            wd_timer_stop();
            me->tc_TrapCode = g_us_old_trapcode;
            us_bus_err_remove();
            us_mmu_destroy_context();
            FreeMem(stack_mem, stack_size); FreeMem(p0_raw, p0_raw_size);
            FreeMem(z80_raw, z80_raw_size); g_us_z80ram = NULL;
            g_us_page0_shadow = NULL;
            rc = 15; goto out;
        }
        fflush(g_log);

        /* Próbkowanie PC gry z przerwania VERTB (50 Hz). */
        g_vertb_is.is_Node.ln_Type = NT_INTERRUPT;
        g_vertb_is.is_Node.ln_Pri  = -60;
        g_vertb_is.is_Node.ln_Name = (char *)"sor2-pcsample";
        g_vertb_is.is_Data = NULL;
        g_vertb_is.is_Code = (void (*)())us_vertb_server;
        AddIntServer(INTB_VERTB, &g_vertb_is);
        g_vertb_added = 1;

        /* Pomiar wolnego CPU: proces prio -5 liczy obroty; 1 s kalibracji
           przed grą (gra jeszcze nie działa, tykacz nie renderuje). */
        g_idle_count = 0; g_idle_quit = 0; g_idle_done = 0;
        if (CreateNewProcTags(NP_Entry, (ULONG)idle_entry, NP_Name, (ULONG)"sor2-idle",
                              NP_StackSize, 4000, NP_Priority, -5, TAG_DONE)) {
            Delay(50);
            g_idle_cal = g_idle_count / 1;   /* ~1 s */
            g_cal_ec = g_run_ec;
            nlog("[idle] kalibracja: %lu obrotów/s\n", (unsigned long)g_idle_cal);
        } else {
            g_idle_done = 1;
        }

        /* Logger na dysk: TRACE=ścieżka (domyślnie obok logu, URBAN:trace.log
           na WinUAE, RAM:sor2_trace.log na prawdziwej Amidze). */
        const char *trace_path = "RAM:sor2_trace.log";
        for (int i = 1; i < argc; i++)
            if (strncmp(argv[i], "TRACE=", 6) == 0) trace_path = argv[i] + 6;
        int logger_on = strcmp(trace_path, "none") != 0;
        if (!logger_on)
            nlog("[bootstart] logger wyłączony (TRACE=none)\n");
        else if (logger_start(trace_path) == 0)
            nlog("[bootstart] logger → %s\n", trace_path);
        else
            nlog("[bootstart] logger FAIL\n");
        Delay(5);

        void (*target)(void) = (void (*)(void))SOR2_RESET_PC;
        g_game_stack_top = stack_top;              /* RESET gry (Esc w misji) */
        int from_longjmp = setjmp(g_bootstart_jmp);

        if (from_longjmp == 0) {
            /* Normalna ścieżka: Enter + skok do kodu gry na prywatnym stosie. */
            struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
            if (prev) {
                if (g_fast_on && !g_us_old_vec2) {         /* raz – także po RESET gry */
                    g_fast_handled = g_fast_fallback = g_fast_mismatch = g_fast_fb_count = 0;
                    g_us_new_vec2 = (ULONG)&us_fast_bus_entry;
                    g_us_old_vec2 = Supervisor((ULONG (*)())us_set_vec2_super);
                }
                g_wd_armed = 1;
                g_us_trap_armed = 1;
                us_call_on_stack(target, stack_top);   /* JSR $200 – nie wraca */
                g_us_trap_armed = 0;
                g_wd_armed = 0;
                LeaveMMUContext(FindTask(NULL));
                nlog("[bootstart] kod MD wrócił RTS-em (nieoczekiwane!)\n");
            } else {
                nlog("[bootstart] EnterMMUContext FAIL\n");
            }
        } else {
            g_us_trap_armed = 0;
            LeaveMMUContext(FindTask(NULL));
            static const char *reasons[] = {
                "?", "watchdog FAULTÓW", "watchdog CZASOWY",
                "STOP #imm (gra czeka na przerwanie)", "RTE",
                "NIEZNANA instrukcja uprzywilejowana", "INNY WYJĄTEK CPU",
                "zamknięcie okna / Esc" };
            int r = (from_longjmp >= 1 && from_longjmp <= 7) ? from_longjmp : 0;
            if (g_vdpdump) {                  /* VDPDUMP=plik: regs 24 B, VSRAM 80, CRAM 128, VRAM 64 KB */
                FILE *vf = fopen(g_vdpdump, "wb");
                if (vf) {
                    fwrite(md.vdp.regs, 1, 24, vf); fwrite(md.vdp.vsram, 1, 0x50, vf);
                    fwrite(md.vdp.cram, 1, 0x80, vf); fwrite(md.vdp.vram, 1, 0x10000, vf);
                    if (g_indexed) fwrite(g_indexed, 1, SCR_W * SCR_H, vf);   /* ostatnia klatka wysłana na ekran */
                    if (gram_base) fwrite(gram_base, 1, 0x10000, vf);         /* RAM gry (Contra: rozpoznanie stanów) */
                    fclose(vf);
                }
            }
            if (g_bug == BUG_EXT && !g_wr_done) {   /* WarpReport jeszcze otwarty: jego proces używa naszych danych */
                nlog("[bug] wyjście z gry przy otwartym WarpReport – czekam na jego zamknięcie\n");
                while (!g_wr_done) Delay(10);
            }
            nlog("[bootstart] wyjście: %s (faultów %lu)\n",
                 reasons[r], (unsigned long)g_us_fault_counter);
            {   /* to samo do pliku śladu – native.log może nie dotrzeć na dysk hosta */
                char nb[400]; char *p = nb;
                p = put_str(p, "X exit="); p = put_dec(p, (ULONG)from_longjmp, 1);
                p = put_str(p, " faults="); p = put_dec(p, g_us_fault_counter, 1);
                p = put_str(p, " lastPC="); p = put_hex(p, g_priv_last_pc, 8);
                p = put_str(p, " sp="); p = put_hex(p, g_wd_exit_sp, 8);
                p = put_str(p, " stack=");
                for (int i = 0; i < 12; i++) { p = put_hex(p, g_wd_exit_stack[i], 8); *p++ = ' '; }
                *p++ = '\n'; *p = 0;
                trace_note(nb);
            }
            if (g_us_instr_fault_addr)
                nlog("[bootstart]   FETCH INSTRUKCJI ze strony INVALID: $%08lX (dziki skok)\n",
                     (unsigned long)g_us_instr_fault_addr);
            if (from_longjmp == 6)
                nlog("[bootstart]   wektor %lu PC=$%08lX ramka: SR=$%04X PC=$%04X%04X fmt=$%04X +8: %04X %04X %04X %04X\n",
                     (unsigned long)g_priv_last_vec, (unsigned long)g_priv_last_pc,
                     g_priv_last_frame[0], g_priv_last_frame[1], g_priv_last_frame[2],
                     g_priv_last_frame[3], g_priv_last_frame[4], g_priv_last_frame[5],
                     g_priv_last_frame[6], g_priv_last_frame[7]);
        }
        me->tc_TrapCode = g_us_old_trapcode;
        g_us_priv_exit_pc = 0;
        if (g_fast_on && g_us_old_vec2) {
            g_us_new_vec2 = g_us_old_vec2;
            Supervisor((ULONG (*)())us_set_vec2_super);
            g_us_old_vec2 = 0;
            nlog("[fast] bus error: obsłużone=%lu fallback=%lu (EA≠fault %lu) ostatni op=$%04lX PC=$%08lX\n",
                 (unsigned long)g_fast_handled, (unsigned long)g_fast_fallback,
                 (unsigned long)g_fast_mismatch, (unsigned long)g_fast_last_op,
                 (unsigned long)g_fast_last_pc);
            for (ULONG i = 0; i < g_fast_fb_count && i < 16; i++)
                nlog("[fast]   fallback PC=$%08lX op=$%04lX\n",
                     (unsigned long)g_fast_fb_pc[i], (unsigned long)g_fast_fb_op[i]);
        }
        trace_note("X trap handler restored\n");

        nlog("[priv] usp=%lu move#sr=%lu logic_sr=%lu moveDnsr=%lu movesrDn=%lu stop=%lu rte=%lu unknown=%lu\n",
             (unsigned long)g_priv_count[0], (unsigned long)g_priv_count[1],
             (unsigned long)g_priv_count[2], (unsigned long)g_priv_count[3],
             (unsigned long)g_priv_count[4], (unsigned long)g_priv_count[5],
             (unsigned long)g_priv_count[6], (unsigned long)g_priv_count[7]);
        nlog("[priv] ostatnia: PC=$%08lX op=$%04lX  wirtualne USP=$%08lX SR_hi=$%02X\n",
             (unsigned long)g_priv_last_pc, (unsigned long)g_priv_last_op,
             (unsigned long)g_md_usp, (unsigned)g_md_sr_hi);
        nlog("[vb] tyknięć=%lu dostarczone=%lu (+%lu z trapu po IPL) pominięte(IPL)=%lu pominięte(zrzut)=%lu wyjątków=%lu klatek=%lu\n",
             (unsigned long)g_tick_count, (unsigned long)g_vb_delivered,
             (unsigned long)g_vb_delivered_trap,
             (unsigned long)g_vb_skipped_ipl, (unsigned long)g_vb_skipped_flush,
             (unsigned long)g_exc_count, (unsigned long)g_frames_drawn);
        if (g_t_n)
            {
                extern uint32_t md_stat_bc_redraw, md_stat_bc_frames;
                extern int md_render_bcache;
                nlog("[stats] plan B z pamięci podręcznej: %lu klatek, przerysowanych komórek średnio %lu na klatkę, F9 naciśnięty %lu razy, na końcu %s\n",
                     (unsigned long)md_stat_bc_frames,
                     (unsigned long)(md_stat_bc_frames ? md_stat_bc_redraw / md_stat_bc_frames : 0),
                     (unsigned long)g_bc_toggles, md_render_bcache ? "włączony" : "wyłączony");
            }
            {
                extern uint32_t md_stat_bhigh_drawn, md_stat_bhigh_skipped, md_stat_ac_redraw;
                {
                    extern uint32_t md_stat_ac_fullcells, md_stat_ac_maskcells;
                    nlog("[stats] plan A z pamięci podręcznej: przerysowanych komórek razem %lu, nałożonych pełnych %lu, z maską %lu\n",
                         (unsigned long)md_stat_ac_redraw, (unsigned long)md_stat_ac_fullcells,
                         (unsigned long)md_stat_ac_maskcells);
                }
                nlog("[stats] plan B high: przerysowanych komórek %lu, pominiętych (nic nie przykryło) %lu\n",
                     (unsigned long)md_stat_bhigh_drawn, (unsigned long)md_stat_bhigh_skipped);
            }
            nlog("[stats] kopia klatki: MOVE16 %lu, WriteChunkyPixels %lu%s\n",
                 (unsigned long)g_blit_m16, (unsigned long)g_blit_wcp, g_move16 ? "" : " (NOMOVE16)");
            nlog("[stats] migawki po VBlank: %lu, bez zmian w VDP (pominięte): %lu, ze zmianą przewinięcia B: %lu, render w tykaczu (zapas): %lu%s\n",
                 (unsigned long)g_snap_seq, (unsigned long)g_snap_same, (unsigned long)g_snap_scroll_moves,
                 (unsigned long)g_snap_fallback, g_snap_on ? "" : " (NOSNAP)");
            nlog("[stats] na klatkę: render %lu us, konwersja/paleta %lu us, blit %lu us (%s, %lu klatek)\n",
                 (unsigned long)((g_t_render / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_conv / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_blit / g_t_n) * 1000UL / 709UL),
                 g_clut ? "CLUT 8-bit WriteChunkyPixels" : "ARGB WritePixelArray",
                 (unsigned long)g_t_n);
        if (g_t_n)
            nlog("[stats] render: paleta+memset %lu us, plan B %lu us, plan A %lu us, sprite'y niskie %lu us, plany high %lu us, sprite'y wysokie %lu us\n",
                 (unsigned long)((g_t_stage[0] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[1] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[2] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[3] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[4] / g_t_n) * 1000UL / 709UL),
                 (unsigned long)((g_t_stage[5] / g_t_n) * 1000UL / 709UL));
        nlog("[md] VDP reg0=%02X reg1=%02X reg2=%02X reg5=%02X reg12=%02X frame_count=%lu unhandled R=%lu W=%lu\n",
             md.vdp.regs[0], md.vdp.regs[1], md.vdp.regs[2], md.vdp.regs[5], md.vdp.regs[12],
             (unsigned long)md.frame_count, (unsigned long)md.unhandled_reads,
             (unsigned long)md.unhandled_writes);
        {
            extern uint32_t md_unh_addr[16], md_dma_fills; extern int md_unh_n;
            nlog("[md] nieobsłużone odczyty (adresy):");
            for (int k = 0; k < md_unh_n; k++) nlog(" $%06lX", (unsigned long)md_unh_addr[k]);
            nlog("\n[md] wypełnień VRAM DMA %lu; HBlank: wywołań handlera %lu, nieznanych rozkazów %lu (%04X)\n",
                 (unsigned long)md_dma_fills, (unsigned long)md_hint_calls, (unsigned long)md_hint_unknown,
                 (unsigned)md_hint_unknown_op);
            { extern uint32_t md_dma_words, md_dma_fast_words;
              nlog("[md] DMA 68k -> VDP: slow %lu (szybka droga %lu), na klatke %lu\n", (unsigned long)md_dma_words,
                   (unsigned long)md_dma_fast_words, (unsigned long)(g_tick_count ? md_dma_words / g_tick_count : 0)); }
            nlog("[joy] pad CD32: odrzucone odczyty – wszystkie przyciski %lu, przyciski CD32 przy innym typie %lu\n",
                 (unsigned long)g_dbg_cd32_glitch, (unsigned long)g_dbg_cd32_type);
            if (g_dmg_from) {
                nlog("[dmg] od tyknięcia %lu: trafień %lu, zdrowia -%lu, poziom $FD04=%u $FC6A=%u; co 600 tyknięć:",
                     (unsigned long)g_dmg_from, (unsigned long)g_dmg_hits, (unsigned long)g_dmg_lost,
                     (unsigned)((md.ram[0xFD04] << 8) | md.ram[0xFD05]), (unsigned)((md.ram[0xFC6A] << 8) | md.ram[0xFC6B]));
                for (int i = 0; i < 64 && g_dmg_from + 600UL * i < g_tick_count; i++) nlog(" %lu", (unsigned long)g_dmg_seg[i]);
                nlog("\n");
            }
            for (int i = 0; i < 32 && g_sor2_wret_n[i]; i++)
                nlog("[sor2] czekanie na klatkę z $%06lX: %lu razy\n", (unsigned long)g_sor2_wret[i], (unsigned long)g_sor2_wret_n[i]);
            {   extern uint32_t md_stat_pk_direct, md_stat_pk_fill, md_stat_pk_copy, md_stat_pk_rest, md_stat_pk_chunks;
                { extern uint32_t md_stat_cu_skip, md_stat_cu_run; nlog("[cu] aktualizacja planu pominięta %lu, wykonana %lu\n", (ULONG)md_stat_cu_skip, (ULONG)md_stat_cu_run); }
                nlog("[pk] zachowane plany: wprost %lu, wypełnienie %lu, pełna kopia %lu, przywrócenie pól %lu (pól 32 px %lu, średnio %lu)\n",
                     (ULONG)md_stat_pk_direct, (ULONG)md_stat_pk_fill, (ULONG)md_stat_pk_copy, (ULONG)md_stat_pk_rest,
                     (ULONG)md_stat_pk_chunks, md_stat_pk_rest ? (ULONG)(md_stat_pk_chunks / md_stat_pk_rest) : 0UL);
            }
            nlog("[ct] VBlank z pętli czekania %lu, render linia po linii szybko/wzorcowo %lu/%lu\n",
                 (unsigned long)g_idle_vb, (unsigned long)md_stat_lines_fast, (unsigned long)md_stat_lines_slow);
            if (g_t_sub_n)
                nlog("[ct] droga linia po linii (us/klatkę): aktualizacja B %lu, aktualizacja A %lu, B+A linie %lu\n",
                     (unsigned long)(g_t_sub[0] / g_t_sub_n * 1000UL / 709UL), (unsigned long)(g_t_sub[1] / g_t_sub_n * 1000UL / 709UL),
                     (unsigned long)(g_t_sub[2] / g_t_sub_n * 1000UL / 709UL));
            nlog("[ct] VBlanki odłożone %lu, zapas po 30 tyknięciach %lu, odrzucone (licznik pełny) %lu\n",
                 (unsigned long)g_vb_deferred, (unsigned long)g_vb_defer_fallback, (unsigned long)g_vb_dropped);
        }

        wd_timer_stop();
        trace_note("X timer stopped\n");
        {
            ULONG total = g_idle_count;
            g_idle_quit = 1;
            for (int i = 0; i < 50 && !g_idle_done; i++) Delay(1);
            /* obroty w czasie gry = total - kalibracja; czas gry ≈ wd_ms */
            ULONG in_game = total > g_idle_cal ? total - g_idle_cal : 0;
            ULONG run_ms = (g_run_ec - g_cal_ec) / 709;    /* E-Clock 709 379 Hz */
            ULONG secs = run_ms / 1000; if (!secs) secs = 1;
            ULONG per_s = in_game / secs;
            nlog("[idle] czas gry %lu s (E-Clock), wolne CPU co 5 s:", (unsigned long)secs);
            for (int k = 0; k < g_idle_win_n; k++) nlog(" %u", (unsigned)g_idle_win[k]);
            nlog("\n");
            nlog("[rwin] okno 250 tyknięć: wolne%% | klatek | plan B, plan A, sprite'y+high, blit [0,1 ms/klatkę] | puste kafelki B%%, A%% | logika gry %% tyknięć\n");
            for (int k = 0; k < g_idle_win_n; k++)
                nlog("[rwin] %3d: %3u%% | %3u | %3u %3u %3u %3u | %3u %3u | %3u\n", k, (unsigned)g_idle_win[k],
                     (unsigned)g_rwin[k].frames, (unsigned)g_rwin[k].ms10[0], (unsigned)g_rwin[k].ms10[1],
                     (unsigned)g_rwin[k].ms10[2], (unsigned)g_rwin[k].ms10[3],
                     (unsigned)g_rwin[k].empty[0], (unsigned)g_rwin[k].empty[1], (unsigned)g_rwin[k].logic);
            {   /* 5 najcięższych okien (najmniej wolnego CPU) */
                int used[IDLE_WIN_MAX] = {0};
                nlog("[heavy] najcięższe okna (nr: wolne%%, B A S blit, logika%%):");
                for (int t = 0; t < 5 && t < g_idle_win_n; t++) {
                    int best = -1;
                    for (int k = 0; k < g_idle_win_n; k++)
                        if (!used[k] && (best < 0 || g_idle_win[k] < g_idle_win[best])) best = k;
                    used[best] = 1;
                    nlog(" %d: %u%%, %u %u %u %u, %u%%;", best, (unsigned)g_idle_win[best],
                         (unsigned)g_rwin[best].ms10[0], (unsigned)g_rwin[best].ms10[1],
                         (unsigned)g_rwin[best].ms10[2], (unsigned)g_rwin[best].ms10[3], (unsigned)g_rwin[best].logic);
                }
                nlog("\n");
            }
            nlog("[rwin] przewinięcie nie co 8 px: B %lu, A %lu z %lu klatek\n",
                 (unsigned long)md_stat_unaligned[0], (unsigned long)md_stat_unaligned[1],
                 (unsigned long)md_stat_frames);
            if (g_snd_on)
                nlog("[snd] graj=%lu stop=%lu brak próbki=%lu tyknięć=%lu przerw Pauli=%lu zestaw=%d\n",
                     (unsigned long)snd_stat_play, (unsigned long)snd_stat_stop, (unsigned long)snd_stat_missing,
                     (unsigned long)snd_stat_ticks, (unsigned long)snd_stat_underrun, snd_cur_set);
            {
                extern uint32_t md_r18_log[64][3]; extern int md_r18_n;
                for (int i = 0; i < md_r18_n; i++)
                    nlog("[r18] klatka %lu PC=$%06lX -> $%02lX\n", (unsigned long)md_r18_log[i][2],
                         (unsigned long)md_r18_log[i][0], (unsigned long)md_r18_log[i][1]);
            }
            if (g_snd_on)
                {
                    extern UBYTE snd_konami_last[16]; extern int snd_konami_last_n;
                    extern ULONG snd_stat_lazy_loads, snd_stat_lazy_frees, snd_stat_lazy_ms_max;
                    nlog("[snd] muzyka na żądanie: wczytań %lu, zwolnień %lu, najdłuższe wczytanie %lu ms\n",
                         (unsigned long)snd_stat_lazy_loads, (unsigned long)snd_stat_lazy_frees,
                         (unsigned long)snd_stat_lazy_ms_max);
                    nlog("[snd] Konami: komend %lu (sterujących $Fx %lu), ostatnie:",
                         (unsigned long)snd_stat_konami_cmds, (unsigned long)snd_stat_konami_ctl);
                    for (int k = 0; k < 16 && k < snd_konami_last_n; k++)
                        nlog(" %02X", snd_konami_last[(snd_konami_last_n - 1 - k) & 15]);
                    nlog("\n");
                }
            if (g_snd_on && snd_missing_n) {
                nlog("[snd] brak w paczce (zestaw:id):");
                for (int k = 0; k < snd_missing_n; k++)
                    nlog(" %d:%02X", snd_missing[k] >> 8, snd_missing[k] & 0xFF);
                nlog("\n");
            }
            if (g_snd_on)
                nlog("[snd] mikser: średnio %lu us na tyknięcie, maks. %lu us (%lu tyknięć); "
                     "tykacz: najdłuższy odstęp %lu ms, odstępów > 50 ms: %lu\n",
                     (unsigned long)(snd_stat_mix_n ? snd_stat_mix_us / snd_stat_mix_n : 0),
                     (unsigned long)snd_stat_mix_max_us, (unsigned long)snd_stat_mix_n,
                     (unsigned long)(g_tick_gap_max / 709), (unsigned long)g_tick_gap_late);
            if (g_snd_on) {
                nlog("[snd] przerwy Pauli: proces dźwięku spóźniony %lu, proces zdążył %lu; przebudzenia procesu: najdłuższy odstęp %lu ms, odstępów > 30 ms: %lu\n",
                     (unsigned long)snd_ur_late, (unsigned long)snd_ur_ontime,
                     (unsigned long)(g_snd_gap_max / 1000), (unsigned long)g_snd_gap30);
                nlog("[snd] przerwy przy tyknięciu:");
                for (int k = 0; k < snd_ur_n; k++) nlog(" %lu", (unsigned long)snd_ur_ring[k]);
                nlog("\n[vb] przestoje tykacza > 50 ms (tyknięcie:ms):");
                for (int k = 0; k < g_gap_ring_n; k++)
                    nlog(" %lu:%lu", (unsigned long)g_gap_ring_tick[k], (unsigned long)g_gap_ring_ms[k]);
                nlog("\n");
            }
            if (g_snd_on && snd_use_ahi == 1)
                nlog("[snd] AHI: oddanych buforów %lu, pierwszy przy tyknięciu %lu, ostatni przy %lu (z %lu)\n",
                     (unsigned long)snd_stat_ahi_done, (unsigned long)(snd_stat_ahi_first ? snd_stat_ahi_first - 1 : 0),
                     (unsigned long)snd_stat_ahi_last, (unsigned long)g_tick_count);
            if (g_snd_on)
                nlog("[snd] wirnik: włączeń=%lu zmian wysokości=%lu ROTORVOL=%d%%\n",
                     (unsigned long)snd_stat_rotor_on, (unsigned long)snd_stat_rotor_pp, snd_rotor_vol);
            if (g_snd_on)
                for (int k = 0; k < snd_calls_n; k++)
                    nlog("[sndcall] fn=%u %08lX x%lu od tyknięcia %lu\n", (unsigned)snd_calls[k].fn,
                         (unsigned long)snd_calls[k].v, (unsigned long)snd_calls[k].count,
                         (unsigned long)snd_calls[k].first);
            if (g_snd_on)
                nlog("[snd] przerwań AUD0=%lu buforów z dźwiękiem=%lu\n",
                     (unsigned long)snd_stat_irq, (unsigned long)snd_stat_queued);
            if (g_snd_on)
                nlog("[snd] wyjście=%s głosów uruchomionych=%lu bloków z głosem=%lu szczyt miksu=%lu\n",
                     g_snd_out == 3 ? "Paula-rejestry" : g_snd_out == 2 ? "AHI" : g_snd_out == 1 ? "audio.device" : "BRAK",
                     (unsigned long)snd_stat_started, (unsigned long)snd_stat_voiceblocks, (unsigned long)snd_stat_peak);
            nlog("[halwait] wait_frames=%lu waitflag=%lu waitflag2($FF12FA)=%lu uśpień=%lu\n",
                 (unsigned long)g_halwait_calls, (unsigned long)g_halflag_calls,
                 (unsigned long)g_halflag2_calls, (unsigned long)g_halwait_sleeps);
            nlog("[frameskip] %s, pominiętych klatek obrazu %lu\n", g_frameskip ? "AUTO" : "wyłączony",
                 (unsigned long)g_frames_skipped);
            nlog("[ekran] tryb RTG $%08lX \"%s\"\n", (unsigned long)g_mode_id, g_mode_name);
            {
                ULONG cnt = g_sr_n < SCROLL_RING ? g_sr_n : SCROLL_RING;
                ULONG start = g_sr_n - cnt;
                nlog("[scroll] ostatnie %lu migawek: dx,dy(odstęp w tyknięciach, gdy ≠1):\n", (unsigned long)cnt);
                for (ULONG i = 0; i < cnt; i++) {
                    ULONG k = (start + i) % SCROLL_RING;
                    if (g_sr_dt[k] != 1) nlog(" %d,%d(%u)", g_sr_dx[k], g_sr_dy[k], g_sr_dt[k]);
                    else nlog(" %d,%d", g_sr_dx[k], g_sr_dy[k]);
                    if ((i % 20) == 19) nlog("\n");
                }
                nlog("\n");
            }
            nlog("[ekran] zamian buforów: %lu, nieudanych: %lu, bez odpowiedzi w 100 ms: %lu, błąd przydziału buforów: %d\n",
                 (unsigned long)g_vs_flips, (unsigned long)g_vs_fail, (unsigned long)g_vs_timeouts, g_sb_err);
            if (g_vs_flips > 1)
                nlog("[ekran] na zamianę (us, średnio/maks.): praca tykacza %lu/%lu, ChangeScreenBuffer %lu/%lu, czekanie na odświeżenie %lu/%lu\n",
                     (unsigned long)(g_vs_work_sum / (g_vs_flips - 1)), (unsigned long)g_vs_work_max,
                     (unsigned long)(g_vs_call_sum / g_vs_flips), (unsigned long)g_vs_call_max,
                     (unsigned long)(g_vs_wait_sum / g_vs_flips), (unsigned long)g_vs_wait_max);
            if (g_vertb_added) { RemIntServer(INTB_VERTB, &g_vertb_is); g_vertb_added = 0; }
            if (g_ap_n) nlog("[autopad] zdarzeń %d, wykonanych %d, AUTOQUIT %lu\n", g_ap_n, g_ap_i, (unsigned long)g_autoquit);
            nlog("[joy] odczytów %lu, ogień %lu, w misji %lu, menu główne %lu, typ $%08lX, ostatnie czekanie $%06lX\n",
                 (unsigned long)g_dbg_joy_n, (unsigned long)g_dbg_red_n, (unsigned long)g_dbg_mis_n,
                 (unsigned long)g_dbg_menu_n, (unsigned long)g_dbg_type, (unsigned long)g_wait_ret);
            nlog("[yield] oddań procesora z obsług nadzorcy: %lu (co %ld wyjście%s)\n",
                 (unsigned long)g_yield_done, (long)g_yield_n, g_yield_n ? "" : ", NOYIELD");
            nlog("[stall] próbek PC w przestojach (tykacz stoi >= 60 ms): %lu\n", (unsigned long)g_stall_samples);
            for (int k = 0; k < g_stall_used; k++)
                nlog("[stall] PC~$%08lX %s: %lu\n", (unsigned long)(g_stall_key[k] & ~1UL),
                     (g_stall_key[k] & 1) ? "S" : "U", (unsigned long)g_stall_cnt[k]);
            { extern uint32_t md_hint_calls, md_hint_steps, md_hint_hvreads;
              if (md_hint_calls) nlog("[logic] HBlank: wywołań %lu, rozkazów średnio %lu, odczytów HV %lu\n",
                                      (unsigned long)md_hint_calls, (unsigned long)(md_hint_steps / md_hint_calls), (unsigned long)md_hint_hvreads); }
            if (g_t_hint_n)
                nlog("[logic] migawka linii + HBlank (md_hint_frame): %lu us na klatkę\n", g_t_hint / g_t_hint_n * 1000UL / 709UL);
            if (g_t_logic_n)
                nlog("[logic] handler VBlank gry z pętli czekania: %lu wywołań, średnio %lu us, maks. %lu us (z migawką HBlanku, bez renderu)\n",
                     g_t_logic_n, g_t_logic / g_t_logic_n * 1000UL / 709UL, g_t_logic_max * 1000UL / 709UL);
            nlog("[pcsample] VERTB: próbek %lu: kod gry %lu, supervisor %lu, user poza ROM %lu\n",
                 (unsigned long)g_pch_total, (unsigned long)g_pch_game,
                 (unsigned long)g_pch_super, (unsigned long)g_pch_other);
            for (int pass = 0; pass < 10; pass++) {       /* top 10 */
                int best = -1;
                for (int i = 0; i < g_pch_used; i++)
                    if (g_pch_cnt[i] && (best < 0 || g_pch_cnt[i] > g_pch_cnt[best])) best = i;
                if (best < 0) break;
                nlog("[pcsample] PC~$%06lX: %lu próbek\n", (unsigned long)g_pch_addr[best],
                     (unsigned long)g_pch_cnt[best]);
                g_pch_cnt[best] = 0;
            }
            nlog("[idle] w grze: %lu obrotów/s = wolne CPU %lu%% (gra + tykacz zajmują %lu%%)\n",
                 (unsigned long)per_s,
                 (unsigned long)(g_idle_cal ? per_s * 100UL / g_idle_cal : 0),
                 (unsigned long)(g_idle_cal ? 100UL - (per_s * 100UL / g_idle_cal > 100 ? 100 : per_s * 100UL / g_idle_cal) : 0));
        }
        if (logger_on) {
            logger_stop();
            nlog("[bootstart] logger zatrzymany (done=%d)\n", g_logger_done);
        }
        us_bus_err_remove();
        trace_note("X hook removed\n");
        FreeMem(stack_mem, stack_size);
        g_us_page0_shadow = NULL;
        nlog("[bootstart] hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        trace_note("X context destroyed\n");
        FreeMem(p0_raw, p0_raw_size);
        FreeMem(z80_raw, z80_raw_size);
        g_us_z80ram = NULL;
        nlog("[bootstart] kontekst zwolniony.\n");
        trace_note("X done\n");
        printf("Bootstart zakończony. Zobacz RAM:sor2_native.log.\n");
        goto out;
    }

    if (do_jumpstart) {
        /* JUMPSTART: wykonanie prawdziwego kodu MD w naszym kontekście.
           Wstawiamy do rom_base[0x1000..] krótki kod:
               NOP; NOP                                 ; wyrównanie, łatwa identyfikacja
               move.b  (0x00A10001).l, d1               ; przez hook → d1.b = $A0
               move.l  d1, (0x00FF8000).l               ; zapis do gameRAM offset $8000
               rts
           Flush cache, Enter, JSR 0x1000, Leave, sprawdź gram_base[0x8000].
           Dowodzi: MMU remapuje $1000→rom_base+$1000, CPU wykonuje kod, hook
           łapie fault z WEWNĄTRZ kodu MD (nie tylko z kodu Amigi), gameRAM
           zapis dociera do gram_base. */
        nlog("[jumpstart] >>> JSR do logical $1000 w kontekście MMU <<<\n");
        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) { rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[jumpstart] install FAIL\n");
            us_mmu_destroy_context();
            rc = 14; goto out;
        }

        /* Wstaw testowy kod do bufora ROM pod offset $1000. */
        UBYTE *code = rom_base + 0x1000;
        static const UBYTE test_code[] = {
            0x4E, 0x71,                       /* NOP */
            0x4E, 0x71,                       /* NOP */
            0x12, 0x39, 0x00, 0xA1, 0x00, 0x01, /* move.b (0x00A10001).l, d1 */
            0x23, 0xC1, 0x00, 0xFF, 0x80, 0x00, /* move.l d1, (0x00FF8000).l */
            0x4E, 0x75                        /* RTS */
        };
        memcpy(code, test_code, sizeof(test_code));
        nlog("[jumpstart] kod wstawiony pod rom_base+$1000 (%zu B)\n",
             sizeof(test_code));

        /* Flush cache 68060: zapisy do code są w d-cache COPYBACK, i-cache
           ich nie widzi, dlatego CacheClearE z CACRF_ClearI|CACRF_ClearD. */
        CacheClearE(code, sizeof(test_code), CACRF_ClearI | CACRF_ClearD);
        nlog("[jumpstart] cache flushed (I+D)\n");

        /* Wyzeruj docelowy sygnał w gameRAM, żeby widzieć różnicę. */
        *(volatile ULONG*)(gram_base + 0x8000) = 0xDEADBEEFUL;
        fflush(g_log);

        void (*target)(void) = (void (*)(void))0x00001000UL;
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            target();   /* JSR do logical $1000 */
            LeaveMMUContext(FindTask(NULL));
        }

        ULONG result = *(volatile ULONG*)(gram_base + 0x8000);
        nlog("[jumpstart] Enter zwrócił %p\n", prev);
        nlog("[jumpstart] gram[$8000] = $%08lX  (dolny bajt ma być $A0; górne 3 = śmieci z D1)\n",
             (unsigned long)result);
        /* Sprawdzamy TYLKO dolny bajt – górne 3 bajty D1 mają dowolną wartość z C.
           Fault na $A10001 oznacza że hook zareagował z WEWNĄTRZ natywnego kodu MD;
           dolny bajt = $A0 oznacza że EXDF_READBACK dał wartość do D1 i move.l
           zapisał ją do gameRAM przez remap. Łańcuch działa. */
        UBYTE lo = (UBYTE)(result & 0xFFUL);
        nlog("[jumpstart] wynik: %s (dolny bajt = $%02X)\n",
             (lo == 0xA0) ? "OK – kod MD wykonany natywnie w kontekście MMU"
                          : "FAIL – zobacz log hook'a",
             lo);

        us_bus_err_remove();
        nlog("[jumpstart] hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[jumpstart] kontekst zwolniony.\n");
        printf("Jumpstart zakończony. Zobacz RAM:sor2_native.log.\n");
        goto out;
    }

    if (do_fullctx) {
        /* PEŁNY kontekst MMU: ROM na $0, gameRAM na $FF0000, hook $A/$C.
           Enter + odczyt ROM z $0 (powinien zgadzać się z bajtami pliku) +
           zapis do $FF0000 + odczyt tego samego + Leave. Walidacja remapowania. */
        nlog("[fullctx] >>> PEŁNY kontekst (ROM@$0, gameRAM@$FF0000, hook) <<<\n");
        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) {
            nlog("[fullctx] create full context FAIL\n");
            rc = 13; goto out;
        }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[fullctx] install FAIL\n");
            us_mmu_destroy_context();
            rc = 14; goto out;
        }
        nlog("[fullctx] hook OK, Enter + ROM read + RAM write/read + Leave\n");
        /* Oczekiwane bajty z ROM-u na offsetach $1000 i $1FF000 (header).
           Wektory $0-$FFF zostają w default context i nie są tu testowane
           (zobacz komentarz w us_mmu_configure). */
        ULONG expected_1000 = ((ULONG)rom_base[0x1000] << 24)
                            | ((ULONG)rom_base[0x1001] << 16)
                            | ((ULONG)rom_base[0x1002] <<  8)
                            |  (ULONG)rom_base[0x1003];
        ULONG expected_1FF = ((ULONG)rom_base[0x1FF000] << 24)
                           | ((ULONG)rom_base[0x1FF001] << 16)
                           | ((ULONG)rom_base[0x1FF002] <<  8)
                           |  (ULONG)rom_base[0x1FF003];
        nlog("[fullctx]   bajty rom[0x1000]=$%08lX rom[0x1FF000]=$%08lX\n",
             (unsigned long)expected_1000, (unsigned long)expected_1FF);
        fflush(g_log);

        volatile ULONG r_1000  = 0xDEADBEEFUL;
        volatile ULONG r_1FF   = 0xDEADBEEFUL;
        volatile ULONG ram_rb0 = 0;
        volatile ULONG ram_rb1 = 0;

        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            /* Czytamy z remapowanego ROM-u offsetu $1000 i $1FF000 */
            r_1000 = *(volatile ULONG*)0x00001000UL;
            r_1FF  = *(volatile ULONG*)0x001FF000UL;
            /* Zapis do gameRAM i odczyt – remap dwukierunkowo */
            *(volatile ULONG*)0x00FF0000UL = 0xCAFEBABEUL;
            *(volatile ULONG*)0x00FFFFFCUL = 0x12345678UL;
            ram_rb0 = *(volatile ULONG*)0x00FF0000UL;
            ram_rb1 = *(volatile ULONG*)0x00FFFFFCUL;
            LeaveMMUContext(FindTask(NULL));
        }

        nlog("[fullctx] Enter zwrócił %p\n", prev);
        nlog("[fullctx]   ROM @$1000    = $%08lX  (expect $%08lX) %s\n",
             (unsigned long)r_1000, (unsigned long)expected_1000,
             (r_1000 == expected_1000) ? "OK" : "FAIL");
        nlog("[fullctx]   ROM @$1FF000  = $%08lX  (expect $%08lX) %s\n",
             (unsigned long)r_1FF, (unsigned long)expected_1FF,
             (r_1FF == expected_1FF) ? "OK" : "FAIL");
        nlog("[fullctx]   RAM $FF0000   = $%08lX  (expect $CAFEBABE) %s\n",
             (unsigned long)ram_rb0, (ram_rb0 == 0xCAFEBABEUL) ? "OK" : "FAIL");
        nlog("[fullctx]   RAM $FFFFFC   = $%08lX  (expect $12345678) %s\n",
             (unsigned long)ram_rb1, (ram_rb1 == 0x12345678UL) ? "OK" : "FAIL");

        us_bus_err_remove();
        nlog("[fullctx] hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[fullctx] kontekst zwolniony.\n");
        printf("Fullctx OK. Zobacz RAM:sor2_native.log.\n");
        goto out;
    }

    if (do_probes) {
        /* Probe wszystkich adresów MD. Każdy odczyt wyzwala fault, hook
           ma zwracać odpowiednią wartość. Potem pełny log. */
        nlog("[probes] >>> hook aktywny, probe wszystkich adresów MD <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[probes] install FAIL\n");
            us_mmu_destroy_context();
            rc = 14; goto out;
        }
        nlog("[probes] hook OK, Enter + batch probe + Leave\n");
        fflush(g_log);

        /* Bufor na wyniki; log dopiero po Leave – w locie nic. */
        volatile UBYTE r_a10001_b = 0;
        volatile UBYTE r_a10003_b = 0;
        volatile UBYTE r_a10005_b = 0;
        volatile UWORD r_a11100_w = 0;
        volatile UBYTE r_a11100_b = 0;
        volatile UWORD r_a11200_w = 0;
        volatile UWORD r_c00000_w = 0;
        volatile UWORD r_c00004_w = 0;
        volatile UWORD r_c00008_w = 0;

        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            r_a10001_b = *(volatile UBYTE*)0x00A10001UL;
            r_a10003_b = *(volatile UBYTE*)0x00A10003UL;
            r_a10005_b = *(volatile UBYTE*)0x00A10005UL;
            r_a11100_w = *(volatile UWORD*)0x00A11100UL;
            r_a11100_b = *(volatile UBYTE*)0x00A11100UL;
            r_a11200_w = *(volatile UWORD*)0x00A11200UL;
            r_c00000_w = *(volatile UWORD*)0x00C00000UL;
            r_c00004_w = *(volatile UWORD*)0x00C00004UL;
            r_c00008_w = *(volatile UWORD*)0x00C00008UL;
            /* Dla kompletności: zapis też */
            *(volatile UWORD*)0x00C00004UL = 0x8000;  /* VDP reg 0 = 0x00 */
            *(volatile UWORD*)0x00A11100UL = 0x0100;  /* grab Z80 */
            LeaveMMUContext(FindTask(NULL));
        }

        nlog("[probes] Enter zwrócił %p\n", prev);
        nlog("[probes]   $A10001.b = $%02X  (expect $A0 = EU PAL cart)\n", r_a10001_b);
        nlog("[probes]   $A10003.b = $%02X  (expect $7F = pad1 brak)\n", r_a10003_b);
        nlog("[probes]   $A10005.b = $%02X  (expect $7F = pad2 brak)\n", r_a10005_b);
        nlog("[probes]   $A11100.w = $%04X (expect $0000 = Z80 granted)\n", r_a11100_w);
        nlog("[probes]   $A11100.b = $%02X  (expect $00)\n", r_a11100_b);
        nlog("[probes]   $A11200.w = $%04X (expect $0000)\n", r_a11200_w);
        nlog("[probes]   $C00000.w = $%04X (expect $0000 = VDP data stub)\n", r_c00000_w);
        nlog("[probes]   $C00004.w = $%04X (expect $3400 = VDP status: FIFO empty+VBlank)\n", r_c00004_w);
        nlog("[probes]   $C00008.w = $%04X (expect $0000 = HV counter stub)\n", r_c00008_w);

        us_bus_err_remove();
        nlog("[probes] hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[probes] kontekst zwolniony.\n");
        printf("Probes OK. Zobacz RAM:sor2_native.log.\n");
        goto out;
    }

    if (do_hookenter) {
        /* hook + Enter + Leave + remove, BEZ probe'a. Hook jest aktywny
           podczas gdy jesteśmy w kontekście, ale nic go nie wyzwala. */
        nlog("[hookenter] >>> hook + Enter + Leave + remove, bez probe'a <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }
        if (us_bus_err_install(ctx) != 0) {
            nlog("[hookenter] install FAIL\n");
            us_mmu_destroy_context();
            rc = 14; goto out;
        }
        nlog("[hookenter] hook OK, EnterMMUContext...\n");
        fflush(g_log);
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        /* NIC nie robić – żadnych odczytów $A... */
        LeaveMMUContext(FindTask(NULL));
        nlog("[hookenter] Enter zwrócił %p, Leave OK\n", prev);
        us_bus_err_remove();
        nlog("[hookenter] hook zdjęty\n");
        us_mmu_destroy_context();
        nlog("[hookenter] kontekst zwolniony.\n");
        printf("Hookenter OK. Zobacz RAM:sor2_native.log.\n");
        goto out;
    }

    if (do_enteronly) {
        /* Enter + Leave BEZ probe'a i BEZ hook'a. Jeśli to wiesza – problem
           jest w samym EnterMMUContext/LeaveMMUContext dla kontekstu io_only. */
        nlog("[enteronly] >>> io_only ctx + Enter + Leave, bez hook'a <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }
        nlog("[enteronly] io_only ctx = %p, EnterMMUContext...\n", ctx);
        fflush(g_log);
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        /* NIC NIE ROBIĆ TUTAJ – żadnych odczytów $A... */
        LeaveMMUContext(FindTask(NULL));
        nlog("[enteronly] Enter zwrócił %p, Leave zakończone\n", prev);
        us_mmu_destroy_context();
        nlog("[enteronly] kontekst zwolniony.\n");
        printf("Enteronly OK. Zobacz RAM:sor2_native.log.\n");
        goto out;
    }

    if (do_hooktest) {
        /* Minimalny test: tylko install + remove hook, bez entera i bez
           wyzwalania faultu. Jeśli to się wywala – problem w AddContextHook,
           MADTAG_CODE albo thunku asemblerowym. */
        nlog("[hooktest] >>> AddContextHook + RemContextHook, bez entera <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }
        nlog("[hooktest] io_only ctx = %p, instaluję hook...\n", ctx);
        fflush(g_log);
        int install_rc = us_bus_err_install(ctx);
        nlog("[hooktest] install_rc = %d\n", install_rc);
        if (install_rc == 0) {
            nlog("[hooktest] zdejmuję hook\n");
            fflush(g_log);
            us_bus_err_remove();
            nlog("[hooktest] hook zdjęty bez faultu\n");
        }
        us_mmu_destroy_context();
        nlog("[hooktest] kontekst zwolniony.\n");
        printf("Hooktest OK. Zobacz RAM:sor2_native.log.\n");
    } else if (!do_activate) {
        /* Bez aktywacji: testujemy pełny kontekst + GetProperties (sesja 2). */
        struct MMUContext *ctx = us_mmu_create_context(rom_base, gram_base);
        if (!ctx) {
            nlog("[boot] MMU setup FAIL – patrz stdout\n");
            rc = 13;
            goto out;
        }
        nlog("[boot] MMU pełny kontekst skonfigurowany.\n");
        us_mmu_dump_properties(ctx);
        us_mmu_destroy_context();
        nlog("[boot] kontekst zwolniony.\n");
        printf("Skeleton+MMU OK. Zobacz RAM:sor2_native.log.\n");
    } else {
        /* Z aktywacją: BEZPIECZNY wariant io_only – tylko $A00000/$C00000 jako
           INVALID. $0-$1FFFFF zostaje identyczne z default context (ExecBase przy
           $4 działa), więc możemy używać OS normalnie przed i po. */
        nlog("[act] >>> AKTYWACJA (io_only context) <<<\n");
        struct MMUContext *ctx = us_mmu_create_io_only_context();
        if (!ctx) { rc = 13; goto out; }

        if (us_bus_err_install(ctx) != 0) {
            nlog("[act] AddContextHook FAIL – rezygnuję\n");
            us_mmu_destroy_context();
            rc = 14;
            goto out;
        }
        nlog("[act] bus error hook zainstalowany\n");
        nlog("[act] enter + probe $A11100 (ulong) + leave – bez logów w środku\n");
        fflush(g_log);  /* na wszelki wypadek */

        volatile ULONG probe_result = 0xDEADBEEFUL;
        struct MMUContext *prev = EnterMMUContext(ctx, FindTask(NULL));
        if (prev) {
            probe_result = *(volatile ULONG*)0x00A11100UL;
            LeaveMMUContext(FindTask(NULL));
        }

        nlog("[act] EnterMMUContext zwrócił %p\n", prev);
        nlog("[act] probe $A11100 odczyt → $%08lX (0xDEAD... = brak enter)\n",
             (unsigned long)probe_result);
        us_bus_err_remove();
        nlog("[act] bus error hook zdjęty\n");
        us_bus_err_dump(g_log);
        us_mmu_destroy_context();
        nlog("[act] kontekst zwolniony.\n");
        printf("Aktywacja io_only OK. Zobacz RAM:sor2_native.log.\n");
    }

out:
    if (snd_dump_buf) {
        BPTR fh = Open((STRPTR)"RAM:snd_dump.raw", MODE_NEWFILE);
        if (fh) { Write(fh, snd_dump_buf, snd_dump_len); Close(fh); }
        FreeMem(snd_dump_buf, snd_dump_max); snd_dump_buf = NULL;
    }
    snd_free();
    cleanup();
    return rc;
}
