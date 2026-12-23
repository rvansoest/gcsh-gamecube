// Geheugenkaart-commando's via libogc2 CARD_*. Per commando: mounten, werken, loslaten, dus wisselen van kaart mag altijd.
#include <ogc/card.h>
#include <stdarg.h>
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "mc.h"
#include "plat.h"

#define GCI_HDR 64
#define BLOCK 8192u              // .gci telt altijd in blokken van 8 KB
#define SYS_BLOCKS 5
#define MC_BUF (MAX_DOL & ~(BLOCK - 1))

static uint8_t work[CARD_WORKAREA] __attribute__((aligned(32)));
static card_dir dirs[CARD_MAXFILES];
static s32 ndirs;
static u32 sector; static u16 blocks;

static void say(sess_t *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void say(sess_t *s, const char *fmt, ...) {
    char b[300], c[600]; va_list a; va_start(a, fmt); int n = vsnprintf(b, sizeof b, fmt, a); va_end(a);
    if (n > (int)sizeof b - 1) n = sizeof b - 1;
    int o = 0;
    for (int i = 0; i < n; i++) { if (b[i] == '\n' && s->pty) c[o++] = '\r'; c[o++] = b[i]; }
    ch_write(s, c, o);
}
static const char *errstr(s32 e) {
    static char other[32];
    switch (e) {
    case CARD_ERROR_BUSY: return "card is busy";
    case CARD_ERROR_WRONGDEVICE: return "the device in this slot is not a memory card";
    case CARD_ERROR_NOCARD: return "no memory card";
    case CARD_ERROR_NOFILE: return "no such file";
    case CARD_ERROR_IOERROR: return "I/O error";
    case CARD_ERROR_BROKEN: return "card is not formatted or damaged";
    case CARD_ERROR_EXIST: return "file exists";
    case CARD_ERROR_NOENT: return "no free directory entry";
    case CARD_ERROR_INSSPACE: return "not enough free blocks";
    case CARD_ERROR_ENCODING: return "card is formatted for another region (encoding)";
    default: snprintf(other, sizeof other, "card error %d", (int)e); return other;
    }
}
static u32 be32(const uint8_t *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static u16 be16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static void pb32(uint8_t *p, u32 v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void pb16(uint8_t *p, u16 v) { p[0] = v >> 8; p[1] = v; }

static void mc_close(int chn) { CARD_Unmount(chn); }
static s32 mc_open(int chn) {
    static int inited;
    if (plat_sd_slot() == chn) return CARD_ERROR_WRONGDEVICE;   // SD Gecko in dit slot
    if (!inited) { CARD_Init(NULL, NULL); inited = 1; }
    s32 r = CARD_ERROR_NOCARD;
    // Kort na de start of het insteken meldt het slot nog "geen kaart" of een I/O-fout: een seconde lang opnieuw vragen.
    for (int i = 0; i < 10; i++) {
        r = CARD_Mount(chn, work, NULL);
        if (r >= 0) break;
        CARD_Unmount(chn);
        if (r != CARD_ERROR_NOCARD && r != CARD_ERROR_BUSY && r != CARD_ERROR_IOERROR) return r;
        usleep(100000);
    }
    if (r < 0) return r;
    if ((r = CARD_GetSectorSize(chn, &sector)) >= 0 && (r = CARD_GetBlockCount(chn, &blocks)) >= 0) {
        r = CARD_GetDirectory(chn, dirs, &ndirs, true);
        if (r == CARD_ERROR_NOFILE) { ndirs = 0; r = 0; }       // lege kaart
    }
    if (r < 0) mc_close(chn);
    return r;
}
static u32 mc_free(void) {   // vrije blokken volgens de nieuwste van de twee bloktabellen in het werkgeheugen
    const uint8_t *a = work + 0x6000, *b = work + 0x8000;
    return be16(((int16_t)(be16(b + 4) - be16(a + 4)) > 0 ? b : a) + 6);
}

// "naam", "GAMEID/naam" (4 tekens spel + 2 maker) of "@nummer" uit mc ls. Index in dirs[], anders CARD_ERROR_NOFILE of -100 (meer dan één).
#define AMBIGUOUS (-100)
static int is_prefixed(const char *n) { return strlen(n) > 7 && n[6] == '/'; }
static int mc_find(const char *n) {
    if (n[0] == '@' && n[1]) {
        char *e; long v = strtol(n + 1, &e, 10);
        if (!*e) { for (int i = 0; i < ndirs; i++) if ((long)dirs[i].fileno == v) return i; return CARD_ERROR_NOFILE; }
    }
    int hit = CARD_ERROR_NOFILE;
    for (int i = 0; i < ndirs; i++) if (!strncmp(dirs[i].filename, n, CARD_FILENAMELEN) && strlen(n) <= CARD_FILENAMELEN) { if (hit >= 0) return AMBIGUOUS; hit = i; }
    if (hit >= 0 || !is_prefixed(n) || strlen(n + 7) > CARD_FILENAMELEN) return hit;
    for (int i = 0; i < ndirs; i++)
        if (!memcmp(dirs[i].gamecode, n, 4) && !memcmp(dirs[i].company, n + 4, 2) && !strncmp(dirs[i].filename, n + 7, CARD_FILENAMELEN)) return i;
    return CARD_ERROR_NOFILE;
}
static const char *finderr(int r) { return r == AMBIGUOUS ? "more than one file has this name; use GAMEID/name or @number (see mc ls)" : errstr(r); }

static void printable(char *o, const void *in, int n) {   // namen kunnen Shift-JIS of rommel bevatten
    const uint8_t *p = in; int i = 0;
    for (; i < n && p[i]; i++) o[i] = p[i] >= 0x20 && p[i] < 0x7f ? p[i] : '?';
    o[i] = 0;
}
static s32 read_file(int chn, card_dir *d, uint8_t *to) {
    card_file f; s32 r = CARD_OpenEntry(chn, d, &f);
    if (r < 0) return r;
    r = CARD_Read(&f, to, d->filelen, 0);
    CARD_Close(&f); return r;
}

static int ls_slot(sess_t *s, int chn, int only) {
    s32 r = mc_open(chn);
    if (r < 0) { say(s, "slot %c: %s\n", 'A' + chn, errstr(r)); return only; }
    say(s, "slot %c: %u of %u blocks free\n", 'A' + chn, (unsigned)mc_free(), (unsigned)(blocks - SYS_BLOCKS));
    for (int i = 0; i < ndirs; i++) {
        char g[5], c[3], n[CARD_FILENAMELEN + 1];
        printable(g, dirs[i].gamecode, 4); printable(c, dirs[i].company, 2); printable(n, dirs[i].filename, CARD_FILENAMELEN);
        say(s, "%4s%-3u %8u  %s%s/%s\n", "@", (unsigned)dirs[i].fileno, (unsigned)dirs[i].filelen, g, c, n);
    }
    mc_close(chn); return 0;
}

static int get(sess_t *s, int chn, const char *name, int raw) {
    s32 r = mc_open(chn);
    if (r < 0) { say(s, "mc: slot %c: %s\n", 'A' + chn, errstr(r)); return 1; }
    uint8_t *buf = plat_dol_buffer(0), hdr[GCI_HDR]; card_stat st; u8 perm = 0;
    int i = mc_find(name);
    const char *e = NULL;
    if (i < 0) e = finderr(i);
    else if (dirs[i].filelen > MC_BUF) e = "file is larger than 6 MB";
    else if ((r = CARD_GetStatus(chn, dirs[i].fileno, &st)) < 0 || (r = CARD_GetAttributes(chn, dirs[i].fileno, &perm)) < 0 ||
             (r = read_file(chn, &dirs[i], buf)) < 0) e = errstr(r);
    mc_close(chn);
    if (e) { say(s, "mc: %s: %s\n", name, e); return 1; }
    if (!raw) {
        memset(hdr, 0, sizeof hdr);
        memcpy(hdr, st.gamecode, 4); memcpy(hdr + 4, st.company, 2); hdr[6] = 0xff; hdr[7] = st.banner_fmt;
        memcpy(hdr + 8, st.filename, CARD_FILENAMELEN); pb32(hdr + 40, st.time); pb32(hdr + 44, st.icon_addr);
        pb16(hdr + 48, st.icon_fmt); pb16(hdr + 50, st.icon_speed); hdr[52] = perm;
        pb16(hdr + 54, SYS_BLOCKS); pb16(hdr + 56, dirs[i].filelen / BLOCK); pb16(hdr + 58, 0xffff); pb32(hdr + 60, st.comment_addr);
        if (ch_write(s, hdr, sizeof hdr)) return 1;
    }
    return ch_write(s, buf, dirs[i].filelen) ? 1 : 0;
}

static int rm(sess_t *s, int chn, const char *name) {
    s32 r = mc_open(chn);
    if (r < 0) { say(s, "mc: slot %c: %s\n", 'A' + chn, errstr(r)); return 1; }
    int i = mc_find(name); const char *e = NULL;
    if (i < 0) e = finderr(i); else if ((r = CARD_DeleteEntry(chn, &dirs[i])) < 0) e = errstr(r);
    mc_close(chn);
    if (e) { say(s, "mc: %s: %s\n", name, e); return 1; }
    return 0;
}

// Maakt het bestand aan en schrijft inhoud en gegevens. Bij een fout blijft er geen half bestand achter.
static s32 create(int chn, const card_stat *want, u8 perm, const uint8_t *data, u32 len) {
    char g[5] = {0}, c[3] = {0}, n[CARD_FILENAMELEN + 1] = {0};
    memcpy(g, want->gamecode, 4); memcpy(c, want->company, 2); memcpy(n, want->filename, CARD_FILENAMELEN);
    CARD_SetGamecode(g); CARD_SetCompany(c);   // CARD_Create neemt de spelcode hiervandaan (CARD_CreateEntry ook, ondanks card_dir)
    card_file f; card_stat st = *want;
    s32 r = CARD_Create(chn, n, len, &f);
    if (r >= 0) {
        s32 no = f.filenum;
        r = CARD_Write(&f, data, len, 0);
        if (r >= 0) r = CARD_SetStatus(chn, no, &st);
        if (r >= 0 && perm != CARD_ATTRIB_PUBLIC) r = CARD_SetAttributes(chn, no, perm);
        CARD_Close(&f);
        if (r < 0) CARD_Delete(chn, n);
    }
    CARD_SetGamecode(NULL); CARD_SetCompany(NULL);
    return r;
}

int mc_put_finish(const mc_put_t *p, uint8_t *buf, uint32_t len, char *msg, size_t msgsz) {
    card_stat st; u8 perm = CARD_ATTRIB_PUBLIC; uint8_t *data = buf, *old = NULL, *chk = NULL; int i = CARD_ERROR_NOFILE;
    char key[8 + CARD_FILENAMELEN + 1] = "";
    memset(&st, 0, sizeof st); st.icon_addr = st.comment_addr = (u32)-1;
#define FAIL(...) do { snprintf(msg, msgsz, "mc: " __VA_ARGS__); return 1; } while (0)
    if (!p->raw) {
        if (len < GCI_HDR + BLOCK || (len - GCI_HDR) % BLOCK || (len - GCI_HDR) / BLOCK != be16(buf + 56) || buf[0] == 0xff || !buf[0] || !buf[8])
            FAIL("not a valid .gci file (use -r GAMEID/name for plain data)\n");
        if (p->name[0]) FAIL("a .gci carries its own name; leave the name out (or use -r)\n");
        memcpy(st.gamecode, buf, 4); memcpy(st.company, buf + 4, 2); st.banner_fmt = buf[7]; memcpy(st.filename, buf + 8, CARD_FILENAMELEN);
        st.icon_addr = be32(buf + 44); st.icon_fmt = be16(buf + 48); st.icon_speed = be16(buf + 50); perm = buf[52]; st.comment_addr = be32(buf + 60);
        if ((st.icon_addr != (u32)-1 && st.icon_addr >= 512) || (st.comment_addr != (u32)-1 && st.comment_addr % 8192 > 8128)) FAIL("the .gci header has invalid icon or comment addresses\n");
        data += GCI_HDR; len -= GCI_HDR;
    } else if (!len) FAIL("empty file\n");

    s32 r = mc_open(p->chn);
    if (r < 0) FAIL("slot %c: %s\n", 'A' + p->chn, errstr(r));
    const char *e = NULL;
#define STOP(x) do { e = (x); goto done; } while (0)
    if (p->raw) {
        i = mc_find(p->name);
        if (i == AMBIGUOUS) STOP(finderr(i));
        if (i >= 0) { if ((r = CARD_GetStatus(p->chn, dirs[i].fileno, &st)) < 0 || (r = CARD_GetAttributes(p->chn, dirs[i].fileno, &perm)) < 0) STOP(errstr(r)); }
        else {
            if (!is_prefixed(p->name) || strlen(p->name + 7) > CARD_FILENAMELEN) STOP("a new file needs GAMEID/name: 6 characters, a slash and a name of at most 32");
            memcpy(st.gamecode, p->name, 4); memcpy(st.company, p->name + 4, 2); memcpy(st.filename, p->name + 7, strlen(p->name + 7));
        }
        u32 full = (len + sector - 1) / sector * sector;
        if (full > MC_BUF) STOP("file is larger than 6 MB");
        memset(data + len, 0, full - len); len = full;
    } else {
        for (int k = 0; k < ndirs; k++)
            if (!memcmp(dirs[k].gamecode, st.gamecode, 4) && !memcmp(dirs[k].company, st.company, 2) && !strncmp(dirs[k].filename, st.filename, CARD_FILENAMELEN)) i = k;
        if (len % sector) STOP("the size does not fit this card's sector size");
    }
    printable(key, st.gamecode, 4); printable(key + strlen(key), st.company, 2); strcat(key, "/"); printable(key + strlen(key), st.filename, CARD_FILENAMELEN);
    if (i >= 0 && !p->force) STOP("file exists; add -f to replace it");
    if (mc_free() * sector + (i >= 0 ? dirs[i].filelen : 0) < len) STOP(errstr(CARD_ERROR_INSSPACE));
    if (!(chk = memalign(32, len))) STOP("out of memory");
    card_stat ost; u8 operm = 0;
    if (i >= 0) {   // de oude versie blijft in het geheugen tot de nieuwe er goed op staat
        if (!(old = memalign(32, dirs[i].filelen))) STOP("out of memory");
        if ((r = CARD_GetStatus(p->chn, dirs[i].fileno, &ost)) < 0 || (r = CARD_GetAttributes(p->chn, dirs[i].fileno, &operm)) < 0 ||
            (r = read_file(p->chn, &dirs[i], old)) < 0 || (r = CARD_DeleteEntry(p->chn, &dirs[i])) < 0) STOP(errstr(r));
    }
    r = create(p->chn, &st, perm, data, len);
    if (r < 0) e = errstr(r);
    else {   // teruglezen en vergelijken
        card_dir d; memset(&d, 0, sizeof d);
        memcpy(d.gamecode, st.gamecode, 4); memcpy(d.company, st.company, 2); memcpy(d.filename, st.filename, CARD_FILENAMELEN); d.filelen = len;
        r = read_file(p->chn, &d, chk);
        if (r < 0) e = errstr(r); else if (memcmp(chk, data, len)) e = "verify failed: the card returns other data than was written";
        if (e) CARD_DeleteEntry(p->chn, &d);
    }
    if (e && old) {
        s32 b = create(p->chn, &ost, operm, old, dirs[i].filelen);
        snprintf(msg, msgsz, "mc: %s: %s (%s)\n", key, e, b < 0 ? "THE OLD VERSION IS LOST" : "old version put back");
        mc_close(p->chn); free(old); free(chk); return 1;
    }
done:
    mc_close(p->chn); free(old); free(chk);
    if (e) snprintf(msg, msgsz, "mc: %s: %s\n", key[0] ? key : p->name, e);
    else snprintf(msg, msgsz, "%s: %u bytes written and verified in slot %c\n", key, (unsigned)len, 'A' + p->chn);
    return e != NULL;
}

static const char *USAGE =
    "mc ls [A|B]                         list the memory cards\n"
    "mc get [-r] A|B <file>              file to stdout as .gci (-r: only the data)\n"
    "mc put [-f] A|B                     write a .gci from stdin (-f: replace)\n"
    "mc put -r [-f] A|B <GAMEID/name>    write plain data from stdin, padded to whole blocks\n"
    "mc rm A|B <file>\n"
    "<file> = name, GAMEID/name or @number from mc ls\n";
int mc_cmd(sess_t *s, int argc, char **argv, int is_exec, mc_put_t *put) {
    const char *c = argc > 1 ? argv[1] : "", *arg[2] = {0}; int n = 0, raw = 0, force = 0, bad = 0;
    for (int i = 2; i < argc; i++) {
        if (n == 0 && !strcmp(argv[i], "-r")) raw = 1;
        else if (n == 0 && !strcmp(argv[i], "-f")) force = 1;
        else if (n < 2) arg[n++] = argv[i];
        else bad = 1;
    }
    int chn = -1;
    if (arg[0] && arg[0][0] && !arg[0][1]) chn = (arg[0][0] == 'A' || arg[0][0] == 'a') ? 0 : (arg[0][0] == 'B' || arg[0][0] == 'b') ? 1 : -1;
    if (!bad && !strcmp(c, "ls") && !raw && !force && (n == 0 || (n == 1 && chn >= 0))) {
        if (n) return ls_slot(s, chn, 1);
        ls_slot(s, 0, 0); return ls_slot(s, 1, 0);
    }
    if (!bad && chn >= 0) {
        if (!strcmp(c, "rm") && n == 2 && !raw && !force) return rm(s, chn, arg[1]);
        if (!strcmp(c, "get") && n == 2 && !force && is_exec) return get(s, chn, arg[1], raw);
        if (!strcmp(c, "put") && is_exec && n == (raw ? 2 : 1)) {
            if (n == 2 && strlen(arg[1]) >= sizeof put->name) { say(s, "mc: name too long\n"); return 1; }
            put->chn = chn; put->raw = raw; put->force = force; snprintf(put->name, sizeof put->name, "%s", n == 2 ? arg[1] : "");
            return MC_STREAM;
        }
    }
    say(s, "%s", USAGE); return 2;
}
