// Test van de DOL-loader (src/loader.c) in Dolphin: laadt de ingebedde 'payload.dol' via dezelfde dol_launch() als gcsh.
// Geen netwerk nodig: bouw met ./build.sh in deze map; start in Dolphin.
#include <gccore.h>
#include <stdio.h>
#include <string.h>
#include "gcsh.h"
#include "plat.h"
__asm__(".section .rodata\n.balign 32\n.global payload\npayload:\n.incbin \"payload.dol\"\n.global payload_end\npayload_end:\n.text\n");
extern const u8 payload[], payload_end[];
int main(void) {
    SYS_SetArena1Hi((void *)(0x81700000u - 0x1000 - MAX_DOL - 0x1000));   // zoals gcsh: buffergebied vrijhouden
    VIDEO_Init(); PAD_Init();
    GXRModeObj *rm = VIDEO_GetPreferredMode(NULL); void *xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rm));
    console_init(xfb, 20, 20, rm->fbWidth, rm->xfbHeight, rm->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(rm); VIDEO_SetNextFramebuffer(xfb); VIDEO_SetBlack(FALSE); VIDEO_Flush(); VIDEO_WaitVSync();
    u32 len = (u32)(payload_end - payload);
    printf("\n\n loadertest: payload %u bytes\n", (unsigned)len);
    u8 *buf = dol_buffer(); memcpy(buf, payload, len); DCFlushRange(buf, len);
    if (!dol_valid(buf, len)) { printf(" dol_valid: NEE\n"); for (;;) VIDEO_WaitVSync(); }
    printf(" dol_valid: ja, starten...\n"); for (int i = 0; i < 60; i++) VIDEO_WaitVSync();
    dol_launch(buf);
    return 0;
}
