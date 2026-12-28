#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Line console on the USB-Serial/JTAG driver. Every command ends with "CMD-DONE <name>". */
void console_start(void);
void console_print_info(void);
void console_print_te(const char *tag, uint32_t ms);
/* Transport-only stream of `frames` frames at the current settings, printed as one BENCH line. */
void console_bench(const char *tag, uint32_t frames);
/* `frames` full-screen invalidate + refresh cycles through LVGL, printed as one RENDER line. */
void console_render(const char *tag, int frames);

/* Each track's commands, in main/console_<track>.c. The dispatcher offers every line to these
 * first, whole and before it is split; a handler returns true only for a command it owns, and
 * may overwrite arguments in place (a secret must not stay in the line buffer). On "help" a
 * handler prints its own line and returns false, so the next handler and the main help run. */
bool console_settings_cmd(char *line);   /* SET */
bool console_ops_cmd(char *line);        /* OPS */
bool console_kit_cmd(char *line);        /* KIT */
bool console_alarm_cmd(char *line);      /* ALARMOUT */
bool console_netui_cmd(char *line);      /* NETUI */
bool console_almui_cmd(char *line);      /* ALMUI */
bool console_setup_cmd(char *line);      /* SETUP */
bool console_mem_cmd(char *line);        /* the internal-RAM gate bench */
bool console_update_cmd(char *line);     /* W8 UPDATE: update status|check [beta]|install|cancel */
bool console_sd_cmd(char *line);         /* W11 SD: sd status|probe|flush|tail ("sd" exactly, never sdfake) */
bool console_live_cmd(char *line);       /* W13 LIVE: live | sd ls | sd cat, for the website; product builds too */
bool console_days_cmd(char *line);       /* W15 DAYS: days list|load <YYYYMMDD>|status, daysfake fail */
bool console_whatsnew_cmd(char *line);   /* W16 WHATSNEW: whatsnew (show the What's new card again) */

/* W13 LIVE: the reply to an empty console line, "CYGM+ <version> ready", at most once a second. */
void console_live_banner(void);
