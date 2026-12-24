// SSH-2 transport + auth + één sessie-kanaal. Zie ssh.h.
#include <stdlib.h>
#include <string.h>
#include "mc/monocypher.h"
#include "mc/monocypher-ed25519.h"
#include "plat.h"
#include "sha256.h"
#include "ssh.h"
#include <stdio.h>
#include <sys/stat.h>
#include "shell.h"

#define BANNER "SSH-2.0-gcsh_0.15"
#define MAXPKT (256 * 1024)
#define OUR_WIN (32 * 1024)
#define OUR_MAXPKT 4096

typedef struct {
    int enc_in, enc_out;
    uint8_t k_in_main[32], k_in_hdr[32], k_out_main[32], k_out_hdr[32];
    uint32_t seq_in, seq_out;
    uint8_t session_id[32];
    int have_sid;
    uint8_t host_sk[64], host_pk[32];
    // wachtrij voor kanaaldata die binnenkwam terwijl we op venster wachtten
    uint8_t *pend; uint32_t pend_len, pend_cap; int pend_eof;
    int authed;
} tp_t;


// ---- host-key en geautoriseerde sleutels (op de SD, niets in de DOL) ----
static uint8_t HOST_SEED[32]; static int host_ready;
#define MAX_KEYS 16
static uint8_t keys[MAX_KEYS][32]; static int nkeys;
static uint32_t pair_deadline;   // 0 = niet aan het koppelen

static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static int b64_dec(const char *in, uint8_t *out, int max) {
    int n = 0, acc = 0, bits = 0;
    for (; *in && *in != '=' && *in != ' ' && *in != '\n'; in++) {
        const char *p = strchr(B64, *in); if (!p) return -1;
        acc = acc << 6 | (int)(p - B64); bits += 6;
        if (bits >= 8) { bits -= 8; if (n >= max) return -1; out[n++] = acc >> bits; acc &= (1 << bits) - 1; }
    }
    return n;
}
static void b64_enc(const uint8_t *in, int n, char *out, int pad) {
    int i = 0, o = 0;
    for (; i + 2 < n; i += 3) { uint32_t v = in[i] << 16 | in[i+1] << 8 | in[i+2]; out[o++] = B64[v >> 18]; out[o++] = B64[(v >> 12) & 63]; out[o++] = B64[(v >> 6) & 63]; out[o++] = B64[v & 63]; }
    if (n - i == 1) { uint32_t v = in[i] << 16; out[o++] = B64[v >> 18]; out[o++] = B64[(v >> 12) & 63]; if (pad) { out[o++] = '='; out[o++] = '='; } }
    else if (n - i == 2) { uint32_t v = in[i] << 16 | in[i+1] << 8; out[o++] = B64[v >> 18]; out[o++] = B64[(v >> 12) & 63]; out[o++] = B64[(v >> 6) & 63]; if (pad) out[o++] = '='; }
    out[o] = 0;
}
static void sd_path(const char *name, char *out, size_t sz) { snprintf(out, sz, "%s/gcsh/%s", fs_root, name); }
static void sd_mkdir(void) { char p[128]; snprintf(p, sizeof p, "%s/gcsh", fs_root); mkdir(p, 0777); }

