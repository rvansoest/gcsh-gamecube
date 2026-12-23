// Interactieve shell + exec-commando's (ls, cat, cp, mv, rm, mkdir, screenshot, run, put, reset, info).
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
#include "sdio.h"
#include "mc.h"
#include "plat.h"
#include "shell.h"
extern uint32_t ld_variant;   // loader-masker (loader.c); op de host in hosttest.c

void fs_abs(const char *cwd, const char *in, char *out, size_t sz) {
    char full[1024];
    if (in[0] == '/') snprintf(full, sizeof full, "%s", in); else snprintf(full, sizeof full, "%s/%s", cwd, in);
    char *comp[64]; int nc = 0; char *save = NULL;
    for (char *t = strtok_r(full, "/", &save); t; t = strtok_r(NULL, "/", &save)) {
        if (!strcmp(t, ".")) continue;
        if (!strcmp(t, "..")) { if (nc) nc--; continue; }
        if (nc < 64) comp[nc++] = t;
    }
    size_t o = 0; out[0] = 0;
    if (!nc) { snprintf(out, sz, "/"); return; }
    for (int i = 0; i < nc && o + 2 < sz; i++) o += snprintf(out + o, sz - o, "/%s", comp[i]);
}
void fs_real(const char *logical, char *out, size_t sz) {
    snprintf(out, sz, "%s%s", fs_root, !strcmp(logical, "/") ? "/" : logical);
}

typedef struct {
    char cwd[256];
    char line[256]; int len, esc;
    // stream-modus (put/run via stdin)
    int mode;            // 0 = shell, 1 = put, 2 = run (stdin), 3 = mc put
    mc_put_t mc;
    FILE *f; uint8_t *buf; uint32_t blen; int fail;
} shell_t;

