#include <stdint.h>
uint32_t ld_variant;
// Host-test: draait dezelfde SSH-server op de PC (TCP 2222, root = map) om met echte ssh/sftp/scp te testen.
// Bouwen: make -f Makefile.host ; ./hosttest <root-map> [poort]
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include "plat.h"

const char *fs_root; int fs_ok = 1;
void plat_entropy(uint8_t o[32]) { int f = open("/dev/urandom", O_RDONLY); if (read(f, o, 32) != 32) {} close(f); }
void plat_log(const char *fmt, ...) { va_list a; va_start(a, fmt); vfprintf(stderr, fmt, a); va_end(a); }
uint8_t *plat_grab(uint32_t *w, uint32_t *h) {
    *w = 64; *h = 48; uint8_t *p = malloc(64 * 48 * 3);
    for (int y = 0; y < 48; y++) for (int x = 0; x < 64; x++) { uint8_t *q = p + (y * 64 + x) * 3; q[0] = x * 4; q[1] = y * 5; q[2] = 128; }
    return p;
}
static uint8_t *dolbuf;
uint8_t *plat_dol_buffer(uint32_t len) { (void)len; if (!dolbuf) dolbuf = aligned_alloc(32, MAX_DOL); return dolbuf; }
int plat_dol_valid(const uint8_t *b, uint32_t n) { return n >= 0x100 && b[0] == 0; }
void plat_dol_launch(uint8_t *b, uint32_t n) { fprintf(stderr, "[host] zou DOL starten: %u bytes\n", (unsigned)n); }
static int64_t clk;
int plat_clock_get(uint32_t *rtc, uint32_t *bias) { *rtc = 1; *bias = (uint32_t)(clk - 946684801); return 1; }
int plat_clock_set(int64_t t) { clk = t; fprintf(stderr, "[host] klok: %lld\n", (long long)t); return 1; }
int plat_sd_slot(void) { return -1; }
void plat_reset(void) { fprintf(stderr, "[host] reset\n"); }
int plat_speed(io_t *io, const char *line) { (void)io; (void)line; return 0; }
void plat_set_user(const char *n, uint32_t l) { (void)n; (void)l; }
const char *plat_info(void) { return "gcsh host-test"; }
#include <time.h>
uint32_t plat_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000u + t.tv_nsec / 1000000u; }

extern void ssh_serve(io_t *);

static int rd(void *c, void *b, int n) { return read(*(int *)c, b, n); }
static int wr(void *c, const void *b, int n) { const char *p = b; while (n > 0) { int k = write(*(int *)c, p, n); if (k <= 0) return -1; p += k; n -= k; } return 0; }
int main(int argc, char **argv) {
    fs_root = argc > 1 ? argv[1] : "/tmp/gcroot"; int port = argc > 2 ? atoi(argv[2]) : 2222;
    int s = socket(AF_INET, SOCK_STREAM, 0), one = 1; setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (bind(s, (void *)&a, sizeof a) || listen(s, 1)) { perror("bind"); return 1; }
    if (getenv("GCSH_PAIR")) ssh_pair_start(60);
    for (;;) { int c = accept(s, NULL, NULL); io_t io = {rd, wr, &c}; ssh_serve(&io); close(c); }
}
