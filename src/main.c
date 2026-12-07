// gcsh voor GameCube: SSH-server (poort 22) over de BBA. Start via Swiss. SD (SD2SP2/SD Gecko) is optioneel.
#include <fat.h>
#include <gccore.h>
#include <network.h>
#include <ogc/lwp_watchdog.h>
#include <sdcard/gcsd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "gcsh.h"
#include "mc/monocypher-ed25519.h"
#include "plat.h"
#include "ssh.h"

#define PORT 22

// Console-uitvoer is gedeeld tussen threads: één slot, en een vaste statusbalk op regel 1.
static char ip[16];
static mutex_t ui_lock = LWP_MUTEX_NULL;
static volatile int ui_connected;
static char ui_ip[16], ui_user[40];
static int ui_printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static int ui_printf(const char *fmt, ...) {
    va_list a; va_start(a, fmt);
    if (ui_lock != LWP_MUTEX_NULL) LWP_MutexLock(ui_lock);
    int n = vprintf(fmt, a);
    if (ui_lock != LWP_MUTEX_NULL) LWP_MutexUnlock(ui_lock);
    va_end(a); return n;
}
#define printf(...) ui_printf(__VA_ARGS__)
static void draw_status(void) {
    char line[80]; int bg, fg = 30;
    if (ui_connected) { snprintf(line, sizeof line, " CONNECTED  %s@%s ", ui_user[0] ? ui_user : "?", ui_ip); bg = 42; }
    else if (ssh_pairing_active()) { snprintf(line, sizeof line, " PAIRING  %d s  - connect with ssh now ", ssh_pairing_remaining()); bg = 43; }
    else { snprintf(line, sizeof line, " WAITING  ssh %s ", ip); bg = 47; }
    if (ui_lock != LWP_MUTEX_NULL) LWP_MutexLock(ui_lock);
    (printf)("\x1b[s\x1b[1;1H\x1b[K\x1b[1;%d;%dm%s\x1b[0m\x1b[u", fg, bg, line);
    if (ui_lock != LWP_MUTEX_NULL) LWP_MutexUnlock(ui_lock);
}

const char *fs_root = "sd:";
int fs_ok;
static void *xfb;
static GXRModeObj *rmode;
static char infobuf[96];
static s32 cur_sock = -1;

// ---- platform ----
static u8 pool[64];
static void pool_mix(u32 extra) {   // verzamelt timing-jitter (pakketten, knoppen, video) in een SHA-512-pool
    u8 in[64 + 16]; u64 t = gettime(); u32 line = VIDEO_GetCurrentLine();
    memcpy(in, pool, 64); memcpy(in + 64, &t, 8); memcpy(in + 72, &extra, 4); memcpy(in + 76, &line, 4);
    crypto_sha512(pool, in, sizeof in);
}
void plat_entropy(uint8_t out[32]) {
    static u32 ctr; pool_mix(++ctr); memcpy(out, pool, 32);
}
uint32_t plat_ms(void) { return ticks_to_millisecs(gettime()); }
void plat_log(const char *fmt, ...) {
    va_list a; va_start(a, fmt);
    if (ui_lock != LWP_MUTEX_NULL) LWP_MutexLock(ui_lock);
    vprintf(fmt, a);
    if (ui_lock != LWP_MUTEX_NULL) LWP_MutexUnlock(ui_lock);
    va_end(a);
}
void plat_set_user(const char *n, uint32_t l) { if (l > sizeof ui_user - 1) l = sizeof ui_user - 1; memcpy(ui_user, n, l); ui_user[l] = 0; draw_status(); }
const char *plat_info(void) {
    snprintf(infobuf, sizeof infobuf, "gcsh/0.10 (" __DATE__ " " __TIME__ ") ip=%s sd=%s", ip, fs_ok ? "yes" : "no");
    return infobuf;
}
uint8_t *plat_dol_buffer(uint32_t len) { (void)len; return dol_buffer(); }
int plat_dol_valid(const uint8_t *b, uint32_t n) { DCFlushRange((void *)b, n); return dol_valid(b, n); }
static DISC_INTERFACE *sd_if;
void plat_dol_launch(uint8_t *b, uint32_t n) {
    (void)n; DCFlushRange(b, n);
    if (cur_sock >= 0) { usleep(300000); net_close(cur_sock); }   // geef het exit-bericht even de tijd
    // SD netjes loslaten: anders vindt de nieuwe DOL (bv. hifi-gc) de kaart/EXI-bus in een halve toestand en blijft hij hangen (zwart scherm)
    fatUnmount("sd:"); if (sd_if) sd_if->shutdown(sd_if);
    dol_launch(b);
}
// exit() zou naar het stock-IPL-scherm gaan (zonder PicoBoot/cubiboot); een hot reset start net als de resetknop weer je boot-menu.
static void leave(void) { if (cur_sock >= 0) net_close(cur_sock); SYS_ResetSystem(SYS_HOTRESET, 0, 0); for (;;) {} }
// `reset`: een hot reset valt op de originele IPL terug (cubiboot/PicoBoot laadt alleen bij een koude start). Daarom start
// reset eerst /swiss-gc.dol van de SD via de loader (zelfde pad als `run`); lukt dat niet, dan een hot reset.
void plat_reset(void) {
    if (fs_ok) {
        FILE *f = fopen("sd:/swiss-gc.dol", "rb");
        if (f) {
            u8 *buf = dol_buffer(); size_t n = fread(buf, 1, MAX_DOL, f); fclose(f);
            DCFlushRange(buf, n);
            if (n > 0 && dol_valid(buf, n)) plat_dol_launch(buf, n);   // keert niet terug
        }
    }
    usleep(300000); if (cur_sock >= 0) net_close(cur_sock); SYS_ResetSystem(SYS_HOTRESET, 0, 0);
}