static void host_init(void) {
    if (host_ready) return;
    char p[160]; sd_path("hostkey", p, sizeof p);
    FILE *f = fs_ok ? fopen(p, "rb") : NULL;
    if (f) { if (fread(HOST_SEED, 1, 32, f) != 32) memset(HOST_SEED, 0, 32); fclose(f); }
    if (!f || !memcmp(HOST_SEED, (uint8_t[32]){0}, 32)) {
        plat_entropy(HOST_SEED);
        if (fs_ok) { sd_mkdir(); f = fopen(p, "wb"); if (f) { fwrite(HOST_SEED, 1, 32, f); fclose(f); plat_log("host key created on SD\n"); } }
        else plat_log("no SD: host key for this session only\n");
    }
    host_ready = 1;
}
static void auth_load(void) {
    if (!fs_ok) return;
    char p[160], line[400]; sd_path("authorized_keys", p, sizeof p);
    FILE *f = fopen(p, "r"); nkeys = 0; if (!f) return;
    while (fgets(line, sizeof line, f) && nkeys < MAX_KEYS) {
        if (strncmp(line, "ssh-ed25519 ", 12)) continue;
        uint8_t blob[80]; int n = b64_dec(line + 12, blob, sizeof blob);
        if (n >= 32) memcpy(keys[nkeys++], blob + n - 32, 32);
    }
    fclose(f);
}
static void fingerprint(const uint8_t *pk, char *out) {
    uint8_t blob[51]; memcpy(blob, "\0\0\0\x0bssh-ed25519\0\0\0\x20", 19); memcpy(blob + 19, pk, 32);
    uint8_t h[32]; sha256_t c; sha256_init(&c); sha256_update(&c, blob, 51); sha256_final(&c, h);
    strcpy(out, "SHA256:"); b64_enc(h, 32, out + 7, 0);
}
static void auth_add(const uint8_t *pk) {
    char fp[64]; fingerprint(pk, fp);
    if (nkeys < MAX_KEYS) memcpy(keys[nkeys++], pk, 32);
    if (fs_ok) {
        uint8_t blob[51]; memcpy(blob, "\0\0\0\x0bssh-ed25519\0\0\0\x20", 19); memcpy(blob + 19, pk, 32);
        char b[80]; b64_enc(blob, 51, b, 1);
        sd_mkdir(); char p[160]; sd_path("authorized_keys", p, sizeof p);
        FILE *f = fopen(p, "a"); if (f) { fprintf(f, "ssh-ed25519 %s gcsh-paired\n", b); fclose(f); }
    }
    plat_log("paired: %s%s\n", fp, fs_ok ? "" : " (RAM only)");
}
void ssh_pair_start(uint32_t seconds) { pair_deadline = plat_ms() + seconds * 1000; if (!pair_deadline) pair_deadline = 1; }
int ssh_pairing_remaining(void) { if (!ssh_pairing_active()) return 0; return (int)(((int32_t)(pair_deadline - plat_ms()) + 999) / 1000); }
int ssh_pairing_active(void) { return pair_deadline && (int32_t)(pair_deadline - plat_ms()) > 0; }

// ---- buffer-helpers ----
typedef struct { uint8_t *p; uint32_t len, cap; } wbuf;
static void wb_need(wbuf *b, uint32_t n) {
    if (b->len + n > b->cap) { b->cap = (b->len + n) * 2 + 64; b->p = realloc(b->p, b->cap); }
}
static void w8(wbuf *b, uint8_t v) { wb_need(b, 1); b->p[b->len++] = v; }
static void w32(wbuf *b, uint32_t v) { wb_need(b, 4); for (int i = 0; i < 4; i++) b->p[b->len++] = v >> (24 - 8 * i); }
static void wraw(wbuf *b, const void *d, uint32_t n) { wb_need(b, n); memcpy(b->p + b->len, d, n); b->len += n; }
static void wstr(wbuf *b, const void *d, uint32_t n) { w32(b, n); wraw(b, d, n); }
static void wcs(wbuf *b, const char *s) { wstr(b, s, strlen(s)); }
static void wmpint(wbuf *b, const uint8_t *v, int n) {   // v = big-endian bytes
    while (n > 0 && *v == 0) { v++; n--; }
    if (n > 0 && (v[0] & 0x80)) { w32(b, n + 1); w8(b, 0); } else w32(b, n);
    wraw(b, v, n);
}
typedef struct { const uint8_t *p; uint32_t len, pos; int bad; } rbuf;
static uint8_t r8(rbuf *r) { if (r->pos + 1 > r->len) { r->bad = 1; return 0; } return r->p[r->pos++]; }
static uint32_t r32(rbuf *r) {
    if (r->pos + 4 > r->len) { r->bad = 1; return 0; }
    uint32_t v = (uint32_t)r->p[r->pos] << 24 | r->p[r->pos+1] << 16 | r->p[r->pos+2] << 8 | r->p[r->pos+3];
    r->pos += 4; return v;
}
static const uint8_t *rstr(rbuf *r, uint32_t *n) {
    *n = r32(r);
    if (r->bad || *n > r->len - r->pos) { r->bad = 1; *n = 0; return (const uint8_t *)""; }
    const uint8_t *p = r->p + r->pos; r->pos += *n; return p;
}

