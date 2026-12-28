/*
 * Screenshots over the USB-Serial/JTAG console.
 *
 * Text header, binary chunks, text trailer:
 *   SHOT-BEGIN name=<fb|wire> w=.. h=.. fmt=.. bytes=.. chunk=4096 n=.. crc=XXXXXXXX [..]\n
 *   n x { "SHCK" u16 index, u16 length, u32 crc32(payload), payload }   (little-endian)
 *   \nSHOT-END name=.. ms=.. bytes_per_s=..\n
 * A chunk lost or corrupted on the way is fetched again with "shotget <name> i,j,...". The
 * snapshot (300 KB of PSRAM, twice for shotwire) is allocated per capture and freed 30 s after
 * the last stream; a later shotget answers "nothing to resend".
 */
#pragma once

#include "esp_err.h"

/* The LVGL frame buffer (it is the screen): 480x320 RGB565 little-endian. */
esp_err_t shot_fb(void);
/* The same frame as shot_fb plus the exact bytes the transport sent to the panel for it
 * (portrait 320x480 RGB565 big-endian), with a CRC32 per strip. */
esp_err_t shot_wire(void);
/* "fb 3,17" or "wire 0,5". */
esp_err_t shot_resend(const char *args);
