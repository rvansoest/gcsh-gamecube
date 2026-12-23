/* From CubeMusic (https://github.com/emukidid/cubemusic), MIT, Copyright (c) 2016 emukidid; see dolfile.c. */
#pragma once
/* Loads and starts the .dol. Only returns (-1) if something went wrong before the point of no return. */
int dolfile_launch(const char *path);
/* main.c: closes the connection and the SD card just before the jump */
void dol_before_jump(void);
void dlog(const char *msg);
