/* Helpers shared by the NETUI screens (scr_wifi_common.h). */
#include "scr_wifi_common.h"

#include <stdio.h>
#include <string.h>

#include "scr_wifi_rules.h"
#include "ui_theme.h"

void netui_toast_reason(uint16_t reason)
{
    char line[64];
    netui_reason_first(reason, line, sizeof(line));
    kit_toast(line, NULL, NULL);
}

bool netui_keep_awake(uint16_t running_ticks)
{
    return running_ticks < NETUI_AWAKE_TICKS;
}

cygm_op_state_t netui_poll(uint32_t ticket, uint16_t *miss, uint16_t *reason, bool keep_awake)
{
    cygm_op_status_t st;
    if (ticket && cygm_op_status(ticket, &st)) {
        *miss = 0;
        if (st.state == CYGM_OP_OK || st.state == CYGM_OP_FAILED) {
            *reason = st.reason;
            return st.state;
        }
    } else if (++*miss > NETUI_LOST_TICKS) {
        return CYGM_OP_IDLE;
    }
    if (keep_awake) {
        lv_disp_trig_activity(NULL);
    }
    return CYGM_OP_RUNNING;
}

typedef struct {
    ui_flow_t flow;
} flow_box_t;

static void flow_end(void *ctx, int result)
{
    flow_box_t *f = ctx;
    if (!f) {
        return;
    }
    const ui_flow_t fl = f->flow;
    lv_mem_free(f);
    if (fl.on_exit) {
        fl.on_exit(result, fl.ctx);
    }
}

static void flow_back(void *ctx) { flow_end(ctx, UI_FLOW_BACK); }
static void flow_next(void *ctx) { flow_end(ctx, UI_FLOW_NEXT); }
static void flow_skip(void *ctx) { flow_end(ctx, UI_FLOW_SKIP); }

bool netui_flow_opts(const ui_flow_t *flow, kit_page_opts_t *o)
{
    memset(o, 0, sizeof(*o));
    if (!flow) {
        return true;
    }
    flow_box_t *f = lv_mem_alloc(sizeof(*f));
    if (!f) {
        return false;
    }
    f->flow = *flow;
    o->wizard = flow->wizard;
    o->on_back = flow_back;
    o->on_next = flow_next;
    o->on_skip = flow_skip;
    o->ctx = f;
    return true;
}

void netui_flow_failed(const ui_flow_t *flow, kit_page_opts_t *o)
{
    if (o->ctx) {
        lv_mem_free(o->ctx);
        o->ctx = NULL;
    }
    printf("NETUI page not opened\n");
    if (flow && flow->on_exit) {
        flow->on_exit(UI_FLOW_BACK, flow->ctx);
    }
}

lv_obj_t *netui_wrap_label(lv_obj_t *parent, const lv_font_t *font, uint32_t rgb, const char *txt)
{
    lv_obj_t *l = ui_label(parent, font, rgb, txt);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(l, LV_PCT(100));
    return l;
}

lv_obj_t *netui_note(lv_obj_t *body, const lv_font_t *font, const char *txt)
{
    lv_obj_t *l = netui_wrap_label(body, font, COLOR_TEXT_GRAY, txt);
    lv_obj_set_style_pad_left(l, 4, 0);
    lv_obj_set_style_pad_right(l, 4, 0);
    return l;
}

lv_obj_t *netui_section(lv_obj_t *body, const char *txt)
{
    lv_obj_t *l = ui_label(body, &lv_font_montserrat_14, COLOR_TEXT_GRAY, txt);
    lv_obj_set_style_pad_top(l, 8, 0);
    lv_obj_set_style_pad_left(l, 4, 0);
    return l;
}

lv_obj_t *netui_column(lv_obj_t *parent)
{
    lv_obj_t *b = ui_plain(parent);
    lv_obj_set_size(b, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_layout(b, LV_LAYOUT_FLEX);
    lv_obj_set_flex_flow(b, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(b, 4, 0);
    return b;
}

lv_obj_t *netui_message_card(lv_obj_t *parent, lv_obj_t **head, lv_obj_t **text)
{
    lv_obj_t *c = netui_column(parent);
    ui_glass_card(c);
    lv_obj_set_style_pad_all(c, NETUI_ROW_INSET, 0);
    lv_obj_set_style_pad_row(c, 6, 0);
    *head = netui_wrap_label(c, &lv_font_montserrat_20, COLOR_TEXT_WHITE, "");
    *text = netui_wrap_label(c, &lv_font_montserrat_16, COLOR_TEXT_GRAY, "");
    return c;
}

bool netui_page_active(lv_obj_t *body)
{
    return body && lv_obj_get_screen(body) == lv_scr_act();
}
