// SFTP v3 (subsysteem) voor sftp/scp/sshfs. Eén sessie, handles in een kleine tabel.
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "plat.h"
#include "shell.h"

enum { FXP_INIT = 1, FXP_VERSION, FXP_OPEN, FXP_CLOSE, FXP_READ, FXP_WRITE, FXP_LSTAT, FXP_FSTAT, FXP_SETSTAT, FXP_FSETSTAT,
       FXP_OPENDIR, FXP_READDIR, FXP_REMOVE, FXP_MKDIR, FXP_RMDIR, FXP_REALPATH, FXP_STAT, FXP_RENAME, FXP_READLINK, FXP_SYMLINK,
       FXP_STATUS = 101, FXP_HANDLE, FXP_DATA, FXP_NAME, FXP_ATTRS };
enum { OK = 0, EOF_ = 1, NOFILE = 2, PERM = 3, FAIL = 4, UNSUP = 8 };

#define NH 16
typedef struct { FILE *f; DIR *d; char path[512]; int used, eof; } handle_t;
typedef struct { uint8_t *buf; uint32_t len, cap; handle_t h[NH]; } sftp_t;

typedef struct { uint8_t *p; uint32_t len, cap; } w_t;
static void wr(w_t *w, const void *d, uint32_t n) {
    if (w->len + n > w->cap) { w->cap = (w->len + n) * 2 + 64; w->p = realloc(w->p, w->cap); }
    memcpy(w->p + w->len, d, n); w->len += n;
}
static void w8(w_t *w, uint8_t v) { wr(w, &v, 1); }
static void w32(w_t *w, uint32_t v) { uint8_t b[4] = {v >> 24, v >> 16, v >> 8, v}; wr(w, b, 4); }
static void w64(w_t *w, uint64_t v) { w32(w, v >> 32); w32(w, (uint32_t)v); }
static void wstr(w_t *w, const void *d, uint32_t n) { w32(w, n); wr(w, d, n); }

typedef struct { const uint8_t *p; uint32_t len, pos; int bad; } r_t;
static uint32_t r32(r_t *r) { if (r->pos + 4 > r->len) { r->bad = 1; return 0; } uint32_t v = (uint32_t)r->p[r->pos] << 24 | r->p[r->pos+1] << 16 | r->p[r->pos+2] << 8 | r->p[r->pos+3]; r->pos += 4; return v; }
static uint64_t r64(r_t *r) { uint64_t h = r32(r); return h << 32 | r32(r); }
static const uint8_t *rstr(r_t *r, uint32_t *n) { *n = r32(r); if (r->bad || r->pos + *n > r->len) { r->bad = 1; *n = 0; return (const uint8_t *)""; } const uint8_t *p = r->p + r->pos; r->pos += *n; return p; }
static void skip_attrs(r_t *r) {
    uint32_t fl = r32(r);
    if (fl & 1) r64(r);
    if (fl & 2) { r32(r); r32(r); }
    if (fl & 4) r32(r);
    if (fl & 8) { r32(r); r32(r); }
    if (fl & 0x80000000u) { uint32_t n = r32(r); for (uint32_t i = 0; i < n && !r->bad; i++) { uint32_t k; rstr(r, &k); rstr(r, &k); } }
}

