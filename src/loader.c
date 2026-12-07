// RAM-DOL-loader: kopieert DOL-secties via een gerelokeerde stub bovenin het geheugen en springt naar de entry.
#include <gccore.h>
#include <network.h>
#include <stdint.h>
#include <string.h>
#include "gcsh.h"
#include "plat.h"

#define STUB_ADDR 0x81700000u
#define DOL_BASE (STUB_ADDR - 0x1000 - MAX_DOL)   // vast gereserveerd DOL-buffergebied (zie main.c)

// Opschoning vóór de sprong is per bit uit te zetten (gcsh run <masker>), om uit te zoeken wat een zwart scherm veroorzaakt:
// 1 = Arena Lo niet zetten, 2 = VI-interrupts niet wissen, 4 = EXI niet aanraken, 8 = PI/SI niet aanraken, 16 = scherm niet zwart zetten,
// 32 = eerst SYS_ResetSystem(SYS_SHUTDOWN) (het gedrag van de eerste loader, 11-22, dat wél werkte). Voorbeeld: 46 = SHUTDOWN + Arena Lo, eigen opschoning uit.
u32 ld_variant = 62;   // standaard (op de Cube bevestigd 2026-11-24): SYS_SHUTDOWN + Arena Lo, eigen opschoning uit

typedef struct {
    u32 text_off[7], data_off[11], text_addr[7], data_addr[11], text_len[7], data_len[11];
    u32 bss_addr, bss_len, entry, pad[7];
} dolhdr;

// Stub: position-independent, geen functie-aanroepen. Kopieert secties, wist bss, invalideert caches, springt.
__attribute__((noreturn, section(".text.stub"), optimize("no-tree-loop-distribute-patterns", "O1"))) static void stub(const u8 *dol) {
    const dolhdr *h = (const dolhdr *)dol;
    for (int i = 0; i < 18; i++) {
        u32 off = i < 7 ? h->text_off[i] : h->data_off[i - 7];
        u32 addr = i < 7 ? h->text_addr[i] : h->data_addr[i - 7];
        u32 len = i < 7 ? h->text_len[i] : h->data_len[i - 7];
        if (!len) continue;
        u8 *d = (u8 *)addr; const u8 *s = dol + off;
        for (u32 n = 0; n < len; n++) d[n] = s[n];
        for (u32 n = 0; n < len + 32; n += 32) {
            __asm__ volatile("dcbf 0,%0; sync; icbi 0,%0" :: "r"((u32)d + n));
        }
    }
    u8 *b = (u8 *)h->bss_addr;
    for (u32 n = 0; n < h->bss_len; n++) b[n] = 0;
    __asm__ volatile("sync; isync");
    void (*entry)(void) = (void (*)(void))h->entry;
    entry();
    for (;;) {}
}
__attribute__((section(".text.stub"))) static void stub_end(void) {}

int dol_valid(const u8 *buf, u32 len) {
    if (len < sizeof(dolhdr)) return 0;
    const dolhdr *h = (const dolhdr *)buf;
    for (int i = 0; i < 18; i++) {
        u32 off = i < 7 ? h->text_off[i] : h->data_off[i - 7];
        u32 addr = i < 7 ? h->text_addr[i] : h->data_addr[i - 7];
        u32 sz = i < 7 ? h->text_len[i] : h->data_len[i - 7];
        if (!sz) continue;
        if (off + sz > len || off + sz < off) return 0;
        if (addr < 0x80000000u || addr >= DOL_BASE || sz > DOL_BASE - addr) return 0;   // zou de stub of de DOL-buffer raken
    }
    if (h->bss_len && (h->bss_addr < 0x80000000u || h->bss_addr >= DOL_BASE || h->bss_len > DOL_BASE - h->bss_addr)) return 0;
    return h->entry >= 0x80000000u && h->entry < DOL_BASE;
}

// Buffer moet in de bovenste ruimte onder STUB_ADDR staan; zie dol_buffer().
void dol_launch(u8 *buf) {
    // Gerichte opschoning i.p.v. SYS_ResetSystem(SYS_SHUTDOWN) (dat sloot threads/exceptions en liet de SI-polling half
    // uitgeschakeld achter, waardoor de controller in de nieuwe DOL niet werkte).
    // libogc(2) haalt zijn heap-begin uit 0x80000030 ("Arena Lo", door de laadder gezet). Dat moet na de NIEUWE DOL staan,
    // anders loopt de heap van een grotere DOL over zijn eigen bss/data heen (zwart scherm bij grote DOL's).
    {
        const dolhdr *h = (const dolhdr *)buf; u32 end = h->bss_len ? h->bss_addr + h->bss_len : 0;
        for (int i = 0; i < 18; i++) { u32 a = i < 7 ? h->text_addr[i] : h->data_addr[i - 7], l = i < 7 ? h->text_len[i] : h->data_len[i - 7]; if (l && a + l > end) end = a + l; }
        if (!(ld_variant & 1)) *(volatile u32 *)0x80000030 = (end + 31) & ~31u;
    }
    if (ld_variant & 32) SYS_ResetSystem(SYS_SHUTDOWN, 0, 0);
    if (!(ld_variant & 16)) { VIDEO_SetBlack(TRUE); VIDEO_Flush(); VIDEO_WaitVSync(); }
    AUDIO_StopDMA();
    IRQ_Disable();
    if (!(ld_variant & 8)) {
        volatile u32 *pi = (volatile u32 *)0xCC003000;     // PI: alle interrupt-bronnen maskeren en wissen
        pi[1] = 0; pi[0] = 0xFFFFFFFF;
        volatile u32 *si = (volatile u32 *)0xCC006400;     // SI: polling uit, transfer-interrupt wissen en maskeren
        si[0x30 / 4] = 0; si[0x34 / 4] = 0x80000000;
    }
    if (!(ld_variant & 4)) { volatile u32 *exi = (volatile u32 *)0xCC006800; exi[0] = 0x080A; exi[5] = 0x080A; exi[10] = 0x080A; }   // EXI: maskers uit, vlaggen wissen (W5500-INT)
    if (!(ld_variant & 2)) { volatile u32 *vi = (volatile u32 *)0xCC002030; for (int i = 0; i < 4; i++) vi[i] = 0; }   // VI: display-interrupts uit en gewist
    size_t sz = (size_t)((u8 *)stub_end - (u8 *)stub);
    memcpy((void *)STUB_ADDR, (void *)stub, sz);
    DCFlushRange((void *)STUB_ADDR, sz + 32);
    ICInvalidateRange((void *)STUB_ADDR, sz + 32);
    // The stub must not run on our own stack: it lives in our bss, which the new DOL's sections overwrite, and the
    // stub still writes to its frame (saved LR) after copying, corrupting one word of the new program.
    // Switch to the unused 4 KB gap between the DOL buffer and the stub first.
    register const u8 *arg asm("r3") = buf;
    __asm__ volatile("mr 1,%1; li 0,0; stw 0,0(1); mtctr %2; bctr"
                     :: "r"(arg), "b"(STUB_ADDR - 0x40), "b"(STUB_ADDR));
    __builtin_unreachable();
}

u8 *dol_buffer(void) { return (u8 *)DOL_BASE; }
