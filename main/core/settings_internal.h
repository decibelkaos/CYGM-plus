/*
 * The settings service's core-side entry points (spec D.1), for core_model.c, core_net.c and the
 * service itself. The UI never includes this: it uses cygm_settings.h.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_settings.h"
#include "esp_err.h"

/* core_net, once, after nvs_config_init() and before anything reads a setting: runs the schema
 * migration and fills the cache. */
void settings_boot_load(void);

/* core_tick, every pass, with neither g_engine_lock nor g_core_lock held: applies what the UI
 * staged (taking the engine lock before the core lock), writes NVS, bumps cygm_settings_seq() and
 * the snapshot seq, and wakes core_net with NET_EVT_SETTINGS (core_internal.h) for the rows the
 * network task uses. cygm_setting_set_*() wake core_tick with core_tick_wake(). */
void settings_apply_staged(void);

/* Cache reads for the core's own tasks, which may wait for the cache lock (the UI's
 * cygm_setting_get_*() may not). false for an unknown id or before settings_boot_load(). */
bool settings_cache_i(cygm_setting_id_t id, int32_t *out);
bool settings_cache_s(cygm_setting_id_t id, char *out, size_t n);

/* The NVS result of the last applied batch: ESP_OK, or the error behind the STORAGE fault. */
esp_err_t settings_last_error(void);

/* A core task, after it wrote a key behind a read-only row itself (place.name is wx_location):
 * re-read every CYGM_SF_READONLY row from NVS into the cache, bumping cygm_settings_seq() when one
 * changed. No NVS write; takes the settings store lock, so the caller must not hold g_engine_lock,
 * g_core_lock or the store lock. Does nothing before settings_boot_load(). */
void settings_reload_ro(void);
