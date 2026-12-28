/*
 * The notice table (spec D.13): one row per snapshot fault bit, saying how it is shown, in which
 * colour, with which words and help code; the speaker-fault condition; and the home chips in the
 * order they take the banner slot. Pure C (no LVGL), so the host suite checks it. The network
 * icon's state is NETUI's netui_net_status() (scr_wifi_rules.h), not a column here.
 *
 * Today the home screen reads the table for the speaker chip's words; the other rows wait for the
 * notice queue (W2), and no screen shows the help codes yet (W3).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_model.h"

typedef enum { UI_SHOWN_ICON = 0, UI_SHOWN_CAUSE, UI_SHOWN_CHIP, UI_SHOWN_BANNER } ui_shown_t;
typedef enum { UI_LEVEL_INFO = 0, UI_LEVEL_WARN, UI_LEVEL_ALERT } ui_level_t;

typedef struct {
    uint32_t    bit;    /* CYGM_FAULT_* */
    uint8_t     shown;  /* ui_shown_t */
    uint8_t     level;  /* ui_level_t */
    const char *text;   /* the chip, banner or cause words */
    const char *help;   /* short help code, stable; nothing shows it before W3 */
} ui_notice_t;

/* The row for one CYGM_FAULT_* bit, NULL for an unknown bit. */
const ui_notice_t *ui_notice_for(uint32_t bit);
/* Every row, in bit order. */
const ui_notice_t *ui_notice_table(size_t *n);

/* The alarm path cannot sound: the snapshot's speaker flag or the SPEAKER fault bit. */
bool ui_notice_speaker_fault(const cygm_snapshot_t *s);
/* The card the speaker chip opens: what to check when the alarm sound fails. */
extern const char ui_notice_speaker_help_title[];
extern const char ui_notice_speaker_help[];

/* Home chips (HOME-5, HOME-6, ALM-19, W8), highest priority first: what cannot sound, then the alarms
 * that will not sound, then the unfinished first run, then a firmware update on offer. Every chip opens
 * something. */
typedef enum {
    UI_CHIP_SPEAKER = 0,          /* the SPEAKER row's words, red; opens the speaker card */
    UI_CHIP_ALARMS,               /* alarms off or not sounding ("Low alarm off", "Alarms: 1 off, 2 screen
                                     only"), amber; its words are the settings root's (scr_alarms_chip()), so
                                     the chip shows exactly when the root's Alarms tile is in the attention
                                     tone; opens the Alarms page */
    UI_CHIP_SETUP,                /* "Finish setup", opens the first-run wizard */
    UI_CHIP_UPDATE,               /* "Update" while the update service offers a version (CYGM_UPD_AVAILABLE);
                                     opens Settings, System, Update */
    UI_CHIP_KINDS,
} ui_chip_t;

typedef struct {
    bool speaker_fault;
    bool setup_unfinished;
    bool alarms;                  /* an alarm that can be silenced is off or will not sound */
    bool update;                  /* a firmware update is offered */
} ui_chip_in_t;

/* The chips to show, highest priority first; returns how many (at most max). */
size_t ui_notice_chips(const ui_chip_in_t *in, uint8_t *out, size_t max);
/* A chip's words; "" for UI_CHIP_ALARMS, whose words change with the alarms (scr_alarms_chip()). */
const char *ui_notice_chip_text(ui_chip_t c);
uint8_t ui_notice_chip_level(ui_chip_t c);