static int rd_all(io_t *io, void *buf, uint32_t n) {
    uint8_t *p = buf;
    while (n) { int k = io->rd(io->ctx, p, n > 8192 ? 8192 : n); if (k <= 0) return -1; p += k; n -= k; }
    return 0;
}

// ---- pakketlaag ----
static void be64(uint8_t o[8], uint32_t seq) { memset(o, 0, 4); o[4]=seq>>24; o[5]=seq>>16; o[6]=seq>>8; o[7]=seq; }

// Leest een pakket; geeft payload (malloc) terug. NULL bij fout.
static uint8_t *pkt_read(sess_t *s, uint32_t *plen) {
    tp_t *t = s->priv; io_t *io = s->io; uint8_t hdr[4], nonce[8];
    if (rd_all(io, hdr, 4)) return NULL;
    uint32_t len;
    uint8_t enc_hdr[4]; memcpy(enc_hdr, hdr, 4);
    if (t->enc_in) { be64(nonce, t->seq_in); crypto_chacha20_djb(hdr, hdr, 4, t->k_in_hdr, nonce, 0); }
    len = (uint32_t)hdr[0] << 24 | hdr[1] << 16 | hdr[2] << 8 | hdr[3];
    if (len < 8 || len > MAXPKT) return NULL;
    uint32_t extra = t->enc_in ? 16 : 0;
    uint8_t *body = malloc(len + extra);
    if (!body) return NULL;
    if (rd_all(io, body, len + extra)) { free(body); return NULL; }
    if (t->enc_in) {
        uint8_t polykey[32], mac[16], *m = malloc(4 + len);
        if (!m) { free(body); return NULL; }
        crypto_chacha20_djb(polykey, NULL, 32, t->k_in_main, nonce, 0);
        memcpy(m, enc_hdr, 4); memcpy(m + 4, body, len);
        crypto_poly1305(mac, m, 4 + len, polykey);
        free(m);
        if (crypto_verify16(mac, body + len)) { free(body); return NULL; }
        crypto_chacha20_djb(body, body, len, t->k_in_main, nonce, 1);
    }
    t->seq_in++;
    uint32_t pad = body[0];
    if (pad + 1 >= len) { free(body); return NULL; }   // ook lege payload (pad+1 == len) weigeren
    *plen = len - pad - 1;
    memmove(body, body + 1, *plen);
    return body;
}

static int pkt_write(sess_t *s, const uint8_t *payload, uint32_t n) {
    tp_t *t = s->priv; uint8_t nonce[8];
    uint32_t align = t->enc_out ? 1 + n : 5 + n, pad = 8 - (align % 8);
    if (pad < 4) pad += 8;
    uint32_t len = 1 + n + pad;
    uint32_t total = 4 + len + (t->enc_out ? 16 : 0);
    uint8_t *b = malloc(total);
    if (!b) return -1;
    b[0]=len>>24; b[1]=len>>16; b[2]=len>>8; b[3]=len;
    b[4] = pad; memcpy(b + 5, payload, n);
    memset(b + 5 + n, 0, pad);           // padding mag nul zijn (wordt toch versleuteld)
    if (t->enc_out) {
        uint8_t polykey[32];
        be64(nonce, t->seq_out);
        crypto_chacha20_djb(polykey, NULL, 32, t->k_out_main, nonce, 0);
        crypto_chacha20_djb(b + 4, b + 4, len, t->k_out_main, nonce, 1);
        crypto_chacha20_djb(b, b, 4, t->k_out_hdr, nonce, 0);
        crypto_poly1305(b + 4 + len, b, 4 + len, polykey);
    }
    t->seq_out++;
    int r = s->io->wr(s->io->ctx, b, total);
    free(b);
    return r;
}
static int send_wb(sess_t *s, wbuf *b) { int r = pkt_write(s, b->p, b->len); free(b->p); b->p = NULL; return r; }

