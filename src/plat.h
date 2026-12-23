// Platform-haken: GameCube (main.c) en host-test (hosttest.c).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "ssh.h"

extern const char *fs_root;              // "sd:" op GC, een map op de host
int plat_sd_slot(void);                  // geheugenkaartslot waar de SD Gecko in zit (0 = A, 1 = B), anders -1
extern int fs_ok;                        // 0 = geen SD/FS beschikbaar
void plat_entropy(uint8_t out[32]);      // vers, onvoorspelbaar-ish materiaal
void plat_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
uint8_t *plat_grab(uint32_t *w, uint32_t *h);   // malloc'd RGB (w*h*3), NULL bij fout
uint8_t *plat_dol_buffer(uint32_t len);  // geheugen om een DOL in te laden
int plat_dol_valid(const uint8_t *buf, uint32_t len);
void plat_dol_launch(uint8_t *buf, uint32_t len);   // keert niet terug
void plat_reset(void);                   // keert niet terug
const char *plat_info(void);
int plat_speed(io_t *io, const char *line);   // snelheidstest ('SEND n' / 'RECV n'); 0 = afgehandeld
void plat_set_user(const char *name, uint32_t len);   // melding voor de statusbalk
int plat_clock_get(uint32_t *rtc, uint32_t *bias);   // ruwe klokchip + verschil uit het SRAM; 0 = klok antwoordt niet
int plat_clock_set(int64_t t);           // lokale tijd (seconden sinds 1970) in de klok van de console; 0 = mislukt
uint32_t plat_ms(void);                  // monotone milliseconden
#define MAX_DOL (6u * 1024 * 1024)