static void out(sess_t *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void out(sess_t *s, const char *fmt, ...) {
    char b[600], c[1300]; va_list a; va_start(a, fmt); int n = vsnprintf(b, sizeof b, fmt, a); va_end(a);
    if (n > (int)sizeof b - 1) n = sizeof b - 1;
    int o = 0;
    for (int i = 0; i < n; i++) { if (b[i] == '\n' && s->pty) c[o++] = '\r'; c[o++] = b[i]; }
    ch_write(s, c, o);
}

// ---- PNG (onbewerkt: stored deflate-blokken) ----
static uint32_t crc_tab[256]; static int crc_init;
static uint32_t crc32u(uint32_t c, const uint8_t *p, size_t n) {
    if (!crc_init) { for (uint32_t i = 0; i < 256; i++) { uint32_t v = i; for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1; crc_tab[i] = v; } crc_init = 1; }
    c = ~c; while (n--) c = crc_tab[(c ^ *p++) & 0xff] ^ (c >> 8); return ~c;
}
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static uint8_t *png_encode(const uint8_t *rgb, uint32_t w, uint32_t h, uint32_t *outlen) {
    uint32_t rawlen = h * (w * 3 + 1), nblk = (rawlen + 65534) / 65535;
    uint32_t zlen = 2 + rawlen + 5 * nblk + 4, total = 8 + 25 + 12 + zlen + 12;
    uint8_t *o = malloc(total); if (!o) return NULL;
    uint8_t *p = o; memcpy(p, "\x89PNG\r\n\x1a\n", 8); p += 8;
    put32(p, 13); memcpy(p + 4, "IHDR", 4); put32(p + 8, w); put32(p + 12, h); p[16] = 8; p[17] = 2; p[18] = p[19] = p[20] = 0;
    put32(p + 21, crc32u(0, p + 4, 17)); p += 25;
    put32(p, zlen); memcpy(p + 4, "IDAT", 4); uint8_t *z = p + 8; *z++ = 0x78; *z++ = 0x01;
    uint32_t a = 1, b = 0, pos = 0, rowi = 0, left = rawlen;
    // genereer rauwe stroom: per rij filter-byte 0 + pixels
    while (left) {
        uint32_t n = left > 65535 ? 65535 : left; left -= n;
        *z++ = left ? 0 : 1; *z++ = n; *z++ = n >> 8; *z++ = ~n; *z++ = (~n) >> 8;
        for (uint32_t i = 0; i < n; i++, pos++) {
            uint32_t col = pos % (w * 3 + 1); rowi = pos / (w * 3 + 1);
            uint8_t v = col == 0 ? 0 : rgb[rowi * w * 3 + col - 1];
            *z++ = v; a = (a + v) % 65521; b = (b + a) % 65521;
        }
    }
    put32(z, (b << 16) | a); z += 4;
    put32(p + 8 + zlen, crc32u(0, p + 4, 4 + zlen)); p += 12 + zlen;
    put32(p, 0); memcpy(p + 4, "IEND", 4); put32(p + 8, crc32u(0, p + 4, 4)); p += 12;
    *outlen = p - o; return o;
}

static int cmd_ls(sess_t *s, shell_t *sh, const char *arg) {
    char lp[512], rp[600]; fs_abs(sh->cwd, arg && *arg ? arg : ".", lp, sizeof lp); fs_real(lp, rp, sizeof rp);
    DIR *d = opendir(rp);
    if (!d) { out(s, "ls: %s: %s\n", lp, strerror(errno)); return 1; }
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char fp[900]; struct stat st;
        snprintf(fp, sizeof fp, "%s/%s", rp, e->d_name);
        if (stat(fp, &st)) continue;
        if (S_ISDIR(st.st_mode)) out(s, "%10s  %s/\n", "<dir>", e->d_name);
        else out(s, "%10lu  %s\n", (unsigned long)st.st_size, e->d_name);
    }
    closedir(d); return 0;
}
static int cmd_cat(sess_t *s, shell_t *sh, const char *arg) {
    char lp[512], rp[600]; fs_abs(sh->cwd, arg, lp, sizeof lp); fs_real(lp, rp, sizeof rp);
    FILE *f = fopen(rp, "rb"); if (!f) { out(s, "cat: %s: %s\n", lp, strerror(errno)); return 1; }
    static uint8_t buf[16384]; size_t n;
    while (!s->closed && (n = sd_fread(buf, sizeof buf, f)) > 0) if (ch_write(s, buf, n)) break;
    fclose(f); return 0;
}
static int cmd_cp(sess_t *s, shell_t *sh, const char *a, const char *b) {
    char l1[512], l2[512], r1[600], r2[600]; fs_abs(sh->cwd, a, l1, sizeof l1); fs_abs(sh->cwd, b, l2, sizeof l2);
    fs_real(l1, r1, sizeof r1); fs_real(l2, r2, sizeof r2);
    struct stat st; if (!stat(r2, &st) && S_ISDIR(st.st_mode)) { const char *bn = strrchr(l1, '/'); snprintf(r2 + strlen(r2), sizeof r2 - strlen(r2), "/%s", bn + 1); }
    FILE *in = fopen(r1, "rb"); if (!in) { out(s, "cp: %s: %s\n", l1, strerror(errno)); return 1; }
    FILE *o = fopen(r2, "wb"); if (!o) { out(s, "cp: %s: %s\n", l2, strerror(errno)); fclose(in); return 1; }
    static uint8_t buf[16384]; size_t n; int rc = 0;
    while ((n = sd_fread(buf, sizeof buf, in)) > 0) if (sd_fwrite(buf, n, o) != n) { out(s, "cp: write error\n"); rc = 1; break; }
    fclose(in); if (fclose(o)) rc = 1; return rc;
}
static int cmd_mv(sess_t *s, shell_t *sh, const char *a, const char *b) {
    char l1[512], l2[512], r1[600], r2[600]; fs_abs(sh->cwd, a, l1, sizeof l1); fs_abs(sh->cwd, b, l2, sizeof l2);
    fs_real(l1, r1, sizeof r1); fs_real(l2, r2, sizeof r2);
    struct stat st; if (!stat(r2, &st) && S_ISDIR(st.st_mode)) { const char *bn = strrchr(l1, '/'); snprintf(r2 + strlen(r2), sizeof r2 - strlen(r2), "/%s", bn + 1); }
    if (rename(r1, r2)) { out(s, "mv: %s\n", strerror(errno)); return 1; }
    return 0;
}
static int cmd_rm(sess_t *s, shell_t *sh, const char *a) {
    char l[512], r[600]; fs_abs(sh->cwd, a, l, sizeof l); fs_real(l, r, sizeof r);
    if (unlink(r) && rmdir(r)) { out(s, "rm: %s: %s\n", l, strerror(errno)); return 1; }
    return 0;
}
static int cmd_mkdir(sess_t *s, shell_t *sh, const char *a) {
    char l[512], r[600]; fs_abs(sh->cwd, a, l, sizeof l); fs_real(l, r, sizeof r);
    if (mkdir(r, 0777)) { out(s, "mkdir: %s: %s\n", l, strerror(errno)); return 1; }
    return 0;
}
static int cmd_screenshot(sess_t *s, shell_t *sh, const char *arg, int to_stdout) {
    uint32_t w, h; uint8_t *rgb = plat_grab(&w, &h);
    if (!rgb) { out(s, "screenshot: failed\n"); return 1; }
    uint32_t n; uint8_t *png = png_encode(rgb, w, h, &n); free(rgb);
    if (!png) { out(s, "screenshot: out of memory\n"); return 1; }
    int rc = 0;
    if (to_stdout) ch_write(s, png, n);
    else {
        char l[512], r[600]; fs_abs(sh->cwd, arg && *arg ? arg : "/screenshot.png", l, sizeof l); fs_real(l, r, sizeof r);
        FILE *f = fopen(r, "wb");
        if (!f || fwrite(png, 1, n, f) != n) { out(s, "screenshot: %s: %s\n", l, strerror(errno)); rc = 1; }
        else out(s, "saved: %s (%ux%u)\n", l, (unsigned)w, (unsigned)h);
        if (f) fclose(f);
    }
    free(png); return rc;
}
static int cmd_runfile(sess_t *s, shell_t *sh, const char *a) {
    char l[512], r[600]; fs_abs(sh->cwd, a, l, sizeof l); fs_real(l, r, sizeof r);
    FILE *f = fopen(r, "rb"); if (!f) { out(s, "run: %s: %s\n", l, strerror(errno)); return 1; }
    uint8_t *buf = plat_dol_buffer(0); size_t n = fread(buf, 1, MAX_DOL, f); fclose(f);
    if (!plat_dol_valid(buf, n)) { out(s, "run: not a valid DOL (or load address collides with the loader)\n"); return 1; }
    out(s, "starting DOL...\n"); ch_exit(s, 0); plat_dol_launch(buf, n); return 0;
}