static void send_pkt(sess_t *s, w_t *w) {   // w bevat type + payload; lengte ervoor
    uint8_t h[4] = {w->len >> 24, w->len >> 16, w->len >> 8, w->len};
    ch_write(s, h, 4); ch_write(s, w->p, w->len); free(w->p); w->p = NULL;
}
static int code_of(int e) { return e == ENOENT ? NOFILE : (e == EACCES || e == EROFS) ? PERM : FAIL; }
static void status(sess_t *s, uint32_t id, int code, const char *msg) {
    w_t w = {0}; w8(&w, FXP_STATUS); w32(&w, id); w32(&w, code); wstr(&w, msg, strlen(msg)); wstr(&w, "en", 2); send_pkt(s, &w);
}
static void put_attrs(w_t *w, const struct stat *st) {
    w32(w, 1 | 4 | 8);
    w64(w, st->st_size);
    w32(w, (S_ISDIR(st->st_mode) ? 040755 : 0100644));
    w32(w, (uint32_t)st->st_atime); w32(w, (uint32_t)st->st_mtime);
}
static int alloc_h(sftp_t *t) { for (int i = 0; i < NH; i++) if (!t->h[i].used) { memset(&t->h[i], 0, sizeof t->h[i]); t->h[i].used = 1; return i; } return -1; }
static handle_t *get_h(sftp_t *t, r_t *r) {
    uint32_t n; const uint8_t *p = rstr(r, &n);
    if (n != 4) return NULL;
    uint32_t i = (uint32_t)p[3]; return i < NH && t->h[i].used ? &t->h[i] : NULL;
}
static void send_handle(sess_t *s, uint32_t id, int i) {
    w_t w = {0}; uint8_t h[4] = {0, 0, 0, i}; w8(&w, FXP_HANDLE); w32(&w, id); wstr(&w, h, 4); send_pkt(s, &w);
}
static void real_of(const uint8_t *p, uint32_t n, char *logical, char *real) {
    char in[512]; snprintf(in, sizeof in, "%.*s", (int)(n < 511 ? n : 511), p);
    fs_abs("/", in, logical, 512); fs_real(logical, real, 600);
}

