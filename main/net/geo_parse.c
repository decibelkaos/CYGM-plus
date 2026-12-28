/* Place-search reply parsers: see geo_parse.h. */
#include "geo_parse.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const k_search_field[GEO_FIELDS] = {
    "name", "admin1", "country_code", "country", "timezone", "latitude", "longitude", "population",
};

bool geo_coords_valid(float lat, float lon)
{
    return isfinite(lat) && isfinite(lon) && fabsf(lat) <= 90.0f && fabsf(lon) <= 180.0f;
}

/* Both coordinates as whole numbers of text (nothing before or after) and a place on the globe. */
static bool coords_text(const char *lat_s, const char *lon_s)
{
    char *end_lat, *end_lon;
    float lat = strtof(lat_s, &end_lat), lon = strtof(lon_s, &end_lon);
    return end_lat != lat_s && *end_lat == '\0' && end_lon != lon_s && *end_lon == '\0' && geo_coords_valid(lat, lon);
}

void geo_copy_utf8(char *dst, size_t n, const char *src)
{
    if (dst == NULL || n == 0) return;
    size_t len = src ? strlen(src) : 0;
    if (len > n - 1) {
        len = n - 1;
        // Back off continuation bytes, then the lead byte whose sequence no longer fits.
        while (len > 0 && ((unsigned char)src[len] & 0xC0) == 0x80) len--;
    }
    if (len) memcpy(dst, src, len);
    dst[len] = '\0';
}

static bool picked(const json_pick_t *p, json_scan_type_t type)
{
    return p->type == type && !p->truncated;
}

/* ---------------- city search ---------------- */

void geo_search_begin(geo_search_parse_t *p)
{
    for (int r = 0; r < GEO_FETCH_MAX; r++) {
        for (int f = 0; f < GEO_FIELDS; f++) {
            int i = r * GEO_FIELDS + f;
            snprintf(p->paths[i], sizeof(p->paths[i]), "results[%d].%s", r, k_search_field[f]);
            p->picks[i].path = p->paths[i];
            p->picks[i].out = p->val[r][f];
            p->picks[i].out_size = sizeof(p->val[r][f]);
        }
    }
    json_pick_t *all = &p->picks[GEO_FETCH_MAX * GEO_FIELDS];
    all->path = "results";
    all->out = NULL;
    all->out_size = 0;
    json_scan_init(&p->scan, p->picks, GEO_FETCH_MAX * GEO_FIELDS + 1);
}

void geo_search_feed(geo_search_parse_t *p, const char *data, size_t len)
{
    json_scan_feed(&p->scan, data, len);
}

int geo_search_finish(geo_search_parse_t *p, geocode_result_t *out, int max)
{
    if (!json_scan_complete(&p->scan)) return -1;
    if (p->picks[GEO_FETCH_MAX * GEO_FIELDS].type != JSON_SCAN_CONTAINER) return 0;
    if (max > MAX_GEOCODE_RESULTS) max = MAX_GEOCODE_RESULTS;

    // Usable rows with their population; the rows themselves stay in the parser.
    int row[GEO_FETCH_MAX];
    uint32_t pop[GEO_FETCH_MAX];
    int n = 0;
    for (int r = 0; r < GEO_FETCH_MAX; r++) {
        const json_pick_t *f = &p->picks[r * GEO_FIELDS];
        if (!picked(&f[GEO_F_NAME], JSON_SCAN_STRING) || p->val[r][GEO_F_NAME][0] == '\0' ||
            !picked(&f[GEO_F_LAT], JSON_SCAN_NUMBER) || !picked(&f[GEO_F_LON], JSON_SCAN_NUMBER) ||
            !coords_text(p->val[r][GEO_F_LAT], p->val[r][GEO_F_LON])) {
            continue;
        }
        uint32_t v = 0;
        if (picked(&f[GEO_F_POP], JSON_SCAN_NUMBER)) {
            double d = strtod(p->val[r][GEO_F_POP], NULL);
            v = (d > 0 && d < 4.0e9) ? (uint32_t)d : 0;
        }
        // The service ranks by feature type, which puts county seats ahead of far larger
        // cities: largest population first, the reply's order kept between equals.
        int j = n++;
        while (j > 0 && pop[j - 1] < v) {
            row[j] = row[j - 1];
            pop[j] = pop[j - 1];
            j--;
        }
        row[j] = r;
        pop[j] = v;
    }

    int k = n < max ? n : max;
    for (int i = 0; i < k; i++) {
        int r = row[i];
        const json_pick_t *f = &p->picks[r * GEO_FIELDS];
        geocode_result_t *g = &out[i];
        memset(g, 0, sizeof(*g));
        geo_copy_utf8(g->name, sizeof(g->name), p->val[r][GEO_F_NAME]);
        if (picked(&f[GEO_F_ADMIN1], JSON_SCAN_STRING)) geo_copy_utf8(g->admin1, sizeof(g->admin1), p->val[r][GEO_F_ADMIN1]);
        if (picked(&f[GEO_F_COUNTRY], JSON_SCAN_STRING)) {
            geo_copy_utf8(g->country, sizeof(g->country), p->val[r][GEO_F_COUNTRY]);
        }
        if (picked(&f[GEO_F_CC], JSON_SCAN_STRING) && strlen(p->val[r][GEO_F_CC]) == 2) {
            memcpy(g->country_code, p->val[r][GEO_F_CC], 3);
        }
        if (picked(&f[GEO_F_TZ], JSON_SCAN_STRING)) {
            geo_copy_utf8(g->timezone, sizeof(g->timezone), p->val[r][GEO_F_TZ]);
        }
        g->latitude = strtof(p->val[r][GEO_F_LAT], NULL);
        g->longitude = strtof(p->val[r][GEO_F_LON], NULL);
        g->population = pop[i];
        g->valid = true;
    }
    return k;
}

