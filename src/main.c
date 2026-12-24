// gcsh voor GameCube: SSH-server (poort 22) over de BBA. Start via Swiss. SD (SD2SP2/SD Gecko) is optioneel.
#include <dirent.h>
#include <fat.h>
#include <gccore.h>
#include <network.h>
#include <ogc/lwp_watchdog.h>
#include <sdcard/gcsd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "dolfile.h"
#include "gcsh.h"
#include "mc/monocypher-ed25519.h"
#include "netlog.h"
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
// De klokchip telt gewoon door; het SRAM bewaart het verschil met de lokale tijd sinds 2000 (zo doet het IPL-menu het ook).
extern u32 __SYS_GetRTC(u32 *rtc);
extern u32 __SYS_SyncSram(void);
#define SEC_2000 946684800LL
static int rtc_read(u32 *rtc) {   // de EXI-bus is gedeeld met de netwerkadapter: een paar keer proberen
    for (int i = 0; i < 50; i++) { if (__SYS_GetRTC(rtc)) return 1; usleep(10000); }
    return 0;
}
int plat_clock_get(uint32_t *rtc, uint32_t *bias) { u32 r; if (!rtc_read(&r)) return 0; *rtc = r; *bias = SYS_GetCounterBias(); return 1; }
int plat_clock_set(int64_t t) {
    u32 rtc; if (t < SEC_2000 || t - SEC_2000 > 0xffffffffLL || !rtc_read(&rtc)) return 0;
    u32 bias = (u32)(t - SEC_2000) - rtc;
    SYS_SetCounterBias(bias);
    int i = 0; while (!__SYS_SyncSram()) { if (++i > 200) return 0; usleep(10000); }
    if (SYS_GetCounterBias() != bias) return 0;
    struct timespec ts = {.tv_sec = t}; clock_settime(CLOCK_REALTIME, &ts);
    return 1;
}
void plat_log(const char *fmt, ...) {
    va_list a; va_start(a, fmt);
    if (ui_lock != LWP_MUTEX_NULL) LWP_MutexLock(ui_lock);
    vprintf(fmt, a);
    if (ui_lock != LWP_MUTEX_NULL) LWP_MutexUnlock(ui_lock);
    va_end(a);
}
void plat_set_user(const char *n, uint32_t l) { if (l > sizeof ui_user - 1) l = sizeof ui_user - 1; memcpy(ui_user, n, l); ui_user[l] = 0; draw_status(); }
const char *plat_info(void) {
    snprintf(infobuf, sizeof infobuf, "gcsh/0.15 (" __DATE__ " " __TIME__ ") ip=%s sd=%s", ip, fs_ok ? "yes" : "no");
    return infobuf;
}
uint8_t *plat_dol_buffer(uint32_t len) { (void)len; return dol_buffer(); }
int plat_dol_valid(const uint8_t *b, uint32_t n) { DCFlushRange((void *)b, n); return dol_valid(b, n); }
static DISC_INTERFACE *sd_if;
int plat_sd_slot(void) { return !fs_ok ? -1 : sd_if == &__io_gcsda ? 0 : sd_if == &__io_gcsdb ? 1 : -1; }
// Een ander programma starten kan alleen vanaf de hoofddraad (vanaf een andere draad bleef het scherm zwart). De
// SSH-draad zet daarom alleen een verzoek neer en wacht; de hoofddraad (controllerlus) voert het uit.
enum { REQ_NONE, REQ_LOADER, REQ_DOL };
static volatile int launch_req = REQ_NONE;
static uint8_t *launch_buf;
static uint32_t launch_len;
static void request_launch(int what) { launch_req = what; for (;;) usleep(100000); }
void plat_dol_launch(uint8_t *b, uint32_t n) { launch_buf = b; launch_len = n; request_launch(REQ_DOL); }
static void launch_dol(uint8_t *b, uint32_t n) {
    DCFlushRange(b, n);
    if (cur_sock >= 0) { usleep(300000); net_close(cur_sock); }   // geef het exit-bericht even de tijd
    // SD netjes loslaten: anders vindt de nieuwe DOL (bv. hifi-gc) de kaart/EXI-bus in een halve toestand en blijft hij hangen (zwart scherm)
    fatUnmount("sd:"); if (sd_if) sd_if->shutdown(sd_if);
    dol_launch(b);
}
// Terug naar de loader. exit() en een hot reset komen uit op de originele IPL (cubiboot/PicoBoot laadt alleen bij een
// koude start), dus starten we zelf de loader van de SD: dezelfde volgorde als de spellen. Lukt dat niet, dan een hot reset.
void dlog(const char *msg) { plat_log("%s\n", msg); }
void dol_before_jump(void) {
    if (cur_sock >= 0) net_close(cur_sock);
    fatUnmount("sd:"); if (sd_if) sd_if->shutdown(sd_if);
}
static void start_loader(void) {
    static const char *const usual[] = {"sd:/autoexec.dol", "sd:/boot.dol", "sd:/ipl.dol"};
    static char path[96]; struct stat st;
    path[0] = 0;
    for (int i = 0; i < 3 && !path[0]; i++) if (!stat(usual[i], &st)) snprintf(path, sizeof path, "%s", usual[i]);
    DIR *d = path[0] ? NULL : opendir("sd:/");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            size_t l = strlen(e->d_name);
            if (l > 4 && !strncasecmp(e->d_name, "swiss", 5) && !strcasecmp(e->d_name + l - 4, ".dol")) { snprintf(path, sizeof path, "sd:/%.80s", e->d_name); break; }
        }
        closedir(d);
    }
    if (path[0]) { dolfile_launch(path); plat_log("starting %s failed\n", path); }   // keert alleen terug als het niet lukt
}
static void leave(void) {
    if (fs_ok) start_loader();
    if (cur_sock >= 0) net_close(cur_sock); SYS_ResetSystem(SYS_HOTRESET, 0, 0); for (;;) {}
}
void plat_reset(void) { usleep(300000); request_launch(REQ_LOADER); }   // even tijd voor het antwoord aan de client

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
// Er is maar een verbinding tegelijk. Een client die niets zegt of verdwenen is, mag de volgende daarom niet eindeloos ophouden.
#define T_FIRST 5000     // eerste teken van een nieuwe verbinding (ms)
#define T_LOGIN 30000    // hele aanmelding
#define T_IDLE  10000    // ingelogd en stil: pas sluiten als een ander wacht
#define T_SEND  30000    // de andere kant neemt niets meer aan
typedef struct { s32 c, srv; io_t io; u32 t0; int got; const char *why; } conn_t;
static int sock_ready(s32 s, int wr, int ms) {
    fd_set f; FD_ZERO(&f); FD_SET(s, &f); struct timeval tv = {ms / 1000, ms % 1000 * 1000};
    return net_select(s + 1, wr ? NULL : &f, wr ? &f : NULL, NULL, &tv) > 0;
}
static int net_rd(void *ctx, void *b, int n) {
    conn_t *q = ctx; u32 t = plat_ms(); pool_mix((u32)gettick());
    while (!sock_ready(q->c, 0, 250)) {
        u32 now = plat_ms();
        if (!q->got && now - q->t0 >= T_FIRST) q->why = "it said nothing";
        else if (!q->io.authed && now - q->t0 >= T_LOGIN) q->why = "the login took too long";
        else if (!q->io.authed && now - q->t0 >= T_IDLE && sock_ready(q->srv, 0, 0)) q->why = "login not finished while another client was waiting";
        else if (q->io.authed && now - t >= T_IDLE && sock_ready(q->srv, 0, 0)) q->why = "idle while another client was waiting";
        if (q->why) return -1;
    }
    int r = net_recv(q->c, b, n, 0); if (r > 0) q->got = 1;
    pool_mix((u32)gettick() ^ (u32)r); return r;
}
static int net_wr(void *ctx, const void *b, int n) {
    conn_t *q = ctx; const u8 *p = b;
    while (n > 0) {
        u32 t = plat_ms();
        while (!sock_ready(q->c, 1, 250)) {   // klaar = meer dan 5840 bytes vrij, dus net_send blokkeert daarna niet
            u32 err = 0, el = plat_ms() - t; socklen_t l = sizeof err;
            if (net_getsockopt(q->c, SOL_SOCKET, SO_ERROR, &err, &l) < 0 || err) return -1;
            if (el >= T_SEND || (el >= T_IDLE && sock_ready(q->srv, 0, 0))) { q->why = "it stopped receiving"; return -1; }
        }
        s32 k = net_send(q->c, p, n > 1400 ? 1400 : n, 0); if (k <= 0) return -1; p += k; n -= k;
    }
    return 0;
}