// ---- sleutelafleiding ----
static void kdf(uint8_t *out, const uint8_t *kmpint, uint32_t kl, const uint8_t H[32], char letter, const uint8_t sid[32]) {
    sha256_t c; sha256_init(&c);
    sha256_update(&c, kmpint, kl); sha256_update(&c, H, 32); sha256_update(&c, &letter, 1); sha256_update(&c, sid, 32);
    sha256_final(&c, out);
    sha256_init(&c);
    sha256_update(&c, kmpint, kl); sha256_update(&c, H, 32); sha256_update(&c, out, 32);
    sha256_final(&c, out + 32);
}

static void hash_str(sha256_t *c, const void *d, uint32_t n) {
    uint8_t l[4] = {n >> 24, n >> 16, n >> 8, n}; sha256_update(c, l, 4); sha256_update(c, d, n);
}

static int name_in_list(const uint8_t *list, uint32_t n, const char *name) {
    uint32_t nl = strlen(name), i = 0;
    while (i <= n) {
        uint32_t j = i; while (j < n && list[j] != ',') j++;
        if (j - i == nl && !memcmp(list + i, name, nl)) return 1;
        i = j + 1;
    }
    return 0;
}

static int send_simple(sess_t *s, uint8_t type) { wbuf b = {0}; w8(&b, type); return send_wb(s, &b); }

// ---- kanaal-uitvoer ----
static int chan_send(sess_t *s, uint8_t type, const void *d, uint32_t n) {
    wbuf b = {0}; w8(&b, type); w32(&b, s->remote_chan);
    if (type == 94) wstr(&b, d, n);
    return send_wb(s, &b);
}

static void handle_chan_pkt(sess_t *s, rbuf *r, uint8_t type, int nested);

int ch_write(sess_t *s, const void *buf, uint32_t n) {
    const uint8_t *p = buf; tp_t *t = s->priv;
    while (n && !s->closed) {
        while (s->remote_win == 0 && !s->closed) {   // wachten op window-adjust
            uint32_t pl; uint8_t *pk = pkt_read(s, &pl);
            if (!pk) { s->closed = 1; break; }
            rbuf r = {pk, pl, 0};
            handle_chan_pkt(s, &r, pk[0], 1);
            free(pk);
        }
        if (s->closed) break;
        uint32_t k = n < s->remote_win ? n : s->remote_win;
        if (k > s->remote_max) k = s->remote_max;
        if (k > 16384) k = 16384;
        if (chan_send(s, 94, p, k)) { s->closed = 1; break; }
        s->remote_win -= k; p += k; n -= k;
    }
    (void)t;
    return s->closed ? -1 : 0;
}

void ch_exit(sess_t *s, int code) {
    if (s->closed) return;
    wbuf b = {0};
    w8(&b, 98); w32(&b, s->remote_chan); wcs(&b, "exit-status"); w8(&b, 0); w32(&b, code);
    send_wb(s, &b);
    chan_send(s, 96, NULL, 0);
    chan_send(s, 97, NULL, 0);
    s->chan_open = 2;   // wacht nog op close van client
}

// ---- kanaalpakketten ----
static void deliver(sess_t *s, const uint8_t *d, uint32_t n, int nested) {
    tp_t *t = s->priv;
    if (nested) {   // later afleveren vanuit hoofdlus, anders re-entrancy in handler
        if (t->pend_len + n > t->pend_cap) {
            uint32_t ncap = (t->pend_len + n) * 2;
            uint8_t *np = realloc(t->pend, ncap);
            if (!np) { s->closed = 1; return; }
            t->pend = np;
            t->pend_cap = ncap;
        }
        memcpy(t->pend + t->pend_len, d, n); t->pend_len += n;
    } else if (s->on_data) s->on_data(s, d, n);
}

