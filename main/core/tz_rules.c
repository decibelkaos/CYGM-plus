/*
 * Timezone rules: the IANA-name to POSIX-TZ table, the longitude fallback, the Wi-Fi country
 * derived from the zone, and the clock arithmetic the snapshot needs. Pure C (libc time only),
 * so the host tests run it against an independent TZ implementation and tzdata.
 *
 * Ported from the shipped firmware's features/time_system.c and wifi_manager.c.
 */
#include "tz_rules.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "TZ";

// IANA name -> POSIX TZ string mapping.
//
// ESP-IDF's newlib has NO zoneinfo database, so setenv("TZ","Europe/Paris") does
// nothing useful: it needs a POSIX TZ rule string, and the geocoding API hands us
// IANA names. There are ~400 IANA zones but only a few dozen distinct POSIX rules,
// so this covers essentially every populated zone. Lookup is linear; it runs once
// per setup change.
typedef struct {
    const char *iana;
    const char *posix;
} tz_map_t;

static const tz_map_t k_tz_map[] = {
    // ---- North America ----
    {"America/New_York",      "EST5EDT,M3.2.0,M11.1.0"},
    {"America/Detroit",       "EST5EDT,M3.2.0,M11.1.0"},
    {"America/Toronto",       "EST5EDT,M3.2.0,M11.1.0"},
    {"America/Chicago",       "CST6CDT,M3.2.0,M11.1.0"},
    {"America/Winnipeg",      "<-05>5"},  // permanent daylight time from 2026 (tzdata 2026f)
    {"America/Denver",        "MST7MDT,M3.2.0,M11.1.0"},
    {"America/Edmonton",      "<-06>6"},  // permanent daylight time from 2026 (tzdata 2026f)
    {"America/Phoenix",       "MST7"},
    {"America/Los_Angeles",   "PST8PDT,M3.2.0,M11.1.0"},
    {"America/Vancouver",     "<-07>7"},  // permanent daylight time from 2026 (tzdata 2026f)
    {"America/Anchorage",     "AKST9AKDT,M3.2.0,M11.1.0"},
    {"Pacific/Honolulu",      "HST10"},
    {"America/Halifax",       "AST4ADT,M3.2.0,M11.1.0"},
    {"America/St_Johns",      "NST3:30NDT,M3.2.0,M11.1.0"},
    {"America/Mexico_City",   "CST6"},
    {"America/Tijuana",       "PST8PDT,M3.2.0,M11.1.0"},
    {"America/Chihuahua",     "CST6"},  // Mexico abolished DST in 2022
    {"America/Monterrey",     "CST6"},
    {"America/Indiana/Indianapolis", "EST5EDT,M3.2.0,M11.1.0"},
    {"America/Regina",        "CST6"},  // Saskatchewan, no DST
    // ---- Central/South America ----
    {"America/Bogota",        "COT5"},
    {"America/Lima",          "PET5"},
    {"America/Sao_Paulo",     "BRT3"},
    {"America/Argentina/Buenos_Aires", "ART3"},
    {"America/Santiago",      "CLT4CLST,M9.1.6/24,M4.1.6/24"},
    {"America/Caracas",       "VET4"},
    {"America/Panama",        "EST5"},
    {"America/Jamaica",       "EST5"},
    {"America/Cancun",        "EST5"},
    {"America/Havana",        "CST5CDT,M3.2.0/0,M11.1.0/1"},  // right again from March 2027; see test_tz.c
    {"America/Guatemala",     "CST6"},
    {"America/El_Salvador",   "CST6"},
    {"America/Tegucigalpa",   "CST6"},
    {"America/Managua",       "CST6"},
    {"America/Costa_Rica",    "CST6"},
    {"America/Belize",        "CST6"},
    {"America/Merida",        "CST6"},
    {"America/Bahia_Banderas","CST6"},
    {"America/Hermosillo",    "MST7"},
    {"America/Mazatlan",      "MST7"},
    {"America/Puerto_Rico",   "AST4"},
    {"America/Santo_Domingo", "AST4"},
    {"America/Port_of_Spain", "AST4"},
    {"America/Barbados",      "AST4"},
    {"America/Guayaquil",     "ECT5"},
    {"America/La_Paz",        "BOT4"},
    {"America/Asuncion",      "<-03>3"},  // numeric names must be quoted, or the rule is rejected
    {"America/Montevideo",    "UYT3"},
    {"America/Guyana",        "GYT4"},
    {"America/Paramaribo",    "SRT3"},
    {"America/Cayenne",       "GFT3"},
    {"America/Montreal",      "EST5EDT,M3.2.0,M11.1.0"},
    {"America/Calgary",       "<-06>6"},  // same province as Edmonton
    {"America/Whitehorse",    "MST7"},
    {"America/Moncton",       "AST4ADT,M3.2.0,M11.1.0"},
    {"America/Boise",         "MST7MDT,M3.2.0,M11.1.0"},
    {"America/Juneau",        "AKST9AKDT,M3.2.0,M11.1.0"},
    {"America/Adak",          "HST10HDT,M3.2.0,M11.1.0"},
    {"America/Kentucky/Louisville", "EST5EDT,M3.2.0,M11.1.0"},
    // ---- Europe ----
    {"Europe/London",         "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Europe/Dublin",         "GMT0IST,M3.5.0/1,M10.5.0"},
    {"Europe/Lisbon",         "WET0WEST,M3.5.0/1,M10.5.0"},
    {"Europe/Paris",          "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Berlin",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Rome",           "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Madrid",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Amsterdam",      "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Brussels",       "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Zurich",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Vienna",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Warsaw",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Stockholm",      "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Oslo",           "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Copenhagen",     "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Prague",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Budapest",       "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Athens",         "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/Helsinki",       "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/Bucharest",      "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/Kiev",           "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/Istanbul",       "TRT-3"},
    {"Europe/Moscow",         "MSK-3"},
    {"Europe/Belgrade",       "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Zagreb",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Ljubljana",      "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Sarajevo",       "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Skopje",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Podgorica",      "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Tirane",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Bratislava",     "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Luxembourg",     "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Monaco",         "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Malta",          "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Andorra",        "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/San_Marino",     "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Vatican",        "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Vaduz",          "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Gibraltar",      "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Europe/Sofia",          "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/Vilnius",        "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/Riga",           "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/Tallinn",        "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/Chisinau",       "EET-2EEST,M3.5.0/3,M10.5.0/4"},  // switches with the EU, at 01:00 UTC
    {"Europe/Kyiv",           "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Asia/Nicosia",          "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Europe/Kaliningrad",    "EET-2"},
    {"Europe/Minsk",          "MSK-3"},
    {"Europe/Simferopol",     "MSK-3"},
    {"Europe/Volgograd",      "MSK-3"},
    {"Europe/Samara",         "SAMT-4"},
    {"Europe/Astrakhan",      "<+04>-4"},
    {"Europe/Saratov",        "<+04>-4"},
    {"Europe/Ulyanovsk",      "<+04>-4"},
    {"Europe/Belfast",        "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Europe/Guernsey",       "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Europe/Jersey",         "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Europe/Isle_of_Man",    "GMT0BST,M3.5.0/1,M10.5.0"},
    {"Atlantic/Reykjavik",    "GMT0"},
    {"Atlantic/Canary",       "WET0WEST,M3.5.0/1,M10.5.0"},
    {"Atlantic/Madeira",      "WET0WEST,M3.5.0/1,M10.5.0"},
    {"Atlantic/Faroe",        "WET0WEST,M3.5.0/1,M10.5.0"},
    {"Atlantic/Azores",       "AZOT1AZOST,M3.5.0/0,M10.5.0/1"},
    {"Atlantic/Cape_Verde",   "CVT1"},
    {"Atlantic/Bermuda",      "AST4ADT,M3.2.0,M11.1.0"},
    {"Atlantic/Stanley",      "FKST3"},
    // ---- Middle East / Africa ----
    {"Asia/Jerusalem",        "IST-2IDT,M3.4.4/26,M10.5.0"},
    {"Asia/Dubai",            "GST-4"},
    {"Asia/Riyadh",           "AST-3"},
    {"Asia/Tehran",           "IRST-3:30"},
    {"Africa/Cairo",          "EET-2EEST,M4.5.5/0,M10.5.4/24"},  // Egypt reinstated DST in 2023
    {"Africa/Johannesburg",   "SAST-2"},
    {"Africa/Lagos",          "WAT-1"},
    {"Africa/Nairobi",        "EAT-3"},
    {"Africa/Casablanca",     "<+01>-1"},  // UTC+1 all year except Ramadan, which POSIX TZ cannot express
    {"Asia/Kuwait",           "AST-3"},
    {"Asia/Qatar",            "AST-3"},
    {"Asia/Bahrain",          "AST-3"},
    {"Asia/Baghdad",          "AST-3"},
    {"Asia/Amman",            "<+03>-3"},
    {"Asia/Damascus",         "<+03>-3"},
    {"Asia/Beirut",           "EET-2EEST,M3.5.0/0,M10.5.0/0"},
    {"Asia/Muscat",           "GST-4"},
    {"Asia/Yerevan",          "AMT-4"},
    {"Asia/Tbilisi",          "GET-4"},
    {"Asia/Kabul",            "AFT-4:30"},
    {"Africa/Algiers",        "CET-1"},
    {"Africa/Tunis",          "CET-1"},
    {"Africa/Tripoli",        "EET-2"},
    {"Africa/Khartoum",       "CAT-2"},
    {"Africa/Maputo",         "CAT-2"},
    {"Africa/Harare",         "CAT-2"},
    {"Africa/Lusaka",         "CAT-2"},
    {"Africa/Windhoek",       "CAT-2"},
    {"Africa/Kigali",         "CAT-2"},
    {"Africa/Addis_Ababa",    "EAT-3"},
    {"Africa/Dar_es_Salaam",  "EAT-3"},
    {"Africa/Kampala",        "EAT-3"},
    {"Africa/Mogadishu",      "EAT-3"},
    {"Africa/Accra",          "GMT0"},
    {"Africa/Dakar",          "GMT0"},
    {"Africa/Abidjan",        "GMT0"},
    {"Africa/Monrovia",       "GMT0"},
    {"Africa/Kinshasa",       "WAT-1"},
    {"Africa/Luanda",         "WAT-1"},
    {"Africa/Douala",         "WAT-1"},
    {"Indian/Mauritius",      "MUT-4"},
    {"Indian/Maldives",       "MVT-5"},
    // ---- Asia ----
    {"Asia/Karachi",          "PKT-5"},
    {"Asia/Kolkata",          "IST-5:30"},
    {"Asia/Colombo",          "IST-5:30"},
    {"Asia/Kathmandu",        "NPT-5:45"},
    {"Asia/Dhaka",            "BST-6"},
    {"Asia/Bangkok",          "ICT-7"},
    {"Asia/Jakarta",          "WIB-7"},
    {"Asia/Shanghai",         "CST-8"},
    {"Asia/Hong_Kong",        "HKT-8"},
    {"Asia/Singapore",        "SGT-8"},
    {"Asia/Taipei",           "CST-8"},
    {"Asia/Manila",           "PST-8"},
    {"Asia/Kuala_Lumpur",     "MYT-8"},
    {"Asia/Seoul",            "KST-9"},
    {"Asia/Tokyo",            "JST-9"},
    {"Asia/Ho_Chi_Minh",      "ICT-7"},
    {"Asia/Yangon",           "MMT-6:30"},
    {"Asia/Baku",             "AZT-4"},
    {"Asia/Tashkent",         "UZT-5"},
    {"Asia/Almaty",           "<+05>-5"},  // Kazakhstan moved to UTC+5 on 2024-03-01
    {"Asia/Yekaterinburg",    "YEKT-5"},
    {"Asia/Omsk",             "OMST-6"},
    {"Asia/Novosibirsk",      "NOVT-7"},
    {"Asia/Krasnoyarsk",      "KRAT-7"},
    {"Asia/Irkutsk",          "IRKT-8"},
    {"Asia/Vladivostok",      "VLAT-10"},
    {"Asia/Magadan",          "MAGT-11"},
    {"Asia/Kamchatka",        "PETT-12"},
    {"Asia/Dushanbe",         "TJT-5"},
    {"Asia/Ashgabat",         "TMT-5"},
    {"Asia/Bishkek",          "KGT-6"},
    {"Asia/Thimphu",          "BTT-6"},
    {"Asia/Phnom_Penh",       "ICT-7"},
    {"Asia/Vientiane",        "ICT-7"},
    {"Asia/Hovd",             "HOVT-7"},
    {"Asia/Ulaanbaatar",      "ULAT-8"},
    {"Asia/Macau",            "CST-8"},
    {"Asia/Brunei",           "BNT-8"},
    {"Asia/Makassar",         "WITA-8"},
    {"Asia/Pyongyang",        "KST-9"},
    {"Asia/Jayapura",         "WIT-9"},
    {"Asia/Dili",             "TLT-9"},
    // ---- Oceania ----
    {"Australia/Perth",       "AWST-8"},
    {"Australia/Adelaide",    "ACST-9:30ACDT,M10.1.0,M4.1.0/3"},
    {"Australia/Darwin",      "ACST-9:30"},
    {"Australia/Brisbane",    "AEST-10"},
    {"Australia/Sydney",      "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Australia/Melbourne",   "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Pacific/Auckland",      "NZST-12NZDT,M9.5.0,M4.1.0/3"},
    {"Pacific/Fiji",          "FJT-12"},
    {"Pacific/Guam",          "ChST-10"},
    {"Pacific/Port_Moresby",  "PGT-10"},
    {"Pacific/Guadalcanal",   "SBT-11"},
    {"Australia/Hobart",      "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Australia/Canberra",    "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Pacific/Noumea",        "NCT-11"},
    {"Pacific/Tongatapu",     "TOT-13"},
    {"Pacific/Apia",          "WSST-13"},
    {"Pacific/Tahiti",        "TAHT10"},
    {"Pacific/Majuro",        "MHT-12"},
    {"Pacific/Pago_Pago",     "SST11"},
};


static const int k_tz_count = (int)(sizeof(k_tz_map) / sizeof(k_tz_map[0]));

// Every whole-hour POSIX rule the longitude fallback can produce, indexed by
// (hours east of Greenwich + 12). A table rather than a formatted buffer, so
// concurrent callers can never see a half-written string.
static const char *const k_fallback_tz[] = {
    "LOC12",  "LOC11",  "LOC10", "LOC9",  "LOC8",  "LOC7",  "LOC6",
    "LOC5",   "LOC4",   "LOC3",  "LOC2",  "LOC1",  "LOC0",  "LOC-1",
    "LOC-2",  "LOC-3",  "LOC-4", "LOC-5", "LOC-6", "LOC-7", "LOC-8",
    "LOC-9",  "LOC-10", "LOC-11", "LOC-12", "LOC-13", "LOC-14",
};

const char *tz_posix_lookup(const char *iana)
{
    if (iana == NULL) return NULL;
    for (int i = 0; i < k_tz_count; i++) {
        if (strcmp(iana, k_tz_map[i].iana) == 0) return k_tz_map[i].posix;
    }
    return NULL;
}

int tz_table_size(void) { return k_tz_count; }
const char *tz_table_iana(int i) { return (i >= 0 && i < k_tz_count) ? k_tz_map[i].iana : NULL; }

// An unlisted zone falls back to the whole-hour offset implied by the user's
// longitude, never to a named zone from elsewhere: a silent US-Pacific fallback
// once let setup succeed with correct weather and a clock hours wrong. The
// longitude rule carries no DST, so it can sit an hour off in summer, but that
// replaces the 5-8 hour error a plain UTC fallback produces for an unmapped
// capital. Without coordinates there is nothing to derive from, so UTC stands.
const char *tz_posix_for(const char *iana, bool have_coords, float lon)
{
    if (iana == NULL || iana[0] == '\0') {
        ESP_LOGW(TAG, "Empty timezone, defaulting to UTC");
        return "GMT0";
    }
    const char *p = tz_posix_lookup(iana);
    if (p != NULL) return p;

    if (have_coords) {
        // Clamp before the cast: converting an out-of-range float to int is undefined.
        if (lon > 180.0f) lon = 180.0f;
        else if (lon < -180.0f) lon = -180.0f;
        int east = (int)((lon / 15.0f) + (lon >= 0.0f ? 0.5f : -0.5f));
        if (east > 14) east = 14;
        if (east < -12) east = -12;
        ESP_LOGW(TAG, "Timezone '%s' not in map; using UTC%+d from coordinates (no DST)", iana, east);
        return k_fallback_tz[east + 12];
    }
    ESP_LOGW(TAG, "Timezone '%s' not in map and no coordinates known, defaulting to UTC", iana);
    return "GMT0";
}

// Geocoding gives a country name, not an ISO code, so the IANA zone prefix stands in
// for the regulatory domain. Unknown regions get "01", ESP-IDF's worldwide-safe domain.
const char *tz_wifi_country(const char *iana)
{
    if (iana == NULL) return "01";
    if (strncmp(iana, "America/", 8) == 0 || strncmp(iana, "Pacific/Honolulu", 16) == 0) return "US";
    if (strncmp(iana, "Europe/", 7) == 0 || strncmp(iana, "Africa/", 7) == 0) return "DE";
    if (strncmp(iana, "Asia/Tokyo", 10) == 0) return "JP";
    if (strncmp(iana, "Australia/", 10) == 0 || strncmp(iana, "Pacific/Auckland", 16) == 0) return "AU";
    if (strncmp(iana, "Asia/", 5) == 0) return "DE";
    return "01";
}

// Days from 1970-01-01 to a proleptic-Gregorian civil date.
long tz_days_from_civil(int y, int m, int d)
{
    y -= (m <= 2);
    long era = (long)((y >= 0 ? y : y - 399) / 400);
    long yoe = (long)y - era * 400;                                   // [0, 399]
    long doy = (153L * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;       // [0, 365]
    long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;                 // [0, 146096]
    return era * 146097 + doe - 719468;
}

int tz_utc_offset_s(time_t t)
{
    struct tm lt;
    if (localtime_r(&t, &lt) == NULL) return 0;
    int64_t local_as_utc = (int64_t)tz_days_from_civil(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday) * 86400 +
                           lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
    return (int)(local_as_utc - (int64_t)t);
}

int tz_local_minute(time_t t)
{
    struct tm lt;
    if (localtime_r(&t, &lt) == NULL) return -1;
    return lt.tm_hour * 60 + lt.tm_min;
}

bool tz_time_plausible(time_t t)
{
    return t >= (time_t)1577836800;   // 2020-01-01: before this the clock was never set
}
