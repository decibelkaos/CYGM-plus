/*
 * The rules behind the glucose-data screens, with no LVGL so the host suite tests them
 * (tests/host/test_netui.c): the names of the glucose services the user signs in to, the one
 * validation rule for the account field of all three, the secret's limits, and the reading line.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cygm_ops.h"

#define NETUI_ACCOUNT_MAX 63    /* Dexcom Share user name, LibreLinkUp email */
#define NETUI_URL_MAX     127   /* Nightscout address, after https:// is added */
#define NETUI_SECRET_MAX  63    /* password or token */

/* The services' own names: the user must recognise the account they sign in to. */
const char *netui_source_name(cygm_source_t s);
const char *netui_account_label(cygm_source_t s);   /* "Username", "Email", "Site address" */
const char *netui_secret_label(cygm_source_t s);    /* the secret keyboard's title */
const char *netui_source_note(cygm_source_t s);     /* the line under the form's title */
/* Keyboard limits of the account field and of the secret; a Nightscout token may be empty. */
uint16_t netui_account_max(cygm_source_t s);
void netui_secret_limits(cygm_source_t s, uint16_t *min_len, uint16_t *max_len);

typedef enum {
    NETUI_F_OK = 0,
    NETUI_F_EMPTY,
    NETUI_F_LONG,
    NETUI_F_NO_AT,      /* LibreLinkUp: not an email address */
    NETUI_F_SCHEME,     /* Nightscout: a scheme other than http:// or https://, or one typed wrong */
    NETUI_F_SPACE,      /* Nightscout or LibreLinkUp: a space inside the address */
    NETUI_F_NO_HOST,    /* Nightscout: nothing after the scheme */
    NETUI_F_CHAR,       /* a byte outside printable ASCII */
    NETUI_F_HTTP_PUBLIC,   /* Nightscout: http:// to a host outside the user's own network (url_rules.h) */
} netui_field_t;
/* The one rule for the first field of every source. Copies `in` into `out` (n bytes) with the
 * leading and trailing spaces removed; for Nightscout also adds https:// when no scheme is typed,
 * writes the scheme in lower case and removes trailing "/". out holds the result even when the
 * check fails. */
netui_field_t netui_account_check(cygm_source_t s, const char *in, char *out, size_t n);
const char *netui_field_text(cygm_source_t s, netui_field_t r);

/* "Latest reading: 112 mg/dL, 3 min ago" in the user's unit (the age from ui_age.h). */
void netui_fmt_reading(int mgdl, bool mmol, int age_s, char *buf, size_t n);
/* cygm_source_status_t.region for Dexcom Share. */
const char *netui_region_text(uint8_t region);