static void handle_chan_pkt(sess_t *s, rbuf *r, uint8_t type, int nested) {
    tp_t *t = s->priv;
    r8(r);                                  // msg type
    if (type == 90) {                       // CHANNEL_OPEN
        uint32_t n; const uint8_t *ty = rstr(r, &n);
        uint32_t sender = r32(r), win = r32(r), maxp = r32(r);
        wbuf b = {0};
        if (n == 7 && !memcmp(ty, "session", 7) && !s->chan_open) {
            s->chan_open = 1; s->remote_chan = sender; s->remote_win = win; s->remote_max = maxp < 32 ? 32 : maxp; s->our_win = OUR_WIN;
            w8(&b, 91); w32(&b, sender); w32(&b, 0); w32(&b, OUR_WIN); w32(&b, OUR_MAXPKT);
        } else {
            w8(&b, 92); w32(&b, sender); w32(&b, 2); wcs(&b, "not allowed"); wcs(&b, "");
        }
        send_wb(s, &b);
        return;
    }
    if (type == 93) { r32(r); s->remote_win += r32(r); return; }   // WINDOW_ADJUST
    if (type == 94) {                                               // DATA
        r32(r); uint32_t n; const uint8_t *d = rstr(r, &n);
        if (r->bad) return;
        if (n > s->our_win) { s->closed = 1; return; }   // client overschrijdt ons venster
        s->our_win -= n;
        if (s->our_win < OUR_WIN / 2) {
            wbuf b = {0}; w8(&b, 93); w32(&b, s->remote_chan); w32(&b, OUR_WIN - s->our_win); send_wb(s, &b);
            s->our_win = OUR_WIN;
        }
        deliver(s, d, n, nested);
        return;
    }
    if (type == 96) { if (nested) t->pend_eof = 1; else if (s->on_eof) s->on_eof(s); return; }
    if (type == 97) {                                               // CLOSE
        if (s->chan_open != 2) chan_send(s, 97, NULL, 0);
        s->closed = 1; return;
    }
    if (type == 98) {                                               // CHANNEL_REQUEST
        r32(r); uint32_t n; const uint8_t *ty = rstr(r, &n); int want = r8(r);
        char name[32] = {0}; memcpy(name, ty, n < 31 ? n : 31);
        int okk = 0;
        if (!strcmp(name, "pty-req")) { s->pty = 1; okk = 1; }
        else if (!strcmp(name, "env") || !strcmp(name, "window-change") || !strcmp(name, "signal") || !strcmp(name, "keepalive@openssh.com")) okk = 1;
        else if (!strcmp(name, "shell")) okk = 1;
        else if (!strcmp(name, "exec") || !strcmp(name, "subsystem")) okk = 1;
        // shell/exec/subsystem alleen op een open kanaal zonder lopende sessie (anders hdata-type-confusion)
        if ((!strcmp(name, "shell") || !strcmp(name, "exec") || !strcmp(name, "subsystem")) && (s->chan_open != 1 || s->hdata)) { okk = 0; name[0] = 0; }
        if (want) { wbuf b = {0}; w8(&b, okk ? 99 : 100); w32(&b, s->remote_chan); send_wb(s, &b); }
        if (!strcmp(name, "shell")) shell_start(s);
        else if (!strcmp(name, "exec")) { uint32_t cn; const uint8_t *c = rstr(r, &cn); char *cmd = malloc(cn + 1); if (!cmd) { ch_exit(s, 1); return; } memcpy(cmd, c, cn); cmd[cn] = 0; exec_start(s, cmd); free(cmd); }
        else if (!strcmp(name, "subsystem")) {
            uint32_t cn; const uint8_t *c = rstr(r, &cn);
            if (cn == 4 && !memcmp(c, "sftp", 4)) sftp_start(s); else ch_exit(s, 1);
        }
        return;
    }
    if (type == 99 || type == 100 || type == 91) return;
}

