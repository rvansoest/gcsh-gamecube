#include <fcntl.h>
#include <ogc/exi.h>
#include <ogc/lwp_watchdog.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "netlog.h"
#include "plat.h"

#define LOG_MAX (128 * 1024)
#define W5500_CID 0x03000000u
#define S0 (1u << 27)            // blok "socket 0" (lwIP gebruikt alleen die, als ruwe ethernetpoort)

static char buf[8192] __attribute__((aligned(32)));
static u32 len;
static int w5500 = -1;           // op EXI 0 apparaat 2 (SP1): -1 = nog niet gekeken

void netlog(const char *fmt, ...) {
    char line[200]; va_list a; va_start(a, fmt); vsnprintf(line, sizeof line, fmt, a); va_end(a);
    static u32 t0; if (!t0) t0 = plat_ms();   // tijd sinds de eerste regel; de klok van de console kan verkeerd staan
    time_t t = time(NULL); struct tm *m = localtime(&t); char when[32] = "?";
    if (m) strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", m);
    char full[260]; int n = snprintf(full, sizeof full, "%s [+%.1f s] %s\n", when, (plat_ms() - t0) / 1000.0, line);
    if (n > (int)sizeof full - 1) n = sizeof full - 1;
    if (len + n > sizeof buf) return;   // vol en geen SD: het begin van het probleem is het belangrijkst
    memcpy(buf + len, full, n); len += n;
}

void netlog_flush(void) {
    if (!len || !fs_ok) return;
    struct stat st;
    mkdir("sd:/gcsh", 0777);
    if (!stat("sd:/gcsh/netlog.txt", &st) && st.st_size > LOG_MAX) { unlink("sd:/gcsh/netlog.old"); rename("sd:/gcsh/netlog.txt", "sd:/gcsh/netlog.old"); }
    int f = open("sd:/gcsh/netlog.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (f < 0) return;
    int ok = write(f, buf, len) == (int)len;
    if (!close(f) && ok) len = 0;
}

// Zelfde protocol als w5500if.c in libogc2, maar traag (16 MHz) en alleen als de bus vrij is.
static int rd(u32 reg, void *to, int n) {
    static u8 tmp[32] __attribute__((aligned(32)));
    u32 cmd = (1u << 24) * (n == 1 ? 1 : 2) | reg; cmd = cmd << 16 | cmd >> 16;
    if (!EXI_Select(EXI_CHANNEL_0, EXI_DEVICE_2, EXI_SPEED16MHZ)) return 0;
    int ok = EXI_ImmEx(EXI_CHANNEL_0, &cmd, 3, EXI_WRITE) && EXI_ImmEx(EXI_CHANNEL_0, tmp, n, EXI_READ);
    ok = EXI_Deselect(EXI_CHANNEL_0) && ok;
    memcpy(to, tmp, n); return ok;
}
static int have(void) {
    if (w5500 < 0) { u32 id = 0; if (!EXI_GetID(EXI_CHANNEL_0, EXI_DEVICE_2, &id)) return 0; w5500 = id == W5500_CID; }
    return w5500;
}
int netlog_link(void) {
    u8 phy;
    if (!have() || !EXI_Lock(EXI_CHANNEL_0, EXI_DEVICE_2, NULL)) return -1;
    int ok = rd(0x2e, &phy, 1);
    EXI_Unlock(EXI_CHANNEL_0);
    return ok ? phy & 1 : -1;
}
void netlog_devices(void) {
    static const struct { s32 chn, dev; const char *name; } d[] = {
        {EXI_CHANNEL_0, EXI_DEVICE_2, "SP1"}, {EXI_CHANNEL_0, EXI_DEVICE_0, "slot A"}, {EXI_CHANNEL_1, EXI_DEVICE_0, "slot B"}, {EXI_CHANNEL_2, EXI_DEVICE_0, "SP2"}};
    for (int i = 0; i < 4; i++) {
        u32 id = 0; int ok = EXI_GetID(d[i].chn, d[i].dev, &id);
        netlog("  %-6s %s id=%08x%s", d[i].name, ok ? "answers" : "no answer", (unsigned)id, ok && id == W5500_CID ? " (W5500)" : "");
    }
}
void netlog_adapter(void) {
    u8 phy = 0, ver = 0, mr = 0, sr = 0, ir = 0, imr = 0; u16 txr = 0, txw = 0, rxr = 0, rxw = 0;
    if (!have()) { netlog("  no W5500 found on SP1"); return; }
    if (!EXI_Lock(EXI_CHANNEL_0, EXI_DEVICE_2, NULL)) { netlog("  W5500: bus busy"); return; }
    int ok = rd(0x2e, &phy, 1) & rd(0x39, &ver, 1) & rd(0x00, &mr, 1) & rd(S0 | 3, &sr, 1) & rd(S0 | 2, &ir, 1) & rd(0x18, &imr, 1) &
             rd(S0 | 0x22, &txr, 2) & rd(S0 | 0x24, &txw, 2) & rd(S0 | 0x28, &rxr, 2) & rd(S0 | 0x2a, &rxw, 2);
    EXI_Unlock(EXI_CHANNEL_0);
    // sent/received lopen op met elk pakket: staat 'received' stil, dan komt er niets binnen
    netlog("  W5500%s: link %s %s%s, version=%02x mode=%02x socket=%02x irq=%02x mask=%02x, sent=%u/%u received=%u/%u", ok ? "" : " (read error)",
           phy & 1 ? "UP" : "DOWN", phy & 2 ? "100M" : "10M", phy & 4 ? " full" : " half", ver, mr, sr, ir, imr, txr, txw, rxr, rxw);
}
