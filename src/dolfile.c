/* dolfile.c - starting another program (.dol) from the SD card (dolload.c of the game ports; renamed here
 * because gcsh has its own loader for DOLs received over the network).
 * From CubeMusic (https://github.com/emukidid/cubemusic), MIT, Copyright (c) 2016 emukidid;
 * originally GCMM exFAT / Flashcube (MIT). Adapted for these ports: GameCube only, logs through dlog().
 *
 * The new program normally loads into the same memory CubeMusic runs from,
 * so it can't simply be copied into place. Instead:
 *   1. read the .dol and check it,
 *   2. shut down video, sound, graphics, the SD card and interrupts,
 *   3. move the file, a copy plan and a tiny self-contained copier routine
 *      into the top of memory, above everything the new program uses,
 *   4. switch to a small stack up there and jump to the copier, which copies
 *      each section into place, clears the BSS, flushes the caches and jumps
 *      to the program's entry point. */
#include <gccore.h>
#include <malloc.h>
#include <ogc/irq.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dolfile.h"

#define DOL_SECTIONS 18          /* 7 text + 11 data */
#define MEM_LO 0x80000000u
#define MEM_HI 0x81800000u       /* end of the GameCube's 24 MB */
#define MAX_DOL (8u * 1024u * 1024u)

typedef struct {
    uint32_t off[DOL_SECTIONS], addr[DOL_SECTIONS], size[DOL_SECTIONS];
    uint32_t bss_addr, bss_size, entry;
    uint32_t image;              /* where the file's bytes are during the copy */
} DolPlan;

static uint32_t be32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

/* Parses and sanity-checks a .dol header. max_end gets the highest address used. */
static int parse(const unsigned char *d, size_t len, DolPlan *pl, uint32_t *max_end) {
    if (len < 0x100) { return 0; }
    memset(pl, 0, sizeof(*pl));
    for (int i = 0; i < DOL_SECTIONS; i++) {
        pl->off[i] = be32(d + 4 * i);
        pl->addr[i] = be32(d + 0x48 + 4 * i);
        pl->size[i] = be32(d + 0x90 + 4 * i);
    }
    pl->bss_addr = be32(d + 0xD8);
    pl->bss_size = be32(d + 0xDC);
    pl->entry = be32(d + 0xE0);
    uint32_t hi = 0;
    int entry_ok = 0, any = 0;
    for (int i = 0; i < DOL_SECTIONS; i++) {
        if (!pl->size[i]) continue;
        any = 1;
        uint32_t a = pl->addr[i] | 0x80000000u, n = pl->size[i];
        if (pl->off[i] < 0x100 || (uint64_t)pl->off[i] + n > len || a < MEM_LO + 0x3000 || (uint64_t)a + n > MEM_HI) {
            return 0;
        }
        pl->addr[i] = a;
        if (a + n > hi) hi = a + n;
        if (i < 7 && pl->entry >= a && pl->entry < a + n) entry_ok = 1;
    }
    if (!any || !entry_ok) { return 0; }
    if (pl->bss_size) {
        pl->bss_addr |= 0x80000000u;
        if ((uint64_t)pl->bss_addr + pl->bss_size > MEM_HI) { return 0; }
        if (pl->bss_addr + pl->bss_size > hi) hi = pl->bss_addr + pl->bss_size;
    }
    *max_end = hi;
    return 1;
}

static unsigned char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = n > 0 && (unsigned long)n <= MAX_DOL ? memalign(32, (size_t)n + 64) : NULL;
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    if (b) *len = (size_t)n;
    return b;
}

/* The copier. It runs after everything else has stopped and while the memory
 * holding the player's own code is being overwritten, so it must not call any
 * other function or touch any global: it only uses its argument, and it is
 * copied to the top of memory before it runs. */
