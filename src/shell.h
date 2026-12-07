#pragma once
#include <stddef.h>
#include "ssh.h"
void shell_start(sess_t *s);
void exec_start(sess_t *s, const char *cmd);
void sftp_start(sess_t *s);
// logisch pad (altijd absoluut, ".." beperkt tot "/") <-> echt pad (fs_root + logisch)
void fs_abs(const char *cwd, const char *in, char *out, size_t sz);
void fs_real(const char *logical, char *out, size_t sz);
