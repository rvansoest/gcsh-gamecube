#pragma once
#include <gccore.h>
int dol_valid(const u8 *buf, u32 len);
void dol_launch(u8 *buf);
extern u32 ld_variant;   // loader-opschoning per bit uit te zetten (zie loader.c)
u8 *dol_buffer(void);