__attribute__((section(".text.dolstub"), noinline, used, optimize("no-tree-loop-distribute-patterns")))
static void copier(DolPlan *p) {
    for (int i = 0; i < DOL_SECTIONS; i++) {
        uint32_t n = p->size[i];
        if (!n) continue;
        volatile unsigned char *dst = (volatile unsigned char *)p->addr[i];
        const volatile unsigned char *src = (const volatile unsigned char *)(p->image + p->off[i]);
        for (uint32_t k = 0; k < n; k++) dst[k] = src[k];
        for (uint32_t a = p->addr[i] & ~31u; a < p->addr[i] + n; a += 32)
            __asm__ volatile("dcbf 0,%0\n\ticbi 0,%0" : : "r"(a) : "memory");
    }
    if (p->bss_size) {
        volatile unsigned char *b = (volatile unsigned char *)p->bss_addr;
        for (uint32_t k = 0; k < p->bss_size; k++) b[k] = 0;
        for (uint32_t a = p->bss_addr & ~31u; a < p->bss_addr + p->bss_size; a += 32)
            __asm__ volatile("dcbf 0,%0" : : "r"(a) : "memory");
    }
    __asm__ volatile("sync\n\tisync\n\tmtctr %0\n\tbctr" : : "r"(p->entry) : "memory");
    for (;;) {}
}

int dolfile_launch(const char *path) {
    size_t len;
    unsigned char *file = read_file(path, &len);
    if (!file) return -1;
    DolPlan plan;
    uint32_t prog_end;
    if (!parse(file, len, &plan, &prog_end)) { free(file); return -1; }

    /* the copier is a few hundred bytes; copy a generous fixed block so its
     * exact size (which the compiler doesn't promise to expose) doesn't matter */
    const size_t stub_len = 2048;

    /* top of memory: [image][plan][copier][stack] just below MEM_HI */
    uint32_t top = MEM_HI - 0x1000;                    /* leave a little room at the very top */
    uint32_t stack_top = top & ~31u;
    uint32_t stub_at = (stack_top - 0x2000 - stub_len) & ~31u;   /* 8 KB of stack above it */
    uint32_t plan_at = (stub_at - sizeof(DolPlan) - 32) & ~31u;
    uint32_t image_at = (plan_at - len - 32) & ~31u;
    if (image_at < ((prog_end + 31) & ~31u)) {
        free(file);
        return -1;
    }
    plan.image = image_at;
    { char l[200]; snprintf(l, sizeof l, "start %s (%u bytes), programma eindigt op %08x, entry %08x", path, (unsigned)len, (unsigned)prog_end, (unsigned)plan.entry); dlog(l); }

    /* ---- point of no return: shut everything down ---- */
    for (int c = 0; c < 4; c++) PAD_ControlMotor(c, PAD_MOTOR_STOP);
    dol_before_jump();   /* main.c: sound, network, the SD card */
    VIDEO_SetBlack(TRUE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    /* the standard libogc hand-over, as other GameCube loaders do it: stops
     * the sound processor and every device, switches off the locked cache,
     * removes the exception handlers, ends the other threads and clears the
     * low-memory system values, so the next program starts from a clean
     * console (newer libogc2 builds leave more running than before). */
    SYS_ResetSystem(SYS_SHUTDOWN, 0, 0);
    IRQ_Disable();   /* no more interrupts or thread switches from here on */

    /* libogc2 takes the start of its heap from "Arena Lo" (0x80000030), which the
     * loader has to set to the end of the NEW program; left at ours, the next
     * program's heap can overlap its own data (black screen). Same as gcsh. */
    *(volatile uint32_t *)0x80000030 = (prog_end + 31) & ~31u;

    /* move everything up (the file buffer may overlap the destination: memmove) */
    memmove((void *)image_at, file, len);
    memcpy((void *)plan_at, &plan, sizeof(plan));
    memcpy((void *)stub_at, (const void *)copier, stub_len);
    DCFlushRange((void *)image_at, (u32)(stack_top - image_at));
    ICInvalidateRange((void *)stub_at, (u32)stub_len);

    /* switch to the new stack and jump into the copied copier (never returns) */
    __asm__ volatile(
        "mr 1,%0\n\t"
        "mr 3,%1\n\t"
        "mtctr %2\n\t"
        "bctr"
        : : "r"(stack_top - 64), "r"(plan_at), "r"(stub_at) : "memory");
    for (;;) {}
}