static void handle_pkt(sess_t *s, sftp_t *t, const uint8_t *pk, uint32_t len) {
    r_t r = {pk, len, 1}; uint8_t type = pk[0]; uint32_t id = 0, n; char lg[512], rl[600];
    if (type == FXP_INIT) { w_t w = {0}; w8(&w, FXP_VERSION); w32(&w, 3); send_pkt(s, &w); return; }
    id = r32(&r);
    if (!fs_ok && type != FXP_REALPATH) { status(s, id, FAIL, "no SD available"); return; }
    switch (type) {
    case FXP_OPEN: {
        const uint8_t *p = rstr(&r, &n); uint32_t fl = r32(&r); skip_attrs(&r);
        if (r.bad) { status(s, id, FAIL, "bad packet"); return; }
        real_of(p, n, lg, rl);
        const char *mode; struct stat st; int ex = !stat(rl, &st);
        if (fl & 2) mode = (fl & 4) ? "ab" : (fl & 0x10) || ((fl & 8) && !ex) ? "wb" : "r+b"; else mode = "rb";
        if ((fl & 0x20) && ex) { status(s, id, FAIL, "already exists"); return; }
        int i = alloc_h(t); if (i < 0) { status(s, id, FAIL, "too many handles"); return; }
        t->h[i].f = fopen(rl, mode);
        if (!t->h[i].f) { int e = errno; t->h[i].used = 0; status(s, id, code_of(e), strerror(e)); return; }
        send_handle(s, id, i); return; }
    case FXP_CLOSE: {
        handle_t *h = get_h(t, &r); if (!h) { status(s, id, FAIL, "invalid handle"); return; }
        int rc = 0; if (h->f) rc = fclose(h->f); if (h->d) closedir(h->d); h->used = 0;
        status(s, id, rc ? FAIL : OK, rc ? "close failed" : "OK"); return; }
    case FXP_READ: {
        handle_t *h = get_h(t, &r); uint64_t off = r64(&r); uint32_t want = r32(&r);
        if (!h || !h->f) { status(s, id, FAIL, "invalid handle"); return; }
        if (want > 32768) want = 32768;
        w_t w = {0}; w8(&w, FXP_DATA); w32(&w, id); w32(&w, 0);
        uint8_t *b = malloc(want ? want : 1); fseek(h->f, (long)off, SEEK_SET);
        size_t got = fread(b, 1, want, h->f);
        if (got == 0) { free(b); free(w.p); status(s, id, ferror(h->f) ? FAIL : EOF_, ferror(h->f) ? "read error" : "EOF"); return; }
        w.len = 0; w8(&w, FXP_DATA); w32(&w, id); wstr(&w, b, got); free(b); send_pkt(s, &w); return; }
    case FXP_WRITE: {
        handle_t *h = get_h(t, &r); uint64_t off = r64(&r); const uint8_t *d = rstr(&r, &n);
        if (!h || !h->f || r.bad) { status(s, id, FAIL, "invalid handle"); return; }
        // niet via stdio: in "r+b" raakte bij overschrijven van een kleiner bestand een blok rond het oude einde verminkt
        int fd = fileno(h->f);
        if (lseek(fd, (off_t)off, SEEK_SET) < 0 || write(fd, d, n) != (ssize_t)n) { status(s, id, FAIL, "write error"); return; }
        status(s, id, OK, "OK"); return; }
    case FXP_LSTAT: case FXP_STAT: {
        const uint8_t *p = rstr(&r, &n); real_of(p, n, lg, rl); struct stat st;
        if (!strcmp(lg, "/")) { memset(&st, 0, sizeof st); st.st_mode = S_IFDIR; }
        else if (stat(rl, &st)) { int e = errno; status(s, id, code_of(e), strerror(e)); return; }
        w_t w = {0}; w8(&w, FXP_ATTRS); w32(&w, id); put_attrs(&w, &st); send_pkt(s, &w); return; }
    case FXP_FSTAT: {
        handle_t *h = get_h(t, &r); struct stat st;
        if (!h || !h->f || fstat(fileno(h->f), &st)) { status(s, id, FAIL, "fstat failed"); return; }
        w_t w = {0}; w8(&w, FXP_ATTRS); w32(&w, id); put_attrs(&w, &st); send_pkt(s, &w); return; }
    case FXP_SETSTAT: case FXP_FSETSTAT: {   // rechten/tijden hebben geen betekenis op FAT, de grootte wel: scp kort zo een overschreven bestand in
        handle_t *h = NULL; FILE *f = NULL;
        if (type == FXP_FSETSTAT) { h = get_h(t, &r); if (!h || !h->f) { status(s, id, FAIL, "invalid handle"); return; } f = h->f; }
        else { const uint8_t *p = rstr(&r, &n); if (r.bad) { status(s, id, FAIL, "bad packet"); return; } real_of(p, n, lg, rl); }
        uint32_t fl = r32(&r);
        if (r.bad || !(fl & 1)) { status(s, id, OK, "OK"); return; }   // 1 = SSH_FILEXFER_ATTR_SIZE
        uint64_t size = r64(&r); if (r.bad) { status(s, id, FAIL, "bad packet"); return; }
        if (!h && !(f = fopen(rl, "r+b"))) { int e = errno; status(s, id, code_of(e), strerror(e)); return; }
        int rc = fflush(f) || ftruncate(fileno(f), (off_t)size);
        if (!h) rc |= fclose(f);
        status(s, id, rc ? FAIL : OK, rc ? "truncate failed" : "OK"); return; }
    case FXP_OPENDIR: {
        const uint8_t *p = rstr(&r, &n); if (r.bad) { status(s, id, FAIL, "bad packet"); return; } real_of(p, n, lg, rl);
        int i = alloc_h(t); if (i < 0) { status(s, id, FAIL, "too many handles"); return; }
        t->h[i].d = opendir(rl); strncpy(t->h[i].path, rl, sizeof t->h[i].path - 1);
        if (!t->h[i].d) { int e = errno; t->h[i].used = 0; status(s, id, code_of(e), strerror(e)); return; }
        send_handle(s, id, i); return; }
    case FXP_READDIR: {
        handle_t *h = get_h(t, &r); if (!h || !h->d) { status(s, id, FAIL, "invalid handle"); return; }
        w_t w = {0}; w8(&w, FXP_NAME); w32(&w, id); w32(&w, 0); uint32_t cnt = 0; struct dirent *e;
        while (cnt < 32 && (e = readdir(h->d))) {
            char fp[1100]; struct stat st; snprintf(fp, sizeof fp, "%s/%s", h->path, e->d_name);
            if (stat(fp, &st)) continue;
            char ln[300]; snprintf(ln, sizeof ln, "%crw-r--r-- 1 gc gc %10lu Jan  1  2000 %s", S_ISDIR(st.st_mode) ? 'd' : '-', (unsigned long)st.st_size, e->d_name);
            wstr(&w, e->d_name, strlen(e->d_name)); wstr(&w, ln, strlen(ln)); put_attrs(&w, &st); cnt++;
        }
        if (!cnt) { free(w.p); status(s, id, EOF_, "EOF"); return; }
        w.p[5] = cnt >> 24; w.p[6] = cnt >> 16; w.p[7] = cnt >> 8; w.p[8] = cnt;
        send_pkt(s, &w); return; }
    case FXP_REMOVE: { const uint8_t *p = rstr(&r, &n); if (r.bad) { status(s, id, FAIL, "bad packet"); return; } real_of(p, n, lg, rl);
        if (unlink(rl)) { int e = errno; status(s, id, code_of(e), strerror(e)); } else status(s, id, OK, "OK"); return; }
    case FXP_MKDIR: { const uint8_t *p = rstr(&r, &n); if (r.bad) { status(s, id, FAIL, "bad packet"); return; } real_of(p, n, lg, rl);
        if (mkdir(rl, 0777)) { int e = errno; status(s, id, code_of(e), strerror(e)); } else status(s, id, OK, "OK"); return; }
    case FXP_RMDIR: { const uint8_t *p = rstr(&r, &n); if (r.bad) { status(s, id, FAIL, "bad packet"); return; } real_of(p, n, lg, rl);
        if (rmdir(rl)) { int e = errno; status(s, id, code_of(e), strerror(e)); } else status(s, id, OK, "OK"); return; }
    case FXP_REALPATH: {
        const uint8_t *p = rstr(&r, &n); real_of(p, n, lg, rl);
        w_t w = {0}; w8(&w, FXP_NAME); w32(&w, id); w32(&w, 1); wstr(&w, lg, strlen(lg)); wstr(&w, lg, strlen(lg)); w32(&w, 0); send_pkt(s, &w); return; }
    case FXP_RENAME: {
        const uint8_t *p = rstr(&r, &n); char lg2[512], rl2[600]; real_of(p, n, lg, rl);
        const uint8_t *q = rstr(&r, &n); if (r.bad) { status(s, id, FAIL, "bad packet"); return; } real_of(q, n, lg2, rl2);
        { struct stat st0; if (stat(rl, &st0)) { int e = errno; status(s, id, code_of(e), strerror(e)); return; } }   // bron moet bestaan: anders wissen we het doel voor niets
        remove(rl2);   // sftp-rename overschrijft niet, maar scp -O/posix-rename verwacht dat wel; FAT-rename faalt anders
        if (rename(rl, rl2)) { int e = errno; status(s, id, code_of(e), strerror(e)); } else status(s, id, OK, "OK"); return; }
    default: status(s, id, UNSUP, "not supported"); return;
    }
}

