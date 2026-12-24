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

static mutex_t lock = LWP_MUTEX_NULL;   // hoofddraad en SSH-draad loggen allebei
void netlog_init(void) { LWP_MutexInit(&lock, false); }

void netlog(const char *fmt, ...) {
    char line[200]; va_list a; va_start(a, fmt); vsnprintf(line, sizeof line, fmt, a); va_end(a);
    LWP_MutexLock(lock);
    static u32 t0; if (!t0) t0 = plat_ms();   // tijd sinds de eerste regel; de klok van de console kan verkeerd staan
    time_t t = time(NULL); struct tm *m = localtime(&t); char when[32] = "?";
    if (m) strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", m);
    char full[260]; int n = snprintf(full, sizeof full, "%s [+%.1f s] %s\n", when, (plat_ms() - t0) / 1000.0, line);
    if (n > (int)sizeof full - 1) n = sizeof full - 1;
    if (len + n <= sizeof buf) { memcpy(buf + len, full, n); len += n; }   // vol en geen SD: het begin van het probleem is het belangrijkst
    LWP_MutexUnlock(lock);
}

static void flush_locked(void) {
    if (!len || !fs_ok) return;
    struct stat st;
    mkdir("sd:/gcsh", 0777);
    if (!stat("sd:/gcsh/netlog.txt", &st) && st.st_size > LOG_MAX) { unlink("sd:/gcsh/netlog.old"); rename("sd:/gcsh/netlog.txt", "sd:/gcsh/netlog.old"); }
    int f = open("sd:/gcsh/netlog.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (f < 0) return;
    int ok = write(f, buf, len) == (int)len;
    if (!close(f) && ok) len = 0;
}
void netlog_flush(void) { LWP_MutexLock(lock); flush_locked(); LWP_MutexUnlock(lock); }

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

// libogc2 leest het ID van SP1 een keer, heel vroeg bij de start, en bewaart het ook als het fout was. De adapter wordt
// dan de hele sessie niet gevonden. Daarom vervangt de linker (--wrap) EXI_GetID: SP1 lezen we zelf, vers van de bus.
s32 __real_EXI_GetID(s32 chn, s32 dev, u32 *id);
s32 EXI_GetIDEx(s32 chn, s32 dev, u32 *id);
static u32 sp1_id;
static int id_ok(u32 id) { return id && id != 0xffffffff; }
static u32 sp1_read(void) {   // twee keer hetzelfde, anders 0
    u32 a = 0, b = 0;
#ifdef TEST_BADID
    static int bad = TEST_BADID; if (bad > 0) { bad--; return 0; }
#endif
    if (!EXI_LockEx(EXI_CHANNEL_0, EXI_DEVICE_2)) return 0;
    int ok = EXI_GetIDEx(EXI_CHANNEL_0, EXI_DEVICE_2, &a) && EXI_GetIDEx(EXI_CHANNEL_0, EXI_DEVICE_2, &b);
    EXI_Unlock(EXI_CHANNEL_0);
    return ok && a == b && id_ok(a) ? a : 0;
}
s32 __wrap_EXI_GetID(s32 chn, s32 dev, u32 *id) {
    if (chn != EXI_CHANNEL_0 || dev != EXI_DEVICE_2) return __real_EXI_GetID(chn, dev, id);
    if (!sp1_id) sp1_id = sp1_read();
    if (sp1_id) { *id = sp1_id; return 1; }
    return __real_EXI_GetID(chn, dev, id);
}
void netlog_wait_adapter(void) {
    u32 first = 0, t0 = plat_ms(); int n = 0; u8 ver = 0;
    __real_EXI_GetID(EXI_CHANNEL_0, EXI_DEVICE_2, &first);   // wat libogc2 bij de start las
    for (;; n++) {
        if (!sp1_id) sp1_id = sp1_read();
        if (sp1_id && sp1_id != W5500_CID) break;            // andere adapter (BBA, ...): niets meer te controleren
        if (sp1_id && EXI_LockEx(EXI_CHANNEL_0, EXI_DEVICE_2)) {   // de W5500 zelf: versieregister is altijd 4
            int ok = rd(0x39, &ver, 1); EXI_Unlock(EXI_CHANNEL_0);
            if (ok && ver == 4) break;
        }
        if (plat_ms() - t0 >= 2000) break;                   // geen adapter op SP1 (misschien in een kaartslot)
        usleep(20000);
    }
    if (n || (sp1_id && first != sp1_id))
        netlog("adapter on SP1 was not ready: first id=%08x, now id=%08x version=%02x after %u ms", (unsigned)first, (unsigned)sp1_id, ver, (unsigned)(plat_ms() - t0));
}
