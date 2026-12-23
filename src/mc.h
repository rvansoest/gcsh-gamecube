// Geheugenkaart (slot A/B) voor de shell: mc ls/get/put/rm. Bestanden gaan als .gci (64 bytes kop + data) of kaal (-r).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "ssh.h"
typedef struct { int chn, raw, force; char name[64]; } mc_put_t;
// Exitcode; MC_STREAM = 'put' klaar om stdin te ontvangen (daarna mc_put_finish)
#define MC_STREAM (-1)
int mc_cmd(sess_t *s, int argc, char **argv, int is_exec, mc_put_t *put);
int mc_put_finish(const mc_put_t *put, uint8_t *buf, uint32_t len, char *msg, size_t msgsz);