// ---- hoofdfunctie ----
static int read_banner(io_t *io, char *out, int max) {
    int n = 0;
    for (;;) {
        n = 0;
        for (;;) {
            char c; if (io->rd(io->ctx, &c, 1) <= 0) return -1;
            if (c == '\n') break;
            if (c != '\r' && n < max - 1) out[n++] = c;
        }
        out[n] = 0;
        if (!strncmp(out, "SSH-", 4) || !strncmp(out, "SEND ", 5) || !strncmp(out, "RECV ", 5)) return n;   // regels vóór de banner negeren
        if (n > 250) return -1;
    }
}

static int do_kex(sess_t *s, const char *vc) {
    tp_t *t = s->priv;
    uint8_t cookie[32]; plat_entropy(cookie);
    wbuf ks = {0};
    w8(&ks, 20); wraw(&ks, cookie, 16);
    wcs(&ks, "curve25519-sha256,curve25519-sha256@libssh.org"); wcs(&ks, "ssh-ed25519");
    wcs(&ks, "chacha20-poly1305@openssh.com"); wcs(&ks, "chacha20-poly1305@openssh.com");
    wcs(&ks, "hmac-sha2-256"); wcs(&ks, "hmac-sha2-256");
    wcs(&ks, "none"); wcs(&ks, "none"); wcs(&ks, ""); wcs(&ks, ""); w8(&ks, 0); w32(&ks, 0);
    if (pkt_write(s, ks.p, ks.len)) { free(ks.p); return -1; }

    uint32_t ilen; uint8_t *ic = pkt_read(s, &ilen);
    if (!ic || ic[0] != 20) { free(ic); { free(ks.p); return -1; } }
    { // controleer dat de client onze algoritmes kent
        rbuf r = {ic, ilen, 17}; uint32_t n; int ok = 1;
        const uint8_t *l;
        l = rstr(&r, &n); ok &= name_in_list(l, n, "curve25519-sha256") || name_in_list(l, n, "curve25519-sha256@libssh.org");
        l = rstr(&r, &n); ok &= name_in_list(l, n, "ssh-ed25519");
        l = rstr(&r, &n); ok &= name_in_list(l, n, "chacha20-poly1305@openssh.com");
        if (!ok || r.bad) { free(ic); { free(ks.p); return -1; } }
    }
    uint32_t pl; uint8_t *init = pkt_read(s, &pl);
    if (!init || init[0] != 30) { free(init); free(ic); { free(ks.p); return -1; } }
    rbuf r = {init, pl, 1}; uint32_t qn; const uint8_t *qc = rstr(&r, &qn);
    if (r.bad || qn != 32) { free(init); free(ic); { free(ks.p); return -1; } }

    // ephemeral key: afgeleid van host-seed + entropy + client-gegevens (host-seed is geheim)
    uint8_t ent[32], sec[64], eph_sk[32], eph_pk[32], shared[32];
    plat_entropy(ent);
    { uint8_t inb[32 + 32 + 32 + 32], h[64]; memcpy(inb, HOST_SEED, 32); memcpy(inb + 32, ent, 32); memcpy(inb + 64, qc, 32); memcpy(inb + 96, cookie, 32);
      crypto_sha512(h, inb, sizeof inb); memcpy(eph_sk, h, 32); }
    (void)sec;
    crypto_x25519_public_key(eph_pk, eph_sk);
    crypto_x25519(shared, eph_sk, qc);
    { uint8_t z = 0; for (int i = 0; i < 32; i++) z |= shared[i]; if (!z) { free(init); free(ic); { free(ks.p); return -1; } } }

    wbuf ksb = {0}; wcs(&ksb, "ssh-ed25519"); wstr(&ksb, t->host_pk, 32);   // K_S
    wbuf kmp = {0}; wmpint(&kmp, shared, 32);
    uint8_t H[32];
    { sha256_t c; sha256_init(&c);
      hash_str(&c, vc, strlen(vc)); hash_str(&c, BANNER, strlen(BANNER));
      hash_str(&c, ic, ilen); hash_str(&c, ks.p, ks.len);
      hash_str(&c, ksb.p, ksb.len); hash_str(&c, qc, 32); hash_str(&c, eph_pk, 32);
      sha256_update(&c, kmp.p, kmp.len);        // mpint is al met lengte-prefix gecodeerd
      sha256_final(&c, H); }
    if (!t->have_sid) { memcpy(t->session_id, H, 32); t->have_sid = 1; }
    uint8_t sig[64]; crypto_ed25519_sign(sig, t->host_sk, H, 32);
    wbuf sg = {0}; wcs(&sg, "ssh-ed25519"); wstr(&sg, sig, 64);
    wbuf rep = {0}; w8(&rep, 31); wstr(&rep, ksb.p, ksb.len); wstr(&rep, eph_pk, 32); wstr(&rep, sg.p, sg.len);
    int rc = pkt_write(s, rep.p, rep.len);
    free(rep.p); free(sg.p); free(ksb.p); free(init); free(ic); free(ks.p);
    if (rc) { free(kmp.p); return -1; }
    if (send_simple(s, 21)) { free(kmp.p); return -1; }          // NEWKEYS
    uint8_t kc[64], kd[64];
    kdf(kc, kmp.p, kmp.len, H, 'C', t->session_id);
    kdf(kd, kmp.p, kmp.len, H, 'D', t->session_id);
    free(kmp.p);
    memcpy(t->k_out_main, kd, 32); memcpy(t->k_out_hdr, kd + 32, 32); t->enc_out = 1;
    uint32_t nl; uint8_t *nk = pkt_read(s, &nl);                  // client NEWKEYS (nog onversleuteld)
    if (!nk || nk[0] != 21) { free(nk); return -1; }
    free(nk);
    memcpy(t->k_in_main, kc, 32); memcpy(t->k_in_hdr, kc + 32, 32); t->enc_in = 1;
    return 0;
}