static void sftp_data(sess_t *s, const uint8_t *d, uint32_t n) {
    sftp_t *t = s->hdata;
    if (t->len + n > t->cap) { t->cap = (t->len + n) * 2; t->buf = realloc(t->buf, t->cap); }
    memcpy(t->buf + t->len, d, n); t->len += n;
    while (t->len >= 4 && !s->closed) {
        uint32_t pl = (uint32_t)t->buf[0] << 24 | t->buf[1] << 16 | t->buf[2] << 8 | t->buf[3];
        if (pl > 256 * 1024) { ch_exit(s, 1); return; }
        if (t->len < 4 + pl) break;
        if (pl) handle_pkt(s, t, t->buf + 4, pl);
        // let op: handle_pkt kan via ch_write nieuwe data in t->buf laten komen? Nee: nested data gaat via de wachtrij.
        memmove(t->buf, t->buf + 4 + pl, t->len - 4 - pl); t->len -= 4 + pl;
    }
}
static void sftp_free(sess_t *s) {   // idempotent: sluit alle handles en geef de pakketbuffer vrij
    sftp_t *t = s->hdata; if (!t) return;
    for (int i = 0; i < NH; i++) { if (t->h[i].used) { if (t->h[i].f) fclose(t->h[i].f); if (t->h[i].d) closedir(t->h[i].d); } t->h[i].f = NULL; t->h[i].d = NULL; t->h[i].used = 0; }   // alleen handles in gebruik (FXP_CLOSE liet pointers staan)
    free(t->buf); t->buf = NULL; t->len = t->cap = 0;
}
static void sftp_eof(sess_t *s) {
    sftp_t *t = s->hdata;
    sftp_free(s);
    ch_exit(s, 0);
}
void sftp_start(sess_t *s) {
    s->hdata = calloc(1, sizeof(sftp_t)); s->on_data = sftp_data; s->on_eof = sftp_eof; s->on_free = sftp_free;
}
