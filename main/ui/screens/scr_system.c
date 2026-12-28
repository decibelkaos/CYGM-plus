/*
 * System (spec D.3): About (SYS-2 lite), Run setup again (ONB-2), Restart (SYS-4), Reset with
 * three levels (SYS-3), the important notice (ONB-8, read-only), the row of the firmware update
 * page (W8, scr_update.c) and the row of the Memory card page (W11, scr_sd.c).
 *
 * Restart is a hold-to-confirm row that asks the core to restart (cygm_restart): the button marked
 * RESET on the back is the charger's power key, not a reset, and the chip's own keys are hidden, so
 * a software restart is the only one a user has; the panel driver starts it from a running panel
 * (BOARD Q2), which a bench restart on 2026-11-08 confirmed. Each reset level
 * says what it erases and what it keeps, as cygm_reset() does it.
 */
#include "scr_settings.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cygm_model.h"
#include "cygm_ops.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "scr_sd.h"
#include "scr_settings_text.h"
#include "scr_setup_logic.h"
#include "scr_update.h"
#include "spi_flash_mmap.h"
#include "ui_notice.h"
#include "ui_theme.h"
#include "version.h"

const char scr_notice_text[] =
    "CYGM shows readings copied from your CGM's own service. It is not a medical device and is not approved for "
    "treatment decisions. Readings can arrive late or not at all, for example when Wi-Fi or the service is down. "
    "Keep your CGM's own app or reader, with its alarms on, as your primary source.";

static scr_flow_t s_flow;

/* ---- About ---- */

#define MAX_PARTS 16

static struct {
    int check;              /* setup_part_check() of the running table */
    const char *slot;       /* label of the app partition this code runs from */
} s_about = {.check = -2};

static void read_partitions(void)
{
    setup_part_t found[MAX_PARTS];
    size_t n = 0;
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_ANY, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        if (p->type > ESP_PARTITION_TYPE_DATA || n == MAX_PARTS) {
            continue;   /* the bootloader and table pseudo-partitions are not rows of the table */
        }
        found[n++] = (setup_part_t){p->label, (uint8_t)p->type, (uint8_t)p->subtype, p->address, p->size};
    }
    esp_partition_iterator_release(it);
    s_about.check = setup_part_check(found, n);

    s_about.slot = "unknown";
    const size_t phys = spi_flash_cache2phys((const void *)read_partitions);
    it = esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, NULL);
    for (; it; it = esp_partition_next(it)) {
        const esp_partition_t *p = esp_partition_get(it);
        if (phys != SPI_FLASH_CACHE2PHYS_FAIL && phys >= p->address && phys < p->address + p->size) {
            s_about.slot = p->label;
        }
    }
    esp_partition_iterator_release(it);
    if (s_about.check == -1) {
        printf("SETUP about: partition table matches D.7 (%u rows), running from %s\n", (unsigned)n, s_about.slot);
    } else {
        printf("SETUP about: partition table differs from D.7 at row %d (%u partitions found), running from %s\n",
               s_about.check, (unsigned)n, s_about.slot);
    }
}

static void v_version(char *b, size_t n, void *c) { (void)c; snprintf(b, n, "%s", CYGM_VERSION_STRING); }

/* The app descriptor's build date, in the user's date order and clock. */
static void v_built(char *b, size_t n, void *c)
{
    (void)c;
    const esp_app_desc_t *d = esp_app_get_description();
    setup_fmt_build_date(d->date, d->time, scr_get_i(CYGM_SETTING_DISPLAY_DATE_DMY, 0) != 0,
                         scr_get_i(CYGM_SETTING_DISPLAY_CLOCK_24H, 0) != 0, b, n);
}

static void v_uptime(char *b, size_t n, void *c)
{
    (void)c;
    const uint32_t m = (uint32_t)(esp_timer_get_time() / 60000000);
    if (m < 60) {
        snprintf(b, n, "%lu min", (unsigned long)m);
    } else if (m < 24 * 60) {
        snprintf(b, n, "%lu h %lu min", (unsigned long)(m / 60), (unsigned long)(m % 60));
    } else {
        snprintf(b, n, "%lu d %lu h", (unsigned long)(m / 1440), (unsigned long)((m / 60) % 24));
    }
}

