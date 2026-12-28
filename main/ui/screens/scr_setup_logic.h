/*
 * The SETUP screens' pure logic: no LVGL, no FreeRTOS, so tests/host/test_setup.c compiles it.
 *
 *  - First run (spec D.5): which step opens at boot, which step the home "Finish setup" chip
 *    resumes, and what system.setup_step holds when the wizard ends.
 *  - Formats preselected from the chosen place's country code (ONB-7).
 *  - The running partition table against the final one of spec D.7 (SYS-2).
 *  - UTC offsets of the zone table's POSIX rules, for the time zone picker (TIME-1).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* ---- first run ---- */

/* The ten steps of D.5, as system.setup_step stores them while a step is open. */
enum {
    SETUP_STEP_WELCOME = 1,
    SETUP_STEP_NOTICE,
    SETUP_STEP_WIFI,
    SETUP_STEP_PLACE,
    SETUP_STEP_FORMATS,
    SETUP_STEP_SOURCE,
    SETUP_STEP_ALARMS,
    SETUP_STEP_PRACTICE,
    SETUP_STEP_DISPLAY,
    SETUP_STEP_DONE,
    SETUP_STEPS = SETUP_STEP_DONE,
};

/* system.setup_step values besides the steps themselves:
 *   0        never started
 *   1-10     a step is open (written on entering it, so a power cut resumes there)
 *   101-110  the wizard ended with step (value - 100) the first one left undone
 *   255      the wizard ended with nothing left undone
 * Anything else reads as 0. */
#define SETUP_FINISHED  255
#define SETUP_LEFT_BASE 100

/* Step to open at boot, 0 for none: a step that was open resumes; a unit that never started
 * and has no glucose source starts at step 1. */
int setup_boot_step(int32_t stored, bool source_configured);
/* Step the home "Finish setup" chip resumes, 0 for no chip: an interrupted step, or the first
 * step left undone. */
int setup_chip_step(int32_t stored);
/* What setup_step holds when the wizard ends; `left` has bit n set for each step n left undone. */
int32_t setup_final_value(uint16_t left);
/* The step after `step`, 0 after the last. */
int setup_next_step(int step);
/* A Skip on this step leaves it undone (Welcome and Done have nothing to skip; the notice
 * cannot be skipped). */
bool setup_skip_leaves_undone(int step);

/* ---- formats from the country (ONB-7) ---- */

typedef struct {
    bool mmol;
    bool unit_known;   /* false: leave the glucose unit as it is */
    bool h24;
    bool dmy;
    bool celsius;
} setup_formats_t;

/* The formats to preselect for an ISO 3166 alpha-2 code ("US", "de" accepted). False for an
 * empty or malformed code: nothing is preselected. */
bool setup_formats_for_country(const char *cc, setup_formats_t *out);

/* ---- partition table (D.7) ---- */

typedef struct {
    const char *label;
    uint8_t     type;      /* 0 app, 1 data */
    uint8_t     subtype;
    uint32_t    offset;
    uint32_t    size;
} setup_part_t;

extern const setup_part_t setup_part_expected[];
extern const size_t       setup_part_expected_n;

/* -1 when `found` (app and data partitions, any order) is exactly the D.7 table; otherwise the
 * index of the first expected row that is missing or differs, or setup_part_expected_n when an
 * extra partition is present. */
int setup_part_check(const setup_part_t *found, size_t n);

/* ---- time zones ---- */

/* Local time minus UTC, in seconds, under the POSIX TZ rule `posix` at UTC time t. False when the
 * rule does not parse. */
bool setup_tz_offset(const char *posix, time_t t, int32_t *out);
/* "UTC+01:00", "UTC-03:30", "UTC+00:00". */
void setup_fmt_utc_offset(int32_t offset_s, char *buf, size_t n);
/* Length of the region part of an IANA name: "Europe" in "Europe/Berlin"; the whole name when it
 * has no '/'. */
size_t setup_tz_region_len(const char *iana);
/* The place part shown on a row: "New York" for "America/New_York", "Argentina/Buenos Aires" for
 * "America/Argentina/Buenos_Aires". */
void setup_tz_city(const char *iana, char *buf, size_t n);

/* ---- country names ---- */

/* The English short name of an ISO 3166-1 alpha-2 code ("DE" -> "Germany", either case), NULL
 * for a code the table does not hold. */
const char *setup_country_name(const char *cc);
/* The table's rows, in order (the host test checks it is sorted and complete). */
size_t setup_country_count(void);
const char *setup_country_code(size_t i);

/* ---- build date ---- */

/* The app descriptor's "Nov  5 2026" and "18:43:37" as "5 Nov 2026, 18:43" (day first, 24 h) or
 * "Nov 5, 2026, 6:43 PM" (month first, 12 h); either order with either clock. A string that does not
 * parse is copied as it is. */
void setup_fmt_build_date(const char *date, const char *time, bool dmy, bool h24, char *buf, size_t n);