static void net_watch(void);
// Controller op de hoofddraad: de SSH-draad kan in net_accept/net_recv hangen en mag A/START niet blokkeren.
static void pad_loop(void) {
    int tick = 0;
    for (;;) {
        PAD_ScanPads();
        u32 pd = PAD_ButtonsDown(0) | PAD_ButtonsDown(1) | PAD_ButtonsDown(2) | PAD_ButtonsDown(3);
        pool_mix(pd);
        if (pd & PAD_BUTTON_START) { printf("START: back to the loader\n"); usleep(200000); leave(); }
        if (launch_req == REQ_LOADER) leave();
        if (launch_req == REQ_DOL) launch_dol(launch_buf, launch_len);   // keert niet terug
        if (pd & PAD_BUTTON_A) { ssh_pair_start(60); printf("pairing mode 60 s: connect with ssh now\n"); draw_status(); }
        if (++tick >= 30) { tick = 0; draw_status(); net_watch(); }
        VIDEO_WaitVSync();
    }
}

// Ruwe TCP-snelheidstest (RAM↔netwerk, geen SD, geen encryptie) over poort 22: een client die i.p.v. de SSH-banner "SEND <n>" of "RECV <n>" stuurt.
//   SEND: de GameCube stuurt n bytes (de pc meet).  RECV: de pc stuurt n bytes (de GameCube meet en meldt "DONE <bytes> <ms>").
// Niet-blokkerend met een tijdslimiet, zodat een afgebroken test de hoofdlus nooit kan blokkeren.
int plat_speed(io_t *io, const char *line) {
    s32 c = ((conn_t *)io->ctx)->c; static u8 buf[8192];
    unsigned long total = strtoul(line + 5, NULL, 10); if (total > 200u * 1024 * 1024) total = 200u * 1024 * 1024;
    for (unsigned i = 0; i < sizeof buf; i++) buf[i] = (u8)(i * 31);
    net_fcntl(c, 4, O_NONBLOCK);
    u64 t0 = gettime(), dead = t0 + secs_to_ticks(20); unsigned long done = 0; int ok = 1;
    if (!strncmp(line, "SEND ", 5)) {
        while (done < total && ok) { unsigned long k = total - done > 5840 ? 5840 : total - done; s32 r = sock_ready(c, 1, 100) ? net_send(c, buf, k, 0) : -11;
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

static void *server_thread(void *arg);

// ---- netwerk starten ----
static volatile int cfg_done; static volatile s32 cfg_ret;
static void *cfg_thread(void *arg) { (void)arg; cfg_ret = if_config(ip, NULL, NULL, true); cfg_done = 1; return NULL; }
// if_config kan maar een keer: een tweede aanroep doet niets en meldt toch 0. Bij -2 (nog geen link of geen DHCP-antwoord)
// zoekt lwIP op de achtergrond door, dus wachten we op een adres. Bij -1 (geen adapter) helpt alleen opnieuw starten.
static void net_start(void) {
    // Eerst het netwerk, dan pas de SD: het proben van SD-slots A/B zit op hetzelfde EXI-kanaal (0) als de BBA.
    printf("BBA + DHCP...\n");
    netlog_wait_adapter();
    u32 t0 = plat_ms(); static lwp_t th;
    if (LWP_CreateThread(&th, cfg_thread, NULL, NULL, 64 * 1024, 64) < 0) cfg_thread(NULL);
    while (!cfg_done && plat_ms() - t0 < 45000) {   // eigen draad: hangt de adapter, dan blijft START werken en komt er een log
        PAD_ScanPads();
        if ((PAD_ButtonsDown(0) | PAD_ButtonsDown(1) | PAD_ButtonsDown(2) | PAD_ButtonsDown(3)) & PAD_BUTTON_START) { printf("START: back to the loader\n"); leave(); }
        VIDEO_WaitVSync();
    }
    int hung = !cfg_done; s32 r = hung ? 0 : cfg_ret; u32 took = plat_ms() - t0;
    fs_ok = sd_init();
    if (hung || r < 0 || !net_gethostip()) {
        netlog("NETWORK FAILED: %s, code %d, after %u ms (gcsh 0.15)", hung ? "adapter start hangs" : r == -1 ? "no adapter found" : "no link or no DHCP answer", (int)r, (unsigned)took);
        netlog_devices(); netlog_adapter(); netlog_flush();
        printf("\nNetwork failed: %s (code %d).\n", hung ? "the adapter does not respond" : r == -1 ? "no adapter found" : "no link or no DHCP answer yet", (int)r);
        printf("%s\n", fs_ok ? "Details: SD:/gcsh/netlog.txt" : "No SD card, so no log.");
        printf("%sA = restart gcsh, START = back to the loader\n", r == -1 || hung ? "" : "Check the cable. Still trying...\n");
        u32 last = plat_ms(), polled = last, every = 5000; int link = netlog_link();
        while (!net_gethostip()) {
            PAD_ScanPads(); u32 d = PAD_ButtonsDown(0) | PAD_ButtonsDown(1) | PAD_ButtonsDown(2) | PAD_ButtonsDown(3), now = plat_ms();
            if (d & PAD_BUTTON_START) { netlog("START pressed, giving up"); netlog_flush(); leave(); }
            if (d & PAD_BUTTON_A) {
                netlog("A pressed, restarting gcsh"); netlog_flush();
                if (fs_ok) dolfile_launch("sd:/apps/gcsh/default.dol");   // keert alleen terug als het niet lukt
                printf("Restart failed: /apps/gcsh/default.dol cannot be started\n");
            }
            int l = -1; if (now - polled >= 1000) { polled = now; l = netlog_link(); }
            if ((l >= 0 && l != link) || now - last >= every) {
                if (l >= 0 && l != link) { link = l; printf("Link %s\n", l ? "up" : "down"); }
                netlog("still no address"); netlog_adapter(); netlog_flush();
                last = now; if (now - t0 > 120000) every = 60000;
            }
            VIDEO_WaitVSync();
        }
        snprintf(ip, sizeof ip, "%s", inet_ntoa((struct in_addr){net_gethostip()}));
        netlog("network came up after all, %u ms after the start, ip %s", (unsigned)(plat_ms() - t0), ip); netlog_adapter();
    } else netlog("network ok in %u ms, ip %s (gcsh 0.15)", (unsigned)took, ip);
    netlog_flush();
    printf("IP: %s\n", ip);
}
// Tijdens het draaien: kabel los, link weg of een ander adres komt ook in het log.
static void net_watch(void) {
    static u32 last, addr; static int link = 1;
    u32 now = plat_ms(); if (now - last < 2000) return;
    last = now;
    int l = netlog_link(); u32 a = net_gethostip();
    if (!addr) addr = a;
    if ((l < 0 || l == link) && a == addr) return;
    if (l >= 0 && l != link) { link = l; netlog("link %s", l ? "is back" : "LOST"); printf("network link %s\n", l ? "is back" : "lost"); }
    if (a != addr) { addr = a; netlog("ip address changed to %s", inet_ntoa((struct in_addr){a})); }
    netlog_adapter(); netlog_flush();
}

int main(void) {
    // Bovenste deel van MEM1 vrijhouden voor de DOL-buffer + loader-stub (zie loader.c)
    SYS_SetArena1Hi((void *)(0x81700000u - 0x1000 - MAX_DOL - 0x1000));
    video_init();
    LWP_MutexInit(&ui_lock, false); netlog_init();
    printf("\n\n  gcsh 0.15 (SSH)  build " __DATE__ " " __TIME__ "\n  ==============\n\n");
    net_start();
    printf("ssh <user>@%s\nA = pair (60 s): the next ssh key that connects is accepted\nSTART = back to the loader\n", ip);

    s32 srv = net_socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in sa; memset(&sa, 0, sizeof sa);
    sa.sin_len = sizeof sa; sa.sin_family = AF_INET; sa.sin_port = htons(PORT); sa.sin_addr.s_addr = INADDR_ANY;
    if (net_bind(srv, (struct sockaddr *)&sa, sizeof sa) < 0 || net_listen(srv, 1) < 0) { printf("bind/listen failed\n"); usleep(1500000); leave(); return 1; }
    net_fcntl(srv, 4 /* F_SETFL */, O_NONBLOCK);
    static s32 srv_sock; srv_sock = srv;
    static lwp_t srvt; if (LWP_CreateThread(&srvt, server_thread, &srv_sock, NULL, 256 * 1024, 64) < 0) { printf("thread failed\n"); usleep(1500000); leave(); }
    pad_loop();
    return 0;
}

static void *server_thread(void *arg) {
    s32 srv = *(s32 *)arg;
    for (;;) {
        struct sockaddr_in ca; socklen_t cl = sizeof ca;
        s32 c = net_accept(srv, (struct sockaddr *)&ca, &cl);
        if (c >= 0) {
            snprintf(ui_ip, sizeof ui_ip, "%s", inet_ntoa(ca.sin_addr)); ui_user[0] = 0; ui_connected = 1; draw_status();
            printf("\n>>> connection from %s <<<\n", ui_ip);
            net_fcntl(c, 4, 0);   // accepted socket weer blokkerend
            cur_sock = c;
            conn_t q = {.c = c, .srv = srv, .t0 = plat_ms()}; q.io = (io_t){net_rd, net_wr, &q, 0};
            ssh_serve(&q.io);
            if (q.why) {
                printf("dropped %s: %s\n", ui_ip, q.why);
                netlog("connection from %s dropped after %u s: %s", ui_ip, (unsigned)((plat_ms() - q.t0) / 1000), q.why); netlog_flush();
            }
            net_close(c); cur_sock = -1;
            ui_connected = 0; draw_status();
            printf("connection from %s closed\n", ui_ip);
        } else usleep(20000);
    }
    return NULL;
}
