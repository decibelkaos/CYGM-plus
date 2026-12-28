/*
 * Small helpers shared by the NETUI screens (Wi-Fi and glucose source). Every function runs with
 * the LVGL lock held.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cygm_ops.h"
#include "lvgl.h"
#include "ui_kit.h"
#include "ui_screens.h"

#define NETUI_POLL_MS   250
#define NETUI_ROW_INSET 14
/* The core runs one operation at a time, so a ticket can read RUNNING for minutes while it waits
 * behind another; a ticket nothing answers about (status read false: unknown, or every read a lock
 * miss) for this long is gone. */
#define NETUI_LOST_TICKS (30000 / NETUI_POLL_MS)
/* A join or sign-in keeps its page awake for its first 3 min of RUNNING at most; after that the
 * kit's idle return may take the display back to the readings while the operation goes on in the
 * background. */
#define NETUI_AWAKE_TICKS (180000 / NETUI_POLL_MS)

/* One poll of a ticket on the page's timer. Returns CYGM_OP_OK or CYGM_OP_FAILED (with *reason)
 * once it ended, CYGM_OP_RUNNING while it waits or runs, and CYGM_OP_IDLE once nothing has
 * answered about it for NETUI_LOST_TICKS. *miss counts those ticks. With keep_awake, a running
 * ticket counts as activity, so the kit's 60 s idle return does not close the page under it. */
cygm_op_state_t netui_poll(uint32_t ticket, uint16_t *miss, uint16_t *reason, bool keep_awake);
/* keep_awake for a join or sign-in that has read RUNNING for `running_ticks` polls. */
bool netui_keep_awake(uint16_t running_ticks);
/* A toast of the reason table's first sentence (the kit's toast is one line); "Still working on
 * the last request." for CYGM_R_BUSY. */
void netui_toast_reason(uint16_t reason);

/* Page options for a screen opened with `flow` (NULL: from the menu, with Back). A root page's
 * on_back/on_next/on_skip report to flow->on_exit once; their context is freed by that call,
 * which runs after the page is deleted and touches no object. False only on an allocation
 * failure. */
bool netui_flow_opts(const ui_flow_t *flow, kit_page_opts_t *o);
/* The page could not be opened: frees the options' context and tells the flow UI_FLOW_BACK. */
void netui_flow_failed(const ui_flow_t *flow, kit_page_opts_t *o);

lv_obj_t *netui_wrap_label(lv_obj_t *parent, const lv_font_t *font, uint32_t rgb, const char *txt);
/* A grey sentence across the body, inset to line up with the rows. */
lv_obj_t *netui_note(lv_obj_t *body, const lv_font_t *font, const char *txt);
/* A small grey heading over a group of rows; returns it. */
lv_obj_t *netui_section(lv_obj_t *body, const char *txt);
/* A full-width column with no look of its own. */
lv_obj_t *netui_column(lv_obj_t *parent);
/* A card with a 20 px headline and a 16 px sentence under it; returns the card. */
lv_obj_t *netui_message_card(lv_obj_t *parent, lv_obj_t **head, lv_obj_t **text);
/* True while the page holding `body` is the active screen. */
bool netui_page_active(lv_obj_t *body);
