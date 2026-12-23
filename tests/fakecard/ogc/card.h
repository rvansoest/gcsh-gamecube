// Nagemaakte CARD_*-functies voor de host-test: kaarten in het geheugen, zelfde regels als libogc2 (zie card.c).
#pragma once
#include <stdbool.h>
#include <stdint.h>
typedef int32_t s32; typedef uint32_t u32; typedef uint16_t u16; typedef uint8_t u8;
#define CARD_WORKAREA (5 * 8 * 1024)
#define CARD_FILENAMELEN 32
#define CARD_MAXFILES 127
#define CARD_ATTRIB_PUBLIC 4
enum { CARD_ERROR_READY = 0, CARD_ERROR_BUSY = -1, CARD_ERROR_WRONGDEVICE = -2, CARD_ERROR_NOCARD = -3, CARD_ERROR_NOFILE = -4, CARD_ERROR_IOERROR = -5,
       CARD_ERROR_BROKEN = -6, CARD_ERROR_EXIST = -7, CARD_ERROR_NOENT = -8, CARD_ERROR_INSSPACE = -9, CARD_ERROR_LIMIT = -11, CARD_ERROR_NAMETOOLONG = -12,
       CARD_ERROR_ENCODING = -13, CARD_ERROR_FATAL_ERROR = -128 };
typedef struct { s32 chn, filenum, offset, len; u16 iblock; } card_file;
typedef struct { s32 chn; u32 fileno, filelen; u8 permissions; char filename[CARD_FILENAMELEN]; u8 gamecode[4], company[2]; bool showall; } card_dir;
typedef struct { char filename[CARD_FILENAMELEN]; u32 len, time; u8 gamecode[4], company[2], banner_fmt; u32 icon_addr; u16 icon_fmt, icon_speed; u32 comment_addr; } card_stat;
s32 CARD_Init(const char *, const char *);
s32 CARD_Mount(s32, void *, void *);
s32 CARD_Unmount(s32);
s32 CARD_GetSectorSize(s32, u32 *);
s32 CARD_GetBlockCount(s32, u16 *);
s32 CARD_GetDirectory(s32, card_dir *, s32 *, bool);
s32 CARD_OpenEntry(s32, card_dir *, card_file *);
s32 CARD_Close(card_file *);
s32 CARD_Read(card_file *, void *, u32, u32);
s32 CARD_Write(card_file *, const void *, u32, u32);
s32 CARD_Create(s32, const char *, u32, card_file *);
s32 CARD_Delete(s32, const char *);
s32 CARD_DeleteEntry(s32, card_dir *);
s32 CARD_GetStatus(s32, s32, card_stat *);
s32 CARD_SetStatus(s32, s32, card_stat *);
s32 CARD_GetAttributes(s32, s32, u8 *);
s32 CARD_SetAttributes(s32, s32, u8);
s32 CARD_SetGamecode(const char *);
s32 CARD_SetCompany(const char *);
