/* memhog.c – program testowy (SoR2, 3.12.2026): zajmuje pamięć Fast, aż zostanie podana liczba KB
   wolnych, czeka na Ctrl-C i wszystko zwalnia. Do sprawdzenia komunikatu o braku pamięci w grze.
   Użycie: MemHog <KB wolnych>    (AmiAgent: start, potem stop MemHog) */
#include <exec/types.h>
#include <exec/memory.h>
#include <dos/dos.h>
#include <proto/exec.h>
#include <proto/dos.h>
#include <stdio.h>
#include <stdlib.h>

#define MAXB 4096
static void *blk[MAXB];
static ULONG bsz[MAXB];

int main(int argc, char **argv)
{
    ULONG leave = (argc > 1 ? (ULONG)atol(argv[1]) : 8192) * 1024UL;
    int n = 0;
    ULONG chunk = 1024UL * 1024UL;
    while (n < MAXB && chunk >= 4096) {
        ULONG av = AvailMem(MEMF_FAST);
        if (av <= leave) break;
        ULONG want = av - leave < chunk ? av - leave : chunk;
        if (want < 4096) break;
        void *p = AllocMem(want, MEMF_FAST);
        if (!p) { chunk >>= 1; continue; }
        blk[n] = p; bsz[n] = want; n++;
    }
    printf("MemHog: %d blokow, wolne Fast %lu KB (najwiekszy %lu KB); Ctrl-C zwalnia\n", n,
           (unsigned long)(AvailMem(MEMF_FAST) >> 10), (unsigned long)(AvailMem(MEMF_FAST | MEMF_LARGEST) >> 10));
    fflush(stdout);
    Wait(SIGBREAKF_CTRL_C);
    while (n > 0) { n--; FreeMem(blk[n], bsz[n]); }
    return 0;
}