static int auth_ok_key(const uint8_t *pk) {
    for (int i = 0; i < nkeys; i++) if (!crypto_verify32(keys[i], pk)) return 1;
    return ssh_pairing_active();
}

static int do_auth(sess_t *s) {
    tp_t *t = s->priv;
    for (int tries = 0; tries < 20; tries++) {
        uint32_t pl; uint8_t *p = pkt_read(s, &pl);
        if (!p) return -1;
        rbuf r = {p, pl, 1}; uint8_t ty = p[0];
        if (ty == 2 || ty == 4) { free(p); tries--; continue; }
        if (ty == 5) {   // SERVICE_REQUEST
            uint32_t n; rstr(&r, &n);
            wbuf b = {0}; w8(&b, 6); wcs(&b, "ssh-userauth"); send_wb(s, &b); free(p); continue;
        }
        if (ty != 50) { free(p); return -1; }
        uint32_t un, sn, mn; const uint8_t *user = rstr(&r, &un); const uint8_t *svc = rstr(&r, &sn); const uint8_t *meth = rstr(&r, &mn);
        int success = 0, handled = 0;
        if (mn == 9 && !memcmp(meth, "publickey", 9)) {
            int has_sig = r8(&r); uint32_t an, bn; const uint8_t *alg = rstr(&r, &an); const uint8_t *blob = rstr(&r, &bn);
            rbuf br = {blob, bn, 0}; uint32_t tn, kn; const uint8_t *tname = rstr(&br, &tn); const uint8_t *key = rstr(&br, &kn);
            if (!r.bad && !br.bad && an == 11 && !memcmp(alg, "ssh-ed25519", 11) && tn == 11 && !memcmp(tname, "ssh-ed25519", 11) && kn == 32 && auth_ok_key(key)) {
                if (!has_sig) {
                    wbuf b = {0}; w8(&b, 60); wstr(&b, alg, an); wstr(&b, blob, bn); send_wb(s, &b); handled = 1;
                } else {
                    uint32_t sgn; const uint8_t *sgb = rstr(&r, &sgn);
                    rbuf sr = {sgb, sgn, 0}; uint32_t sa, sl; rstr(&sr, &sa); const uint8_t *sig = rstr(&sr, &sl);
                    wbuf m = {0};
                    wstr(&m, t->session_id, 32); w8(&m, 50); wstr(&m, user, un); wstr(&m, svc, sn); wstr(&m, meth, mn);
                    w8(&m, 1); wstr(&m, alg, an); wstr(&m, blob, bn);
                    if (!sr.bad && sl == 64 && !crypto_ed25519_check(sig, key, m.p, m.len)) {
                        success = 1;
                        int known = 0; for (int i = 0; i < nkeys; i++) if (!crypto_verify32(keys[i], key)) known = 1;
                        if (!known && ssh_pairing_active()) { auth_add(key); pair_deadline = 0; }
                    }
                    free(m.p);
                }
            }
        }
        if (success) { plat_set_user((const char *)user, un), plat_log("ssh: logged in as \"%.*s\"\n", (int)un, user); free(p); return send_simple(s, 52); }   // user wijst in p: pas daarna vrijgeven
        free(p);
        if (!handled) { wbuf b = {0}; w8(&b, 51); wcs(&b, "publickey"); w8(&b, 0); send_wb(s, &b); }
    }
    return -1;
}

