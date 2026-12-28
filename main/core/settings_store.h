/*
 * The NVS side of the settings service (real core only): the schema migration, loading every row,
 * and writing a drained batch with one commit. Also the two hooks through which nvs_config.c tells
 * the service about rows the core writes itself (the zone and the place name after a geocode).
 */
#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "settings_schema.h"

/* Schema v1 -> v2, or finishing a v2 migration a power cut interrupted. ESP_OK when the store is
 * v2; on an error the v1 keys are all still there and the next boot tries again. */
esp_err_t settings_store_migrate(void);

/* Every row from NVS, the descriptor default where a key is absent. The alarm blobs come through
 * nvs_load_alarm_settings() / nvs_load_alarm_ext(), the loaders the engine's boot load uses, so
 * the rows read exactly what the engine runs on. */
void settings_store_load(ss_values_t *v);

/* Only the CYGM_SF_READONLY rows (each under a key of its own), the rest of v at defaults. */
void settings_store_load_ro(ss_values_t *v);

/* One open, every key the batch changed, one commit. The time set takes the zone in work and dst. */
esp_err_t settings_store_write(const ss_values_t *work, const ss_batch_t *b, bool dst);

/* Bench hook: while on, settings_store_write() fails without touching NVS. */
void settings_store_fail(bool on);

/* Held across a settings write, and by nvs_config.c across the core's own writes of settings-owned
 * keys, so neither overwrites the other with an older value. No-ops before settings_boot_load(). */
void settings_store_lock(void);
void settings_store_unlock(void);

/* nvs_config.c, after the core itself saved these: refresh the cache (no NVS write), bump the
 * settings seq. Called with settings_store_lock() held. */
void settings_note_time(const char *tz, bool hour24);
void settings_note_place_name(const char *name);

/* nvs_config.c, before the core's own write of a set that holds service-owned keys: replace the
 * caller's values with the cache's (unchanged before settings_boot_load()). Store lock held. */
void settings_owned_time(bool *hour24);
void settings_owned_weather(bool *celsius, uint8_t *minutes);
