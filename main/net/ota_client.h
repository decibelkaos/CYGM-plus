/*
 * The update service's HTTP, flash and hash work (core_update.c calls it from its own tasks). Real
 * build only. Every request is a GET over verified TLS (the certificate bundle), never follows a
 * redirect, and goes only to a URL that update_rules.h's upd_url_ok() accepted. The caller holds the
 * network lock for every function that touches the network (NET_LOCK_ASSERT).
 *
 * Downloads stream in 16 KB reads into a PSRAM buffer. On a read error the connection is closed and,
 * after 2 s, resumed once with "Range: bytes=<n>-"; only a 206 that names exactly that offset and the
 * same total is accepted. A second failure ends the download.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_update.h"
#include "esp_partition.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Percent 0..100 of the file in progress; called only when it changes, on the caller's task. */
typedef void (*ota_progress_fn)(uint8_t percent);

/* GET a manifest into buf (NUL-terminated). NONE with *len; MANIFEST when there was no 200 answer (no
 * connection, TLS, timeout, another status, a redirect); MANIFEST_BAD when the body filled the buffer. */
cygm_update_reason_t ota_fetch_manifest(const char *url, char *buf, size_t size, size_t *len);

/* The app image into `part` with esp_ota_begin(OTA_WITH_SEQUENTIAL_WRITES) .. esp_ota_end. The first
 * answer must be 200 with a Content-Length that fits the slot. NONE; DOWNLOAD (no answer, a bad
 * status, the reads failed after the resume); IMAGE_BAD (larger than the slot, not an app image, or
 * esp_ota_end refused it); FLASH (esp_ota_begin or a write failed); MEMORY (no PSRAM buffer). On any
 * failure the slot is left as it is: not marked for boot. */
cygm_update_reason_t ota_download_app(const char *url, const esp_partition_t *part, ota_progress_fn progress);

/* The slot's app descriptor against the running image's (upd_image_check()): NONE or IMAGE_BAD. */
cygm_update_reason_t ota_check_slot(const esp_partition_t *part);

/* SHA-256 of the first `len` bytes of the voice partition, with no look at its header. false when the
 * partition is missing or smaller than len, a read failed, or there is no PSRAM buffer. */
bool ota_voice_sha256(uint32_t len, uint8_t out[32]);

/* The voice bank: a 200 answer whose Content-Length is exactly `size`, the range erased, written in
 * 16 KB pieces, then read back and hashed against `sha`. NONE, VOICE or MEMORY. A failure after the
 * erase leaves the partition without a valid bank (spoken weather stays on until the next restart:
 * the running firmware holds its bank in PSRAM). */
cygm_update_reason_t ota_download_voice(const char *url, uint32_t size, const uint8_t sha[32], ota_progress_fn progress);

/* The bank now on the unit, for the console: "voice_bank=ok voice_bytes=628190" or
 * "voice_bank=<voice_bank_err_name> voice_bytes=0". Reads the 20-byte header only. */
void ota_voice_describe(char *out, size_t size);

#ifdef __cplusplus
}
#endif