static const char *HELP =
    "commands: help pwd cd ls cat cp mv rm mkdir info screenshot [path] run <path> mc date reset exit\n"
    "exec forms: ssh gc screenshot > x.png | ssh gc run < app.dol | ssh gc put /path < file | scp/sftp work too\n"
    "memory cards: mc ls | mc get A <file> > x.gci | mc put A < x.gci | mc rm A <file> (mc: all options)\n"
    "clock: date | date YYYY-MM-DD HH:MM:SS (local time)\n";

static int cmd_date(sess_t *s, int argc, char **argv) {
    if (argc != 1 && argc != 3) { out(s, "usage: date [YYYY-MM-DD HH:MM:SS]\n"); return 2; }
    if (argc == 3) {
        struct tm m = {0}, *b; int y, mo, d, h, mi, se; char x;
        if (sscanf(argv[1], "%d-%d-%d%c", &y, &mo, &d, &x) != 3 || sscanf(argv[2], "%d:%d:%d%c", &h, &mi, &se, &x) != 3) { out(s, "usage: date [YYYY-MM-DD HH:MM:SS]\n"); return 2; }
        m.tm_year = y - 1900; m.tm_mon = mo - 1; m.tm_mday = d; m.tm_hour = h; m.tm_min = mi; m.tm_sec = se;
        time_t t = mktime(&m); b = localtime(&t);   // mktime schuift 30 februari door: dan klopt de datum niet meer
        if (y < 2000 || y > 2099 || !b || b->tm_mon != mo - 1 || b->tm_mday != d || b->tm_hour != h || b->tm_min != mi || b->tm_sec != se) { out(s, "date: not a valid date and time\n"); return 1; }
        if (!plat_clock_set(t)) { out(s, "date: could not set the clock\n"); return 1; }
    }
    char w[32]; uint32_t rtc, bias; time_t t = time(NULL); struct tm *m = localtime(&t);
    if (!m || !strftime(w, sizeof w, "%Y-%m-%d %H:%M:%S", m)) strcpy(w, "?");
    if (!plat_clock_get(&rtc, &bias)) { out(s, "%s (clock chip does not answer)\n", w); return 1; }
    out(s, "%s (clock chip %u, offset %u)\n", w, (unsigned)rtc, (unsigned)bias); return 0;
}