// YCbCr 4:2:2 XFB -> RGB
uint8_t *plat_grab(uint32_t *w, uint32_t *h) {
    *w = rmode->fbWidth; *h = rmode->xfbHeight;
    const u8 *fb = VIDEO_GetCurrentFramebuffer();
    if (!fb) return NULL;
    uint8_t *o = malloc(*w * *h * 3); if (!o) return NULL;
    for (u32 y = 0; y < *h; y++) {
        const u8 *p = fb + y * *w * 2; u8 *d = o + y * *w * 3;
        for (u32 x = 0; x < *w; x += 2) {
            int Y0 = p[0] - 16, Cb = p[1] - 128, Y1 = p[2] - 16, Cr = p[3] - 128; p += 4;
            for (int k = 0; k < 2; k++) {
                int Y = (k ? Y1 : Y0) * 298;
                int r = (Y + 409 * Cr + 128) >> 8, g = (Y - 100 * Cb - 208 * Cr + 128) >> 8, b = (Y + 516 * Cb + 128) >> 8;
                *d++ = r < 0 ? 0 : r > 255 ? 255 : r; *d++ = g < 0 ? 0 : g > 255 ? 255 : g; *d++ = b < 0 ? 0 : b > 255 ? 255 : b;
            }
        }
    }
    return o;
}

static void video_init(void) {
    VIDEO_Init();
    PAD_Init();
    rmode = VIDEO_GetPreferredMode(NULL);
    xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(rmode));
    console_init(xfb, 20, 20, rmode->fbWidth, rmode->xfbHeight, rmode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(rmode);
    VIDEO_SetNextFramebuffer(xfb);
    VIDEO_SetBlack(FALSE);
    VIDEO_Flush();
    VIDEO_WaitVSync();
    if (rmode->viTVMode & VI_NON_INTERLACE) VIDEO_WaitVSync();
}

static int sd_init(void) {
    DISC_INTERFACE *ifs[] = {&__io_gcsd2, &__io_gcsdb, &__io_gcsda};
    const char *names[] = {"SD2SP2", "SD Gecko B", "SD Gecko A"};
    for (int i = 0; i < 3; i++) {
        if (ifs[i]->startup(ifs[i]) && ifs[i]->isInserted(ifs[i]) && fatMountSimple("sd", ifs[i])) { sd_if = ifs[i]; printf("SD: %s\n", names[i]); return 1; }
    }
    printf("SD: none (only run/screenshot/reset)\n");
    return 0;
}

// ---- netwerk-io voor ssh.c ----
static int net_rd(void *c, void *b, int n) { pool_mix((u32)gettick()); int r = net_recv(*(s32 *)c, b, n, 0); pool_mix((u32)gettick() ^ (u32)r); return r; }
static int net_wr(void *c, const void *b, int n) {
    const u8 *p = b;
    while (n > 0) { s32 k = net_send(*(s32 *)c, p, n > 1400 ? 1400 : n, 0); if (k <= 0) return -1; p += k; n -= k; }
    return 0;
}

// Controller in een eigen thread: de hoofdlus kan in net_accept/net_recv hangen en mag A/START niet blokkeren.
static void *pad_thread(void *arg) {
    (void)arg; int tick = 0;
    for (;;) {
        PAD_ScanPads();
        u32 pd = PAD_ButtonsDown(0) | PAD_ButtonsDown(1) | PAD_ButtonsDown(2) | PAD_ButtonsDown(3);
        pool_mix(pd);
        if (pd & PAD_BUTTON_START) { printf("START: back to the boot menu\n"); usleep(200000); leave(); }
        if (pd & PAD_BUTTON_A) { ssh_pair_start(60); printf("pairing mode 60 s: connect with ssh now\n"); draw_status(); }
        if (++tick >= 30) { tick = 0; draw_status(); }
        VIDEO_WaitVSync();
    }
    return NULL;
}

