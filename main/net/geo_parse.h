/*
 * The place-search replies, read as a stream with json_scan (MISTAKES 2026-10-04: a third-party
 * document is never held whole in a fixed buffer). Pure: no IDF, so the host tests feed captured
 * replies through the same code. geocoding_api.c owns the requests.
 *
 *   city search      {"results":[{"name":..,"latitude":..,"longitude":..,"country_code":..,
 *                     "timezone":..,"population":..,"country":..,"admin1":..},...]}
 *   postal lookup    {"country":..,"country abbreviation":..,"places":[{"place name":..,
 *                     "state":..,"latitude":"..","longitude":".."}]}   (coordinates as strings)
 *   zone lookup      {"timezone":..,...}
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "json_scan.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_GEOCODE_RESULTS   5    /* results kept and shown */
#define GEO_FETCH_MAX         10   /* results asked of the search, so the population sort sees big cities */
#define MAX_LOCATION_NAME_LEN 64
#define MAX_COUNTRY_NAME_LEN  32
#define MAX_TIMEZONE_NAME_LEN 64

typedef struct {
    char name[MAX_LOCATION_NAME_LEN];       /* city or locality */
    char country[MAX_COUNTRY_NAME_LEN];     /* country name */
    char country_code[3];                   /* ISO 3166-1 alpha-2, "" if the reply had none */
    char admin1[MAX_LOCATION_NAME_LEN];     /* state, province or region */
    char timezone[MAX_TIMEZONE_NAME_LEN];   /* IANA zone, "" if the reply had none */
    float latitude;
    float longitude;
    uint32_t population;
    bool valid;
} geocode_result_t;

enum { GEO_F_NAME, GEO_F_ADMIN1, GEO_F_CC, GEO_F_COUNTRY, GEO_F_TZ, GEO_F_LAT, GEO_F_LON, GEO_F_POP, GEO_FIELDS };

typedef struct {
    json_scan_t scan;
    json_pick_t picks[GEO_FETCH_MAX * GEO_FIELDS + 1];   /* the last one is "results" itself */
    char paths[GEO_FETCH_MAX * GEO_FIELDS][24];
    char val[GEO_FETCH_MAX][GEO_FIELDS][MAX_LOCATION_NAME_LEN];
} geo_search_parse_t;   /* about 7 KB: the caller puts it in PSRAM */

void geo_search_begin(geo_search_parse_t *p);
void geo_search_feed(geo_search_parse_t *p, const char *data, size_t len);
/* -1 when the reply did not parse; otherwise the number of results written to `out` (<= max),
 * largest population first, the reply's order kept between equals. No "results" array: 0. */
int geo_search_finish(geo_search_parse_t *p, geocode_result_t *out, int max);

enum { GEO_P_NAME, GEO_P_STATE, GEO_P_CC, GEO_P_COUNTRY, GEO_P_LAT, GEO_P_LON, GEO_P_FIELDS };

typedef struct {
    json_scan_t scan;
    json_pick_t picks[GEO_P_FIELDS];
    char val[GEO_P_FIELDS][MAX_LOCATION_NAME_LEN];
} geo_postal_parse_t;

void geo_postal_begin(geo_postal_parse_t *p);
void geo_postal_feed(geo_postal_parse_t *p, const char *data, size_t len);
/* true with `out` filled (no zone: the postal service has none) when the reply named a place. */
bool geo_postal_finish(geo_postal_parse_t *p, geocode_result_t *out);

typedef struct {
    json_scan_t scan;
    json_pick_t pick;
    char tz[MAX_TIMEZONE_NAME_LEN];
} geo_tz_parse_t;

void geo_tz_begin(geo_tz_parse_t *p);
void geo_tz_feed(geo_tz_parse_t *p, const char *data, size_t len);
/* true with the zone copied when the reply carried one. */
bool geo_tz_finish(geo_tz_parse_t *p, char *tz, size_t n);

/* Copy at most n-1 bytes of UTF-8 without splitting a character; always terminates. */
void geo_copy_utf8(char *dst, size_t n, const char *src);

/* Finite, |lat| <= 90 and |lon| <= 180. A result whose coordinates fail this is dropped. */
bool geo_coords_valid(float lat, float lon);

#ifdef __cplusplus
}
#endif