// Returns exit code; stream-commando's zetten sh->mode en geven -1 terug (kanaal blijft open)
static int run_cmd(sess_t *s, shell_t *sh, int argc, char **argv, int is_exec) {
    const char *c = argv[0];
    if (!strcmp(c, "help")) { out(s, "%s", HELP); return 0; }
    if (!strcmp(c, "pwd")) { out(s, "%s\n", sh->cwd); return 0; }
    if (!strcmp(c, "info")) { out(s, "%s\n", plat_info()); return 0; }
    if (!strcmp(c, "speed")) {   // N MB uit het RAM naar de client (via de versleutelde SSH-verbinding): meet adapter + encryptie
        unsigned mb = argc > 1 ? (unsigned)atoi(argv[1]) : 4; if (mb < 1) mb = 1; if (mb > 64) mb = 64;
        static uint8_t blk[16384]; for (unsigned i = 0; i < sizeof blk; i++) blk[i] = (uint8_t)(i * 31);
        uint32_t t0 = plat_ms(); unsigned long done = 0, total = (unsigned long)mb * 1024 * 1024;
        while (done < total && !s->closed) { if (ch_write(s, blk, sizeof blk)) break; done += sizeof blk; }
        uint32_t ms = plat_ms() - t0; plat_log("ssh speed: %lu KB in %u ms = %u KB/s\n", done / 1024, (unsigned)ms, ms ? (unsigned)(done * 1000 / 1024 / ms) : 0); return 0;
    }
    if (!strcmp(c, "date")) return cmd_date(s, argc, argv);
    if (!strcmp(c, "mc")) {
        int rc = mc_cmd(s, argc, argv, is_exec, &sh->mc);
        if (rc == MC_STREAM) { sh->mode = 3; sh->buf = plat_dol_buffer(0); sh->blen = 0; }
        return rc;
    }
    if (!strcmp(c, "reset")) { out(s, "reset (back to the loader on the SD, else hot reset)...\n"); ch_exit(s, 0); plat_reset(); return 0; }
    if (!strcmp(c, "screenshot")) return cmd_screenshot(s, sh, argc > 1 ? argv[1] : NULL, is_exec && !s->pty && argc == 1);
    if (!strcmp(c, "run") && (argc == 1 || (argc == 2 && argv[1][0] >= '0' && argv[1][0] <= '9')) && is_exec) {   // stdin = DOL; optioneel een loader-masker (zie loader.c)
        if (argc == 2) ld_variant = (uint32_t)atoi(argv[1]);
        sh->mode = 2; sh->buf = plat_dol_buffer(0); sh->blen = 0; return -1;
    }
    if (!fs_ok && (!strcmp(c, "ls") || !strcmp(c, "cd") || !strcmp(c, "cat") || !strcmp(c, "cp") || !strcmp(c, "mv") ||
                   !strcmp(c, "rm") || !strcmp(c, "mkdir") || !strcmp(c, "put") || !strcmp(c, "run"))) {
        out(s, "%s: no SD available on this console\n", c); return 1;
    }
    if (!strcmp(c, "ls")) return cmd_ls(s, sh, argc > 1 ? argv[1] : NULL);
    if (!strcmp(c, "cd")) {
        char l[512], r[600]; struct stat st; fs_abs(sh->cwd, argc > 1 ? argv[1] : "/", l, sizeof l); fs_real(l, r, sizeof r);
        if (stat(r, &st) || !S_ISDIR(st.st_mode)) { out(s, "cd: %s: not a directory\n", l); return 1; }
        snprintf(sh->cwd, sizeof sh->cwd, "%s", l); return 0;
    }
    if (!strcmp(c, "cat") && argc > 1) return cmd_cat(s, sh, argv[1]);
    if (!strcmp(c, "cp") && argc > 2) return cmd_cp(s, sh, argv[1], argv[2]);
    if (!strcmp(c, "mv") && argc > 2) return cmd_mv(s, sh, argv[1], argv[2]);
    if (!strcmp(c, "rm") && argc > 1) return cmd_rm(s, sh, argv[1]);
    if (!strcmp(c, "mkdir") && argc > 1) return cmd_mkdir(s, sh, argv[1]);
    if (!strcmp(c, "run") && argc > 1) return cmd_runfile(s, sh, argv[1]);
    if (!strcmp(c, "put") && argc > 1 && is_exec) {
        char l[512], r[600]; fs_abs(sh->cwd, argv[1], l, sizeof l); fs_real(l, r, sizeof r);
        sh->f = fopen(r, "wb"); if (!sh->f) { out(s, "put: %s: %s\n", l, strerror(errno)); return 1; }
        sh->mode = 1; return -1;
    }
    out(s, "unknown command or missing arguments: %s (try: help)\n", c);
    return 127;
}

static int tokenize(char *line, char **argv, int max) {
    int n = 0; char *p = line;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') { argv[n++] = ++p; while (*p && *p != '"') p++; }
        else { argv[n++] = p; while (*p && *p != ' ' && *p != '\t') p++; }
        if (*p) *p++ = 0;
    }
    return n;
}

