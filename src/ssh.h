// Minimale SSH-2-server (één sessie-kanaal): curve25519-sha256, ssh-ed25519, chacha20-poly1305@openssh.com.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct io {
    int (*rd)(void *ctx, void *buf, int n);        // blokkerend, >0 = bytes, <=0 = fout/EOF
    int (*wr)(void *ctx, const void *buf, int n);  // schrijft alles, 0 = ok, <0 = fout
    void *ctx;
    int authed;                                    // 1 = ingelogd (dan gelden ruimere tijdslimieten)
} io_t;

typedef struct sess sess_t;
struct sess {
    io_t *io;
    int pty;
    int chan_open;
    uint32_t remote_chan, remote_win, remote_max;
    uint32_t our_win;
    int closed;
    // handler voor het kanaal (shell/exec/sftp)
    void (*on_data)(sess_t *, const uint8_t *, uint32_t);
    void (*on_eof)(sess_t *);
    void (*on_free)(sess_t *);   // sessie-einde: handles sluiten (hdata zelf wordt daarna vrijgegeven)
    void *hdata;
    void *priv;   // transportstaat
};

void ssh_serve(io_t *io);                              // volledige verbinding afhandelen
int ch_write(sess_t *s, const void *buf, uint32_t n);  // naar client (stdout), respecteert venster
void ch_exit(sess_t *s, int code);                     // exit-status + EOF + close
void ssh_pair_start(uint32_t seconds);   // accepteer de eerstvolgende ed25519-sleutel en bewaar hem
int ssh_pairing_active(void);
int ssh_pairing_remaining(void);