void ssh_serve(io_t *io) {
    host_init(); auth_load();
    sess_t S; memset(&S, 0, sizeof S); S.io = io;
    tp_t *t = calloc(1, sizeof *t); S.priv = t;
    crypto_ed25519_key_pair(t->host_sk, t->host_pk, (uint8_t *)memcpy((uint8_t[32]){0}, HOST_SEED, 32));
    char vc[260];
    if (io->wr(io->ctx, BANNER "\r\n", strlen(BANNER) + 2)) goto out;
    if (read_banner(io, vc, sizeof vc) < 0) goto out;
    if (!strncmp(vc, "SEND ", 5) || !strncmp(vc, "RECV ", 5)) { plat_speed(io, vc); goto out; }   // geen SSH-client: ruwe snelheidstest
    if (do_kex(&S, vc)) { plat_log("ssh: handshake failed (client wants other algorithms?)\n"); goto out; }
    if (do_auth(&S)) { plat_log("ssh: key refused (A = pair)\n"); goto out; }
    t->authed = 1; io->authed = 1;
    while (!S.closed) {
        uint32_t pl; uint8_t *p;
        if (t->pend_len || t->pend_eof) {          // eerst wat tijdens een wacht binnenkwam
            uint8_t *d = t->pend; uint32_t n = t->pend_len; int eof = t->pend_eof;
            t->pend = NULL; t->pend_len = t->pend_cap = 0; t->pend_eof = 0;
            if (n && S.on_data) S.on_data(&S, d, n);
            free(d);
            if (eof && S.on_eof) S.on_eof(&S);
            continue;
        }
        p = pkt_read(&S, &pl);
        if (!p) break;
        rbuf r = {p, pl, 0}; uint8_t ty = p[0];
        if (ty == 1) { free(p); break; }                                  // DISCONNECT
        else if (ty == 2 || ty == 4) { }                                  // IGNORE / DEBUG
        else if (ty == 80) {                                              // GLOBAL_REQUEST
            r.pos = 1; uint32_t n; rstr(&r, &n); if (r8(&r)) send_simple(&S, 82);
        }
        else if (ty >= 90 && ty <= 100) handle_chan_pkt(&S, &r, ty, 0);
        else if (ty == 5) { uint32_t n; r.pos = 1; rstr(&r, &n); wbuf b = {0}; w8(&b, 6); wstr(&b, "ssh-userauth", 12); send_wb(&S, &b); }
        else if (ty == 50) { send_simple(&S, 52); }                       // herhaalde auth na succes
        else { wbuf b = {0}; w8(&b, 3); w32(&b, t->seq_in - 1); send_wb(&S, &b); }
        free(p);
    }
out:
    if (S.on_free) S.on_free(&S);
    free(S.hdata);
    free(t->pend); free(t);
}