static void stream_data(sess_t *s, const uint8_t *d, uint32_t n) {
    shell_t *sh = s->hdata;
    if (sh->mode == 1) { if (!sh->fail && (sd_fwrite(d, n, sh->f) != n || ferror(sh->f))) sh->fail = 1; }
    else if (sh->mode == 2 || sh->mode == 3) {
        if (sh->blen + n > MAX_DOL) sh->fail = 1;
        if (!sh->fail) { memcpy(sh->buf + sh->blen, d, n); sh->blen += n; }
    }
}
static void stream_eof(sess_t *s) {
    shell_t *sh = s->hdata;
    if (sh->mode == 1) {
        if (sh->f) {
            if (fflush(sh->f) || fclose(sh->f)) sh->fail = 1;
            sh->f = NULL;
        }
        if (sh->fail) out(s, "put: write error\n");
        ch_exit(s, sh->fail);
    } else if (sh->mode == 2) {
        if (sh->fail || !plat_dol_valid(sh->buf, sh->blen)) { out(s, "run: not a valid DOL (too large or collides with the loader)\n"); ch_exit(s, 1); return; }
        out(s, "DOL started (%u bytes)\n", (unsigned)sh->blen);
        ch_exit(s, 0);
        plat_dol_launch(sh->buf, sh->blen);
    } else if (sh->mode == 3) {
        char msg[256]; int rc = 1;
        if (sh->fail) snprintf(msg, sizeof msg, "mc: file is larger than 6 MB\n"); else rc = mc_put_finish(&sh->mc, sh->buf, sh->blen, msg, sizeof msg);
        out(s, "%s", msg); ch_exit(s, rc);
    }
}

static void shell_free(sess_t *s) {   // verbinding weg tijdens put: open bestand sluiten (sh->buf is de statische DOL-buffer, niet vrijgeven)
    shell_t *sh = s->hdata; if (sh && sh->f) { fclose(sh->f); sh->f = NULL; }
}

void exec_start(sess_t *s, const char *cmd) {
    shell_t *sh = calloc(1, sizeof *sh); strcpy(sh->cwd, "/"); s->hdata = sh; s->on_free = shell_free;
    char line[512]; snprintf(line, sizeof line, "%s", cmd);
    char *argv[16]; int argc = tokenize(line, argv, 16);
    if (!argc) { ch_exit(s, 0); return; }
    int rc = run_cmd(s, sh, argc, argv, 1);
    if (rc == -1) { s->on_data = stream_data; s->on_eof = stream_eof; return; }
    ch_exit(s, rc);
}

// ---- interactieve shell ----
static void prompt(sess_t *s, shell_t *sh) { out(s, "gc:%s> ", sh->cwd); }

static void shell_data(sess_t *s, const uint8_t *d, uint32_t n) {
    shell_t *sh = s->hdata;
    for (uint32_t i = 0; i < n && !s->closed; i++) {
        uint8_t c = d[i];
        if (sh->esc == 1) { sh->esc = (c == '[' || c == 'O') ? 2 : 0; continue; }   // ESC-sequentie wegfilteren
        if (sh->esc == 2) { if (c >= 0x40 && c <= 0x7e) sh->esc = 0; continue; }
        if (c == 0x1b) { sh->esc = 1; continue; }
        if (c == '\r' || c == '\n') {
            out(s, "\n"); sh->line[sh->len] = 0;
            char *argv[16]; int argc = tokenize(sh->line, argv, 16);
            sh->len = 0;
            if (argc) {
                if (!strcmp(argv[0], "exit") || !strcmp(argv[0], "quit") || !strcmp(argv[0], "logout")) { ch_exit(s, 0); return; }
                run_cmd(s, sh, argc, argv, 0);
                if (s->closed || s->chan_open == 2) return;
            }
            prompt(s, sh);
        } else if (c == 0x7f || c == 0x08) {
            if (sh->len) { sh->len--; ch_write(s, "\b \b", 3); }
        } else if (c == 0x03) { sh->len = 0; out(s, "^C\n"); prompt(s, sh); }
        else if (c == 0x04) { if (!sh->len) { out(s, "logout\n"); ch_exit(s, 0); return; } }
        else if (c >= 0x20 && c < 0x7f && sh->len < (int)sizeof sh->line - 1) { sh->line[sh->len++] = c; ch_write(s, &c, 1); }
    }
}
void shell_start(sess_t *s) {
    shell_t *sh = calloc(1, sizeof *sh); strcpy(sh->cwd, "/"); s->hdata = sh; s->on_data = shell_data; s->on_free = shell_free;
    out(s, "gcsh - GameCube dev shell. Type 'help' for commands.\n%s\n", plat_info());
    prompt(s, sh);
}
