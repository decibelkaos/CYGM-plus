/*
 * Hold-to-confirm on any object (kit_hold_attach() in ui_kit.h); the kit's hold rows use it too.
 *
 * A hold of hold_ms then a release completes; a shorter release is "too short"; PRESS_LOST
 * abandons, and so does a scroll of the page: LVGL 8.4 sends no PRESS_LOST when a drag turns into
 * a scroll (lv_indev.c indev_proc_press() stops re-searching once scroll_obj is set) and then
 * sends RELEASED to the pressed object, so a scroll is checked on every PRESSING and at release.
 * The fill, if given, widens on a 100 ms timer; one full frame per step on this panel.
 *
 * KIT_HOLD_FIRE completes on the fill step instead, with the finger still down (kit_hold_fire.h):
 * done runs from the timer, the fill stays full, and that press's release and PRESS_LOST do nothing.
 */
#include "kit_internal.h"

#include <stdio.h>
#include <string.h>

#include "kit_hold_fire.h"

#define HOLD_TICK_MS 100
#define HOLDER_MAGIC 0x4B484C44u

struct kit_holder {
    uint32_t magic;
    lv_obj_t *target, *fill;
    lv_timer_t *timer;
    kit_hold_sm_t sm;
    uint8_t mode;                    /* kit_hold_t: KIT_HOLD_CONFIRM or KIT_HOLD_FIRE */
    bool abandoned;                  /* this press was lost; its release does nothing */
    bool fired;                      /* KIT_HOLD_FIRE: this press has acted; its release does nothing */
    bool full_logged;
    kit_open_fn done, too_short;
    kit_hold_fill_fn on_fill;
    void *ctx;
};

static void stop_timer(kit_holder_t *h)
{
    if (h->timer) {
        lv_timer_del(h->timer);
        h->timer = NULL;
    }
}

void kit_holder_show(kit_holder_t *h, uint16_t permille)
{
    if (!h) {
        return;
    }
    if (h->fill) {
        const lv_coord_t w = (lv_coord_t)((int32_t)lv_obj_get_width(h->target) * permille / 1000);
        ui_set_hidden(h->fill, w <= 0);
        if (w > 0 && lv_obj_get_width(h->fill) != w) {
            lv_obj_set_width(h->fill, w);
        }
    }
    if (h->on_fill) {
        h->on_fill(permille, h->ctx);
    }
}

static void tick_cb(lv_timer_t *t)
{
    kit_holder_t *h = t->user_data;
    if (h->mode == KIT_HOLD_FIRE) {
        const uint32_t now = lv_tick_get();
        const uint32_t held = now - h->sm.t_press;
        if (!kit_hold_fire_step(&h->sm, now)) {
            kit_holder_show(h, kit_hold_fill(&h->sm, now));
            return;
        }
        stop_timer(h);
        h->fired = true;
        kit_holder_show(h, 1000);
        printf("KIT hold fired after %lu ms, finger still down\n", (unsigned long)held);
        /* done may delete the target, which frees h: nothing reads h after this call. */
        if (h->done) {
            h->done(h->ctx);
        }
        return;
    }
    kit_holder_show(h, kit_hold_fill(&h->sm, lv_tick_get()));
    if (h->sm.state == KIT_HS_FULL && !h->full_logged) {
        h->full_logged = true;
        printf("KIT hold full after %lu ms; waiting for release\n", (unsigned long)lv_tick_elaps(h->sm.t_press));
    }
}

static void abandon(kit_holder_t *h, uint32_t now, const char *why)
{
    stop_timer(h);
    if (h->sm.state == KIT_HS_FILLING || h->sm.state == KIT_HS_FULL) {
        printf("KIT hold abandoned after %lu ms (%s)\n", (unsigned long)(now - h->sm.t_press), why);
    }
    kit_hold_lost(&h->sm);
    h->abandoned = true;
    kit_holder_show(h, 0);
}

static bool scrolled(void)
{
    lv_indev_t *in = lv_indev_get_act();
    return in && lv_indev_get_scroll_obj(in) != NULL;
}