/* ---------------- postal lookup ---------------- */

static const char *const k_postal_path[GEO_P_FIELDS] = {
    "places[0].place name", "places[0].state", "country abbreviation", "country",
    "places[0].latitude", "places[0].longitude",
};

void geo_postal_begin(geo_postal_parse_t *p)
{
    for (int f = 0; f < GEO_P_FIELDS; f++) {
        p->picks[f].path = k_postal_path[f];
        p->picks[f].out = p->val[f];
        p->picks[f].out_size = sizeof(p->val[f]);
    }
    json_scan_init(&p->scan, p->picks, GEO_P_FIELDS);
}

void geo_postal_feed(geo_postal_parse_t *p, const char *data, size_t len)
{
    json_scan_feed(&p->scan, data, len);
}

bool geo_postal_finish(geo_postal_parse_t *p, geocode_result_t *out)
{
    if (!json_scan_complete(&p->scan)) return false;
    const json_pick_t *f = p->picks;
    if (!picked(&f[GEO_P_NAME], JSON_SCAN_STRING) || p->val[GEO_P_NAME][0] == '\0' ||
        !picked(&f[GEO_P_LAT], JSON_SCAN_STRING) || !picked(&f[GEO_P_LON], JSON_SCAN_STRING) ||
        !coords_text(p->val[GEO_P_LAT], p->val[GEO_P_LON])) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    // Some localities carry a long qualifier in parentheses; the place is what comes before it.
    char *paren = strstr(p->val[GEO_P_NAME], " (");
    if (paren) *paren = '\0';
    geo_copy_utf8(out->name, sizeof(out->name), p->val[GEO_P_NAME]);
    if (picked(&f[GEO_P_STATE], JSON_SCAN_STRING)) geo_copy_utf8(out->admin1, sizeof(out->admin1), p->val[GEO_P_STATE]);
    if (picked(&f[GEO_P_COUNTRY], JSON_SCAN_STRING)) {
        geo_copy_utf8(out->country, sizeof(out->country), p->val[GEO_P_COUNTRY]);
    }
    if (picked(&f[GEO_P_CC], JSON_SCAN_STRING) && strlen(p->val[GEO_P_CC]) == 2) {
        memcpy(out->country_code, p->val[GEO_P_CC], 3);
    }
    out->latitude = strtof(p->val[GEO_P_LAT], NULL);
    out->longitude = strtof(p->val[GEO_P_LON], NULL);
    out->valid = true;
    return true;
}

/* ---------------- zone lookup ---------------- */

void geo_tz_begin(geo_tz_parse_t *p)
{
    p->pick.path = "timezone";
    p->pick.out = p->tz;
    p->pick.out_size = sizeof(p->tz);
    json_scan_init(&p->scan, &p->pick, 1);
}

void geo_tz_feed(geo_tz_parse_t *p, const char *data, size_t len)
{
    json_scan_feed(&p->scan, data, len);
}

bool geo_tz_finish(geo_tz_parse_t *p, char *tz, size_t n)
{
    if (!json_scan_complete(&p->scan) || !picked(&p->pick, JSON_SCAN_STRING) || p->tz[0] == '\0') return false;
    geo_copy_utf8(tz, n, p->tz);
    return true;
}
