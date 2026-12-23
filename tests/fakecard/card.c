// Slot A = kaart met 59 blokken, slot B = leeg slot. FAKECARD_FAIL=n laat de n-de CARD_Write mislukken.
#include <ogc/card.h>
#include <stdlib.h>
#include <string.h>
#define SEC 8192
#define NB 64
static struct { int used; card_stat st; u8 perm; u8 *data; } f[CARD_MAXFILES];
static int mounted, writes; static u8 gc[4] = {255}, co[2] = {255}; static u8 *wa;
static void upd(void) { int n = NB - 5; for (int i = 0; i < CARD_MAXFILES; i++) if (f[i].used) n -= f[i].st.len / SEC; memset(wa + 0x6000, 0, 8); wa[0x6005] = 2; wa[0x6006] = n >> 8; wa[0x6007] = n; memset(wa + 0x8000, 0, 8); wa[0x8005] = 1; }
static int freeb(void) { return wa[0x6006] << 8 | wa[0x6007]; }
s32 CARD_Init(const char *a, const char *b) { (void)a; (void)b; return 0; }
s32 CARD_Mount(s32 c, void *w, void *cb) { (void)cb; if (c) return CARD_ERROR_NOCARD; wa = w; mounted = 1; upd(); return 0; }
s32 CARD_Unmount(s32 c) { if (!c) mounted = 0; return 0; }
s32 CARD_GetSectorSize(s32 c, u32 *s) { (void)c; *s = SEC; return 0; }
s32 CARD_GetBlockCount(s32 c, u16 *s) { (void)c; *s = NB; return 0; }
s32 CARD_GetDirectory(s32 c, card_dir *d, s32 *n, bool all) {
    (void)all; int k = 0; if (c || !mounted) return CARD_ERROR_NOCARD;
    for (int i = 0; i < CARD_MAXFILES; i++) if (f[i].used) { d[k].fileno = i; d[k].filelen = f[i].st.len; memcpy(d[k].filename, f[i].st.filename, 32); memcpy(d[k].gamecode, f[i].st.gamecode, 4); memcpy(d[k].company, f[i].st.company, 2); k++; }
    *n = k; return k ? 0 : CARD_ERROR_NOFILE;
}
static int find(const char *n, const u8 *g, const u8 *c) {
    for (int i = 0; i < CARD_MAXFILES; i++) if (f[i].used && !strncmp(f[i].st.filename, n, 32) && (g[0] == 255 || !memcmp(g, f[i].st.gamecode, 4)) && (c[0] == 255 || !memcmp(c, f[i].st.company, 2))) return i;
    return CARD_ERROR_NOFILE;
}
s32 CARD_OpenEntry(s32 c, card_dir *d, card_file *o) { if (!mounted) return CARD_ERROR_NOCARD; int i = find(d->filename, d->gamecode, d->company); if (i < 0) return i; o->chn = c; o->filenum = i; return 0; }
s32 CARD_Close(card_file *o) { o->chn = -1; return 0; }
static s32 chkio(card_file *o, u32 n, u32 off) { return o->chn || !mounted ? CARD_ERROR_NOCARD : off + n > f[o->filenum].st.len ? CARD_ERROR_LIMIT : 0; }
s32 CARD_Read(card_file *o, void *b, u32 n, u32 off) { s32 r = chkio(o, n, off); if (!r && ((n & 511) || (uintptr_t)b & 31)) r = CARD_ERROR_FATAL_ERROR; if (!r) memcpy(b, f[o->filenum].data + off, n); return r; }
s32 CARD_Write(card_file *o, const void *b, u32 n, u32 off) {
    s32 r = chkio(o, n, off); const char *e = getenv("FAKECARD_FAIL"); if (e && ++writes == atoi(e)) return CARD_ERROR_IOERROR;
    if (!r && ((n % SEC) || (uintptr_t)b & 31)) r = CARD_ERROR_FATAL_ERROR; if (!r) memcpy(f[o->filenum].data + off, b, n); return r; }
s32 CARD_Create(s32 c, const char *n, u32 sz, card_file *o) {
    if (!mounted) return CARD_ERROR_NOCARD; if (strlen(n) > 32) return CARD_ERROR_NAMETOOLONG; if (!sz || sz % SEC) return CARD_ERROR_FATAL_ERROR;
    if (find(n, gc, co) >= 0) return CARD_ERROR_EXIST; if (freeb() * SEC < (int)sz) return CARD_ERROR_INSSPACE;
    int i = 0; while (i < CARD_MAXFILES && f[i].used) i++; if (i == CARD_MAXFILES) return CARD_ERROR_NOENT;
    memset(&f[i], 0, sizeof f[i]); f[i].used = 1; f[i].data = calloc(1, sz); f[i].perm = 4; f[i].st.len = sz; memcpy(f[i].st.filename, n, strlen(n)); memcpy(f[i].st.gamecode, gc, 4); memcpy(f[i].st.company, co, 2);
    o->chn = c; o->filenum = i; upd(); return 0;
}
static s32 del(int i) { if (i < 0) return i; free(f[i].data); f[i].used = 0; upd(); return 0; }
s32 CARD_Delete(s32 c, const char *n) { (void)c; return del(find(n, gc, co)); }
s32 CARD_DeleteEntry(s32 c, card_dir *d) { (void)c; return del(find(d->filename, d->gamecode, d->company)); }
s32 CARD_GetStatus(s32 c, s32 i, card_stat *s) { (void)c; *s = f[i].st; return 0; }
s32 CARD_SetStatus(s32 c, s32 i, card_stat *s) { (void)c; card_stat *t = &f[i].st; t->banner_fmt = s->banner_fmt; t->icon_addr = s->icon_addr; t->icon_fmt = s->icon_fmt; t->icon_speed = s->icon_speed; t->comment_addr = s->comment_addr; t->time = 1234; return 0; }
s32 CARD_GetAttributes(s32 c, s32 i, u8 *a) { (void)c; *a = f[i].perm; return 0; }
s32 CARD_SetAttributes(s32 c, s32 i, u8 a) { (void)c; f[i].perm = a; return 0; }
s32 CARD_SetGamecode(const char *g) { memset(gc, 255, 4); if (g) memcpy(gc, g, 4); return 0; }
s32 CARD_SetCompany(const char *g) { memset(co, 255, 2); if (g) memcpy(co, g, 2); return 0; }