static void event_cb(lv_event_t *e)
{
    kit_holder_t *h = lv_event_get_user_data(e);
    const lv_event_code_t code = lv_event_get_code(e);
    const uint32_t now = lv_tick_get();
    if (code == LV_EVENT_DELETE) {
        stop_timer(h);
        h->magic = 0;
        lv_mem_free(h);
        return;
    }
    if (code == LV_EVENT_PRESSED) {
        kit_hold_press(&h->sm, now);
        h->full_logged = false;
        h->abandoned = false;
        h->fired = false;
        stop_timer(h);
        h->timer = lv_timer_create(tick_cb, HOLD_TICK_MS, h);
    } else if (code == LV_EVENT_PRESSING) {
        if (!h->abandoned && !h->fired && scrolled()) {
            abandon(h, now, "the page scrolled");
        }
    } else if (code == LV_EVENT_RELEASED) {
        if (h->fired) {
            printf("KIT hold released after %lu ms: it had fired\n", (unsigned long)(now - h->sm.t_press));
            return;
        }
        if (!h->abandoned && scrolled()) {
            abandon(h, now, "the page scrolled");
        }
        if (h->abandoned) {
            return;
        }
        stop_timer(h);
        const uint32_t held = now - h->sm.t_press;
        const bool full = kit_hold_release(&h->sm, now);
        /* A FIRE hold released at hold_ms before its step saw it fires here; its fill stays full. */
        kit_holder_show(h, full && h->mode == KIT_HOLD_FIRE ? 1000 : 0);
        kit_hold_cancel(&h->sm);   /* whatever comes next (a card) keeps its own state */
        printf("KIT hold released after %lu ms: %s\n", (unsigned long)held, full ? "complete" : "too short");
        const kit_open_fn fn = full ? h->done : h->too_short;
        if (fn) {
            fn(h->ctx);
        }
    } else if (code == LV_EVENT_PRESS_LOST) {
        if (!h->abandoned && !h->fired) {
            abandon(h, now, "press lost");
        }
    }
}

kit_holder_t *kit_hold_bind(lv_obj_t *target, lv_obj_t *fill, uint32_t hold_ms, kit_open_fn done,
                            kit_open_fn too_short, kit_hold_fill_fn on_fill, void *ctx)
{
    return kit_hold_bind_mode(target, fill, hold_ms, KIT_HOLD_CONFIRM, done, too_short, on_fill, ctx);
}

kit_holder_t *kit_hold_bind_mode(lv_obj_t *target, lv_obj_t *fill, uint32_t hold_ms, kit_hold_t mode, kit_open_fn done,
                                 kit_open_fn too_short, kit_hold_fill_fn on_fill, void *ctx)
{
    if (!target) {
        return NULL;
    }
    kit_holder_t *h = lv_mem_alloc(sizeof(*h));
    if (!h) {
        printf("KIT hold alloc failed\n");
        return NULL;
    }
    memset(h, 0, sizeof(*h));
    h->magic = HOLDER_MAGIC;
    h->target = target;
    h->fill = fill;
    h->mode = mode == KIT_HOLD_FIRE ? KIT_HOLD_FIRE : KIT_HOLD_CONFIRM;
    h->done = done;
    h->too_short = too_short;
    h->on_fill = on_fill;
    h->ctx = ctx;
    kit_hold_init(&h->sm, hold_ms ? hold_ms : KIT_HOLD_FILL_MS);
    lv_obj_add_flag(target, LV_OBJ_FLAG_CLICKABLE);
    kit_no_focus(target);
    /* Sliding off the target must lose the press (PRESS_LOST abandons), so no press lock. */
    lv_obj_clear_flag(target, LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(target, event_cb, LV_EVENT_PRESSED, h);
    lv_obj_add_event_cb(target, event_cb, LV_EVENT_PRESSING, h);
    lv_obj_add_event_cb(target, event_cb, LV_EVENT_RELEASED, h);
    lv_obj_add_event_cb(target, event_cb, LV_EVENT_PRESS_LOST, h);
    lv_obj_add_event_cb(target, event_cb, LV_EVENT_DELETE, h);
    if (fill) {
        ui_set_hidden(fill, true);
    }
    return h;
}

void kit_hold_attach(lv_obj_t *target, lv_obj_t *fill, uint32_t hold_ms, kit_open_fn done, kit_open_fn too_short,
                     void *ctx)
{
    kit_hold_bind(target, fill, hold_ms, done, too_short, NULL, ctx);
}