// Ruwe TCP-snelheidstest (RAM↔netwerk, geen SD, geen encryptie) over poort 22: een client die i.p.v. de SSH-banner "SEND <n>" of "RECV <n>" stuurt.
//   SEND: de GameCube stuurt n bytes (de pc meet).  RECV: de pc stuurt n bytes (de GameCube meet en meldt "DONE <bytes> <ms>").
// Niet-blokkerend met een tijdslimiet, zodat een afgebroken test de hoofdlus nooit kan blokkeren.
int plat_speed(io_t *io, const char *line) {
    s32 c = *(s32 *)io->ctx; static u8 buf[8192];
    unsigned long total = strtoul(line + 5, NULL, 10); if (total > 200u * 1024 * 1024) total = 200u * 1024 * 1024;
    for (unsigned i = 0; i < sizeof buf; i++) buf[i] = (u8)(i * 31);
    net_fcntl(c, 4, O_NONBLOCK);
    u64 t0 = gettime(), dead = t0 + secs_to_ticks(20); unsigned long done = 0; int ok = 1;
    if (!strncmp(line, "SEND ", 5)) {
        while (done < total && ok) { unsigned long k = total - done > sizeof buf ? sizeof buf : total - done; s32 r = net_send(c, buf, k, 0);
            if (r > 0) done += r; else if (r == -11) usleep(500); else ok = 0; if (gettime() > dead) ok = 0; }
        unsigned ms = (unsigned)ticks_to_millisecs(gettime() - t0); printf("speed SEND%s: %lu KB in %u ms = %u KB/s\n", ok ? "" : " (aborted)", done / 1024, ms, ms ? (unsigned)(done * 1000 / 1024 / ms) : 0);
    } else {
        net_send(c, "GO\n", 3, 0); t0 = gettime(); dead = t0 + secs_to_ticks(20);
        while (done < total && ok) { s32 r = net_recv(c, buf, sizeof buf, 0); if (r > 0) done += r; else if (r == -11) usleep(500); else ok = 0; if (gettime() > dead) ok = 0; }
        unsigned ms = (unsigned)ticks_to_millisecs(gettime() - t0); char rep[48]; int m = snprintf(rep, sizeof rep, "DONE %lu %u\n", done, ms); net_send(c, rep, m, 0);
        printf("speed RECV%s: %lu KB in %u ms = %u KB/s\n", ok ? "" : " (aborted)", done / 1024, ms, ms ? (unsigned)(done * 1000 / 1024 / ms) : 0);
    }
    return 0;
}

int main(void) {
    // Bovenste deel van MEM1 vrijhouden voor de DOL-buffer + loader-stub (zie loader.c)
    SYS_SetArena1Hi((void *)(0x81700000u - 0x1000 - MAX_DOL - 0x1000));
    video_init();
    LWP_MutexInit(&ui_lock, false);
    printf("\n\n  gcsh 0.10 (SSH)  build " __DATE__ " " __TIME__ "\n  ==============\n\n");
    // Eerst het netwerk, dan pas de SD: het proben van SD-slots A/B zit op hetzelfde EXI-kanaal (0) als de BBA.
    printf("BBA + DHCP...\n");
    for (;;) {
        s32 r = if_config(ip, NULL, NULL, true);
        if (r >= 0) break;
        printf("Network failed (code %d, tick %u).\n", (int)r, (unsigned)(gettime() / 1000));
        printf("Check adapter/cable/link light. A = retry, START = back to the boot menu\n");
        for (;;) {
            PAD_ScanPads(); u32 d = PAD_ButtonsDown(0);
            if (d & PAD_BUTTON_START) leave();
            if (d & PAD_BUTTON_A) break;
            VIDEO_WaitVSync();
        }
    }
    printf("IP: %s\n", ip);
    fs_ok = sd_init();
    printf("ssh <user>@%s\nA = pair (60 s): the next ssh key that connects is accepted\nSTART = back to the boot menu\n", ip);

    s32 srv = net_socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_len = sizeof sa; sa.sin_family = AF_INET; sa.sin_port = htons(PORT); sa.sin_addr.s_addr = INADDR_ANY;
    if (net_bind(srv, (struct sockaddr *)&sa, sizeof sa) < 0 || net_listen(srv, 1) < 0) { printf("bind/listen failed\n"); usleep(1500000); leave(); return 1; }
    net_fcntl(srv, 4 /* F_SETFL */, O_NONBLOCK);
    static lwp_t padt; LWP_CreateThread(&padt, pad_thread, NULL, NULL, 0, 64);
    for (;;) {
        struct sockaddr_in ca; socklen_t cl = sizeof ca;
        s32 c = net_accept(srv, (struct sockaddr *)&ca, &cl);
        if (c >= 0) {
            snprintf(ui_ip, sizeof ui_ip, "%s", inet_ntoa(ca.sin_addr)); ui_user[0] = 0; ui_connected = 1; draw_status();
            printf("\n>>> connection from %s <<<\n", ui_ip);
            net_fcntl(c, 4, 0);   // accepted socket weer blokkerend
            cur_sock = c;
            io_t io = {net_rd, net_wr, &c};
            ssh_serve(&io);
            net_close(c); cur_sock = -1;
            ui_connected = 0; draw_status();
            printf("connection from %s closed\n", ui_ip);
        } else usleep(20000);
    }
    return 0;
}