static void v_int_free(char *b, size_t n, void *c)
{
    (void)c;
    snprintf(b, n, "%u bytes", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
}

static void v_int_min(char *b, size_t n, void *c)
{
    (void)c;
    snprintf(b, n, "%u bytes", (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
}

static void v_int_block(char *b, size_t n, void *c)
{
    (void)c;
    snprintf(b, n, "%u bytes", (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
}

static void v_psram(char *b, size_t n, void *c)
{
    (void)c;
    snprintf(b, n, "%u bytes", (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
}

static void v_slot(char *b, size_t n, void *c) { (void)c; snprintf(b, n, "%s", s_about.slot ? s_about.slot : ""); }

static void v_table(char *b, size_t n, void *c)
{
    (void)c;
    snprintf(b, n, "%s", s_about.check == -1 ? "Matches the expected table" : "Does not match the expected table");
}

static void v_sound(char *b, size_t n, void *c)
{
    (void)c;
    cygm_snapshot_t s;
    if (cygm_get_snapshot(&s)) {
        snprintf(b, n, "%s", ui_notice_speaker_fault(&s) ? "Fault: alarms can't sound" : "OK");
    }
}

void scr_about_open(void)
{
    lv_obj_t *b = kit_page_open("About", NULL);
    if (!b) {
        return;
    }
    read_partitions();
    kit_row_info(b, "Version", v_version);
    kit_row_info(b, "Built", v_built);
    kit_row_info(b, "Running for", v_uptime);
    kit_row_info(b, "Alarm sound", v_sound);
    if (s_about.check != -1) {
        scr_text(b, "This unit cannot update over the air.", COLOR_TEXT_RED);
    }
    /* What support asks for, kept apart from what a user reads. */
    scr_text(b, "For support", COLOR_TEXT_GRAY);
    kit_row_info(b, "Internal memory free", v_int_free);
    kit_row_info(b, "Internal memory, lowest", v_int_min);
    kit_row_info(b, "Largest internal block", v_int_block);
    kit_row_info(b, "External memory free", v_psram);
    kit_row_info(b, "App slot", v_slot);
    kit_row_info(b, "Partition table", v_table);
}

/* ---- Restart and the notice ---- */

static lv_obj_t *s_restart_status;

static void restart_page_delete(lv_event_t *e)
{
    (void)e;
    s_restart_status = NULL;
}

static void do_restart(void *c)
{
    (void)c;
    if (s_restart_status) {
        ui_set_text(s_restart_status, "Restarting. The screen goes dark for a moment and comes back on its own.");
    }
    cygm_restart();
}

void scr_restart_open(void)
{
    lv_obj_t *b = kit_page_open("Restart", NULL);
    if (!b) {
        return;
    }
    s_restart_status = scr_text(b, "Restarts the device as it is. Nothing is erased; a snoozed alarm is cleared. "
                                   "It is back in about ten seconds.",
                                COLOR_TEXT_WHITE);
    lv_obj_add_event_cb(s_restart_status, restart_page_delete, LV_EVENT_DELETE, NULL);
    kit_row_action_ex(b, "Restart now", do_restart, NULL, KIT_HOLD_CONFIRM, "Restart the device now?");
    scr_text(b, "The button on the back only switches a powered-off device on; it does not restart a running one.",
             COLOR_TEXT_GRAY);
}

void scr_notice_open(void)
{
    lv_obj_t *b = kit_page_open("Important notice", NULL);
    if (!b) {
        return;
    }
    scr_text(b, scr_notice_text, COLOR_TEXT_WHITE);
    if (scr_get_i(CYGM_SETTING_SYSTEM_DISCLAIMER_OK, 0)) {
        scr_text(b, "You accepted this notice during setup.", COLOR_TEXT_GRAY);
    }
}

/* ---- Reset ---- */

static const struct {
    const char *title;
    const char *line;   /* the page's one line: what it erases, what it keeps */
    const char *what;   /* the confirmation card, in full */
} k_reset[3] = {
    [CYGM_RESET_SETTINGS] = {"Reset settings", "Factory settings. Keeps Wi-Fi, the sign-in and the readings.",
                             "Erases every setting, the alarm limits and the place included, back to the factory "
                             "values. Keeps the Wi-Fi networks, the glucose service sign-in, the reading history, "
                             "the setup progress and the notice you accepted."},
    /* The title is also the confirmation card's 150 px button: it has to fit there. */
    [CYGM_RESET_SIGNOUT_NETWORKS] = {"Sign out fully", "Signs out, forgets Wi-Fi, deletes the readings. Keeps settings.",
                                     "Signs out of the glucose service, forgets every Wi-Fi network and deletes "
                                     "the reading history. Keeps every setting, the setup progress and the notice "
                                     "you accepted."},
    [CYGM_RESET_EVERYTHING] = {"Erase everything", "Erases it all. Setup starts again.",
                               "Erases every setting, network and sign-in, the reading history and the notice "
                               "you accepted. Setup starts again."},
};

static struct {
    lv_obj_t *status;
    lv_timer_t *timer;
    uint32_t ticket;
} s_reset;

static void reset_poll(lv_timer_t *t)
{
    (void)t;
    cygm_op_status_t st;
    if (!s_reset.status || !cygm_op_status(s_reset.ticket, &st)) {
        return;
    }
    if (st.state == CYGM_OP_OK) {
        ui_set_text(s_reset.status, "Done. The device restarts now.");
    } else if (st.state == CYGM_OP_FAILED) {
        /* A failed reset leaves the device running, so the page says it did not happen. */
        char b[160];
        snprintf(b, sizeof(b), "The reset did not finish. %s", cygm_reason_text(st.reason));
        ui_set_text(s_reset.status, b);
    }
}

static void reset_page_delete(lv_event_t *e)
{
    (void)e;
    if (s_reset.timer) {
        lv_timer_del(s_reset.timer);
    }
    memset(&s_reset, 0, sizeof(s_reset));
}

static void do_reset(void *ctx)
{
    const cygm_reset_level_t level = (cygm_reset_level_t)(uintptr_t)ctx;
    const uint32_t t = cygm_reset(level);
    printf("SETUP reset level %d confirmed: ticket %lu\n", (int)level, (unsigned long)t);
    /* The result takes the Reset page's place, so the stack never grows past three. The card's
     * confirm runs outside any event of the page, so closing it here is safe. */
    kit_page_close();
    lv_obj_t *b = kit_page_open(k_reset[level].title, NULL);
    if (!b) {
        return;
    }
    s_reset.ticket = t;
    /* Erasing everything wipes the history partition to its last byte, which takes up to a minute. */
    const char *running = level == CYGM_RESET_EVERYTHING
                              ? "Erasing everything, the reading history included. This takes up to a minute: keep "
                                "the device powered. It restarts when done."
                              : "Resetting. The device restarts when done.";
    s_reset.status = scr_text(b, t ? running : cygm_reason_text(CYGM_R_BUSY), COLOR_TEXT_WHITE);
    lv_obj_add_event_cb(s_reset.status, reset_page_delete, LV_EVENT_DELETE, NULL);
    if (t) {
        s_reset.timer = lv_timer_create(reset_poll, 250, NULL);
    }
}

void scr_reset_open(void)
{
    lv_obj_t *b = kit_page_open("Reset", NULL);
    if (!b) {
        return;
    }
    scr_text(b, "Hold a row, release, then confirm. Each restarts the device.", COLOR_TEXT_GRAY);
    for (int l = CYGM_RESET_SETTINGS; l <= CYGM_RESET_EVERYTHING; l++) {
        scr_text(b, k_reset[l].line, COLOR_TEXT_WHITE);
        kit_row_action_ex(b, k_reset[l].title, do_reset, (void *)(uintptr_t)l, KIT_HOLD_CONFIRM, k_reset[l].what);
    }
}

/* ---- the System page ---- */

static void v_about(char *b, size_t n, void *c) { (void)c; scr_fmt_version(b, n); }
static void v_again(char *b, size_t n, void *c) { (void)c; snprintf(b, n, "Starts at step 1, erases nothing"); }
static void v_restart(char *b, size_t n, void *c) { (void)c; snprintf(b, n, "Restarts the device, erases nothing"); }
static void v_reset(char *b, size_t n, void *c) { (void)c; snprintf(b, n, "Settings, sign-out, or everything"); }
static void v_notice(char *b, size_t n, void *c) { (void)c; snprintf(b, n, "Not a medical device"); }

static void v_update(char *b, size_t n, void *c)
{
    (void)c;
    cygm_update_status_t s = {0};
    scr_update_read(&s);
    scr_text_update_state(&s, b, n);
}

static void v_card(char *b, size_t n, void *c)
{
    (void)c;
    cygm_sd_status_t s = {0};
    scr_sd_read(&s);
    scr_text_sd_row(&s, b, n);
}

static void setup_again(void *arg)
{
    (void)arg;
    kit_close_all();
    printf("SETUP run setup again\n");
    scr_setup_start(1);
}

static void o_update(void *c) { (void)c; scr_update_open(NULL); }
static void o_card(void *c) { (void)c; scr_sd_open(NULL); }
static void o_about(void *c) { (void)c; scr_about_open(); }
static void o_again(void *c) { (void)c; scr_later(setup_again, NULL); }
static void o_restart(void *c) { (void)c; scr_restart_open(); }
static void o_reset(void *c) { (void)c; scr_reset_open(); }
static void o_notice(void *c) { (void)c; scr_notice_open(); }
static void on_back(void *c) { (void)c; scr_flow_exit(&s_flow, UI_FLOW_BACK); }

void scr_system_open(const ui_flow_t *flow)
{
    scr_flow_keep(&s_flow, flow);
    const kit_page_opts_t o = scr_flow_opts(&s_flow, on_back, NULL, NULL);
    lv_obj_t *b = kit_page_open("System", &o);
    if (!b) {
        scr_flow_exit(&s_flow, UI_FLOW_BACK);
        return;
    }
    /* By how often each is wanted. */
    kit_row_nav(b, "Restart", v_restart, o_restart, NULL);
    kit_row_nav(b, "Update", v_update, o_update, NULL);
    kit_row_nav(b, "Memory card", v_card, o_card, NULL);
    kit_row_nav(b, "About", v_about, o_about, NULL);
    kit_row_nav(b, "Reset", v_reset, o_reset, NULL);
    kit_row_nav(b, "Run setup again", v_again, o_again, NULL);
    kit_row_nav(b, "Important notice", v_notice, o_notice, NULL);
    printf("SETUP system open\n");
}
