/*
 * Pure logic of the SETUP screens; see scr_setup_logic.h. Host-tested in tests/host/test_setup.c.
 */
#include "scr_setup_logic.h"

#include "kit_logic.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- first run ---- */

int setup_boot_step(int32_t stored, bool source_configured)
{
    if (stored >= SETUP_STEP_WELCOME && stored <= SETUP_STEPS) {
        return (int)stored;
    }
    const bool started = stored == SETUP_FINISHED || (stored > SETUP_LEFT_BASE && stored <= SETUP_LEFT_BASE + SETUP_STEPS);
    return (!started && !source_configured) ? SETUP_STEP_WELCOME : 0;
}

int setup_chip_step(int32_t stored)
{
    if (stored >= SETUP_STEP_WELCOME && stored <= SETUP_STEPS) {
        return (int)stored;
    }
    if (stored > SETUP_LEFT_BASE && stored <= SETUP_LEFT_BASE + SETUP_STEPS) {
        return (int)(stored - SETUP_LEFT_BASE);
    }
    return 0;
}

int32_t setup_final_value(uint16_t left)
{
    for (int s = SETUP_STEP_WELCOME; s <= SETUP_STEPS; s++) {
        if (left & (1u << s)) {
            return SETUP_LEFT_BASE + s;
        }
    }
    return SETUP_FINISHED;
}

int setup_next_step(int step)
{
    return (step >= SETUP_STEP_WELCOME && step < SETUP_STEPS) ? step + 1 : 0;
}

bool setup_skip_leaves_undone(int step)
{
    return step >= SETUP_STEP_WIFI && step <= SETUP_STEP_DISPLAY;
}

/* ---- formats from the country ---- */

/* The United States and the territories that follow its conventions. */
static const char k_us[][3] = {"US", "PR", "GU", "VI", "AS", "MP", "UM"};
/* Countries where mmol/L is the usual glucose unit: the common European, Commonwealth and other
 * mmol/L countries. */
static const char k_mmol[][3] = {
    "GB", "IE", "CA", "AU", "NZ", "ZA", "MT", "SE", "NO", "DK", "FI", "IS", "NL", "CH", "CZ", "SK",
    "HU", "SI", "HR", "EE", "LV", "LT", "RU", "UA", "BY", "KZ", "CN", "HK", "SG", "MY",
};

static bool in_list(const char (*list)[3], size_t n, const char cc[3])
{
    for (size_t i = 0; i < n; i++) {
        if (list[i][0] == cc[0] && list[i][1] == cc[1]) {
            return true;
        }
    }
    return false;
}

bool setup_formats_for_country(const char *cc, setup_formats_t *out)
{
    if (!cc || !out || strlen(cc) != 2) {
        return false;
    }
    char c[3];
    for (int i = 0; i < 2; i++) {
        char ch = cc[i];
        if (ch >= 'a' && ch <= 'z') {
            ch = (char)(ch - 'a' + 'A');
        }
        if (ch < 'A' || ch > 'Z') {
            return false;
        }
        c[i] = ch;
    }
    c[2] = '\0';
    memset(out, 0, sizeof(*out));
    if (in_list(k_us, sizeof(k_us) / sizeof(k_us[0]), c)) {
        out->unit_known = true;
        return true;   /* mg/dL, 12 h, month first, Fahrenheit */
    }
    /* Everywhere else the 24-hour clock, day-first dates and Celsius are the norm; the unit is
     * preselected only where mmol/L is known to be usual, and the step asks for a confirmation. */
    out->h24 = true;
    out->dmy = true;
    out->celsius = true;
    if (in_list(k_mmol, sizeof(k_mmol) / sizeof(k_mmol[0]), c)) {
        out->mmol = true;
        out->unit_known = true;
    }
    return true;
}

/* ---- partition table ---- */

const setup_part_t setup_part_expected[] = {
    {"nvs",      1, 0x02, 0x9000,   0x10000},
    {"otadata",  1, 0x00, 0x19000,  0x2000},
    {"phy_init", 1, 0x01, 0x1B000,  0x1000},
    {"ota_0",    0, 0x10, 0x20000,  0x400000},
    {"ota_1",    0, 0x11, 0x420000, 0x400000},
    {"coredump", 1, 0x03, 0x820000, 0x20000},
    {"voice",    1, 0x40, 0x840000, 0x200000},
    {"storage",  1, 0x83, 0xA40000, 0x5C0000},
};
const size_t setup_part_expected_n = sizeof(setup_part_expected) / sizeof(setup_part_expected[0]);

int setup_part_check(const setup_part_t *found, size_t n)
{
    for (size_t e = 0; e < setup_part_expected_n; e++) {
        const setup_part_t *x = &setup_part_expected[e];
        int hits = 0;
        bool same = false;
        for (size_t i = 0; i < n; i++) {
            if (found[i].label && strcmp(found[i].label, x->label) == 0) {
                hits++;
                same = found[i].type == x->type && found[i].subtype == x->subtype && found[i].offset == x->offset &&
                       found[i].size == x->size;
            }
        }
        if (hits != 1 || !same) {
            return (int)e;
        }
    }
    return n == setup_part_expected_n ? -1 : (int)setup_part_expected_n;
}

/* ---- POSIX TZ rules ---- */

typedef struct {
    char    kind;     /* 'M' month.week.day, 'J' Julian day 1-365, 'N' zero-based day 0-365 */
    int     m, w, d, n;
    int32_t time;     /* seconds after local midnight, may be negative or past 24 h */
} tz_rule_t;

static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'); }

static const char *parse_name(const char *p)
{
    if (*p == '<') {
        const char *q = strchr(p, '>');
        return q ? q + 1 : NULL;
    }
    const char *s = p;
    while (is_alpha(*p)) {
        p++;
    }
    return p - s >= 3 ? p : NULL;
}

static const char *parse_num(const char *p, int *out)
{
    if (!is_digit(*p)) {
        return NULL;
    }
    int v = 0;
    while (is_digit(*p) && v < 100000) {
        v = v * 10 + (*p++ - '0');
    }
    *out = v;
    return p;
}

/* [+-]hh[:mm[:ss]] in seconds, the sign as written. */
static const char *parse_hms(const char *p, int32_t *out)
{
    int sign = 1;
    if (*p == '+' || *p == '-') {
        sign = *p == '-' ? -1 : 1;
        p++;
    }
    int h = 0, m = 0, s = 0;
    if (!(p = parse_num(p, &h))) {
        return NULL;
    }
    if (*p == ':') {
        if (!(p = parse_num(p + 1, &m))) {
            return NULL;
        }
        if (*p == ':' && !(p = parse_num(p + 1, &s))) {
            return NULL;
        }
    }
    *out = sign * (h * 3600 + m * 60 + s);
    return p;
}

static const char *parse_rule(const char *p, tz_rule_t *r)
{
    memset(r, 0, sizeof(*r));
    r->time = 2 * 3600;
    if (*p == 'M') {
        r->kind = 'M';
        if (!(p = parse_num(p + 1, &r->m)) || *p != '.' || !(p = parse_num(p + 1, &r->w)) || *p != '.' ||
            !(p = parse_num(p + 1, &r->d))) {
            return NULL;
        }
        if (r->m < 1 || r->m > 12 || r->w < 1 || r->w > 5 || r->d > 6) {
            return NULL;
        }
    } else if (*p == 'J') {
        r->kind = 'J';
        if (!(p = parse_num(p + 1, &r->n)) || r->n < 1 || r->n > 365) {
            return NULL;
        }
    } else {
        r->kind = 'N';
        if (!(p = parse_num(p, &r->n)) || r->n > 365) {
            return NULL;
        }
    }
    if (*p == '/' && !(p = parse_hms(p + 1, &r->time))) {
        return NULL;
    }
    return p;
}

static bool leap(long y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static int month_days(long y, int m)
{
    static const int k[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return k[m - 1] + (m == 2 && leap(y));
}

/* Days since 1970-01-01 of a civil date (proleptic Gregorian). */
static long days_from_civil(long y, int m, int d)
{
    y -= m <= 2;
    const long era = (y >= 0 ? y : y - 399) / 400;
    const long yoe = y - era * 400;
    const long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static long year_of_days(long z)
{
    z += 719468;
    const long era = (z >= 0 ? z : z - 146096) / 146097;
    const long doe = z - era * 146097;
    const long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long mp = (5 * doy + 2) / 153;
    const long m = mp < 10 ? mp + 3 : mp - 9;
    return yoe + era * 400 + (m <= 2);
}

static long floor_div(long a, long b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/* Local midnight of the rule's day in year y, as days since the epoch. */
static long rule_day(const tz_rule_t *r, long y)
{
    const long jan1 = days_from_civil(y, 1, 1);
    if (r->kind == 'J') {
        return jan1 + r->n - 1 + (leap(y) && r->n >= 60);
    }
    if (r->kind == 'N') {
        return jan1 + r->n;
    }
    const long first = days_from_civil(y, r->m, 1);
    const int wd = (int)(((first % 7) + 7 + 4) % 7);   /* 1970-01-01 was a Thursday */
    int day = 1 + (r->d - wd + 7) % 7 + (r->w - 1) * 7;
    while (day > month_days(y, r->m)) {
        day -= 7;
    }
    return first + day - 1;
}

bool setup_tz_offset(const char *posix, time_t t, int32_t *out)
{
    if (!posix || !out) {
        return false;
    }
    const char *p = parse_name(posix);
    int32_t v;
    if (!p || !(p = parse_hms(p, &v))) {
        return false;
    }
    const int32_t std_off = -v;
    if (*p == '\0') {
        *out = std_off;
        return true;
    }
    if (!(p = parse_name(p))) {
        return false;
    }
    int32_t dst_off = std_off + 3600;
    if (*p && *p != ',') {
        if (!(p = parse_hms(p, &v))) {
            return false;
        }
        dst_off = -v;
    }
    tz_rule_t r0, r1;
    if (*p == '\0') {
        /* No rule given: the POSIX default this C library uses (the US rules). */
        parse_rule("M3.2.0", &r0);
        parse_rule("M11.1.0", &r1);
    } else {
        if (*p != ',' || !(p = parse_rule(p + 1, &r0)) || *p != ',' || !(p = parse_rule(p + 1, &r1)) || *p) {
            return false;
        }
    }
    const long y = year_of_days(floor_div((long)t + std_off, 86400));
    const long long start = (long long)rule_day(&r0, y) * 86400 + r0.time - std_off;
    const long long end = (long long)rule_day(&r1, y) * 86400 + r1.time - dst_off;
    const long long tt = (long long)t;
    const bool dst = start < end ? (tt >= start && tt < end) : !(tt >= end && tt < start);
    *out = dst ? dst_off : std_off;
    return true;
}

void setup_fmt_utc_offset(int32_t offset_s, char *buf, size_t n)
{
    const char sign = offset_s < 0 ? '-' : '+';
    const long a = labs((long)offset_s) / 60;
    snprintf(buf, n, "UTC%c%02ld:%02ld", sign, a / 60, a % 60);
}

size_t setup_tz_region_len(const char *iana)
{
    if (!iana) {
        return 0;
    }
    const char *s = strchr(iana, '/');
    return s ? (size_t)(s - iana) : strlen(iana);
}

void setup_tz_city(const char *iana, char *buf, size_t n)
{
    if (!buf || n == 0) {
        return;
    }
    buf[0] = '\0';
    if (!iana) {
        return;
    }
    const char *s = strchr(iana, '/');
    snprintf(buf, n, "%s", s ? s + 1 : iana);
    for (char *c = buf; *c; c++) {
        if (*c == '_') {
            *c = ' ';
        }
    }
}

/* ---- country names ---- */

/* ISO 3166-1 alpha-2, sorted by code (setup_country_name() searches by halves). */
static const struct {
    char cc[3];
    const char *name;
} k_countries[] = {
    {"AD", "Andorra"}, {"AE", "United Arab Emirates"}, {"AF", "Afghanistan"}, {"AG", "Antigua and Barbuda"},
    {"AI", "Anguilla"}, {"AL", "Albania"}, {"AM", "Armenia"}, {"AO", "Angola"}, {"AQ", "Antarctica"},
    {"AR", "Argentina"}, {"AS", "American Samoa"}, {"AT", "Austria"}, {"AU", "Australia"}, {"AW", "Aruba"},
    {"AX", "Aland Islands"}, {"AZ", "Azerbaijan"}, {"BA", "Bosnia and Herzegovina"}, {"BB", "Barbados"},
    {"BD", "Bangladesh"}, {"BE", "Belgium"}, {"BF", "Burkina Faso"}, {"BG", "Bulgaria"}, {"BH", "Bahrain"},
    {"BI", "Burundi"}, {"BJ", "Benin"}, {"BL", "Saint Barthelemy"}, {"BM", "Bermuda"}, {"BN", "Brunei"},
    {"BO", "Bolivia"}, {"BQ", "Caribbean Netherlands"}, {"BR", "Brazil"}, {"BS", "Bahamas"}, {"BT", "Bhutan"},
    {"BW", "Botswana"}, {"BY", "Belarus"}, {"BZ", "Belize"}, {"CA", "Canada"}, {"CC", "Cocos Islands"},
    {"CD", "DR Congo"}, {"CF", "Central African Republic"}, {"CG", "Congo"}, {"CH", "Switzerland"},
    {"CI", "Cote d'Ivoire"}, {"CK", "Cook Islands"}, {"CL", "Chile"}, {"CM", "Cameroon"}, {"CN", "China"},
    {"CO", "Colombia"}, {"CR", "Costa Rica"}, {"CU", "Cuba"}, {"CV", "Cabo Verde"}, {"CW", "Curacao"},
    {"CX", "Christmas Island"}, {"CY", "Cyprus"}, {"CZ", "Czechia"}, {"DE", "Germany"}, {"DJ", "Djibouti"},
    {"DK", "Denmark"}, {"DM", "Dominica"}, {"DO", "Dominican Republic"}, {"DZ", "Algeria"}, {"EC", "Ecuador"},
    {"EE", "Estonia"}, {"EG", "Egypt"}, {"EH", "Western Sahara"}, {"ER", "Eritrea"}, {"ES", "Spain"},
    {"ET", "Ethiopia"}, {"FI", "Finland"}, {"FJ", "Fiji"}, {"FK", "Falkland Islands"}, {"FM", "Micronesia"},
    {"FO", "Faroe Islands"}, {"FR", "France"}, {"GA", "Gabon"}, {"GB", "United Kingdom"}, {"GD", "Grenada"},
    {"GE", "Georgia"}, {"GF", "French Guiana"}, {"GG", "Guernsey"}, {"GH", "Ghana"}, {"GI", "Gibraltar"},
    {"GL", "Greenland"}, {"GM", "Gambia"}, {"GN", "Guinea"}, {"GP", "Guadeloupe"}, {"GQ", "Equatorial Guinea"},
    {"GR", "Greece"}, {"GT", "Guatemala"}, {"GU", "Guam"}, {"GW", "Guinea-Bissau"}, {"GY", "Guyana"},
    {"HK", "Hong Kong"}, {"HN", "Honduras"}, {"HR", "Croatia"}, {"HT", "Haiti"}, {"HU", "Hungary"},
    {"ID", "Indonesia"}, {"IE", "Ireland"}, {"IL", "Israel"}, {"IM", "Isle of Man"}, {"IN", "India"},
    {"IO", "British Indian Ocean Territory"}, {"IQ", "Iraq"}, {"IR", "Iran"}, {"IS", "Iceland"}, {"IT", "Italy"},
    {"JE", "Jersey"}, {"JM", "Jamaica"}, {"JO", "Jordan"}, {"JP", "Japan"}, {"KE", "Kenya"}, {"KG", "Kyrgyzstan"},
    {"KH", "Cambodia"}, {"KI", "Kiribati"}, {"KM", "Comoros"}, {"KN", "Saint Kitts and Nevis"},
    {"KP", "North Korea"}, {"KR", "South Korea"}, {"KW", "Kuwait"}, {"KY", "Cayman Islands"},
    {"KZ", "Kazakhstan"}, {"LA", "Laos"}, {"LB", "Lebanon"}, {"LC", "Saint Lucia"}, {"LI", "Liechtenstein"},
    {"LK", "Sri Lanka"}, {"LR", "Liberia"}, {"LS", "Lesotho"}, {"LT", "Lithuania"}, {"LU", "Luxembourg"},
    {"LV", "Latvia"}, {"LY", "Libya"}, {"MA", "Morocco"}, {"MC", "Monaco"}, {"MD", "Moldova"},
    {"ME", "Montenegro"}, {"MF", "Saint Martin"}, {"MG", "Madagascar"}, {"MH", "Marshall Islands"},
    {"MK", "North Macedonia"}, {"ML", "Mali"}, {"MM", "Myanmar"}, {"MN", "Mongolia"}, {"MO", "Macao"},
    {"MP", "Northern Mariana Islands"}, {"MQ", "Martinique"}, {"MR", "Mauritania"}, {"MS", "Montserrat"},
    {"MT", "Malta"}, {"MU", "Mauritius"}, {"MV", "Maldives"}, {"MW", "Malawi"}, {"MX", "Mexico"},
    {"MY", "Malaysia"}, {"MZ", "Mozambique"}, {"NA", "Namibia"}, {"NC", "New Caledonia"}, {"NE", "Niger"},
    {"NF", "Norfolk Island"}, {"NG", "Nigeria"}, {"NI", "Nicaragua"}, {"NL", "Netherlands"}, {"NO", "Norway"},
    {"NP", "Nepal"}, {"NR", "Nauru"}, {"NU", "Niue"}, {"NZ", "New Zealand"}, {"OM", "Oman"}, {"PA", "Panama"},
    {"PE", "Peru"}, {"PF", "French Polynesia"}, {"PG", "Papua New Guinea"}, {"PH", "Philippines"},
    {"PK", "Pakistan"}, {"PL", "Poland"}, {"PM", "Saint Pierre and Miquelon"}, {"PN", "Pitcairn Islands"},
    {"PR", "Puerto Rico"}, {"PS", "Palestine"}, {"PT", "Portugal"}, {"PW", "Palau"}, {"PY", "Paraguay"},
    {"QA", "Qatar"}, {"RE", "Reunion"}, {"RO", "Romania"}, {"RS", "Serbia"}, {"RU", "Russia"}, {"RW", "Rwanda"},
    {"SA", "Saudi Arabia"}, {"SB", "Solomon Islands"}, {"SC", "Seychelles"}, {"SD", "Sudan"}, {"SE", "Sweden"},
    {"SG", "Singapore"}, {"SH", "Saint Helena"}, {"SI", "Slovenia"}, {"SJ", "Svalbard and Jan Mayen"},
    {"SK", "Slovakia"}, {"SL", "Sierra Leone"}, {"SM", "San Marino"}, {"SN", "Senegal"}, {"SO", "Somalia"},
    {"SR", "Suriname"}, {"SS", "South Sudan"}, {"ST", "Sao Tome and Principe"}, {"SV", "El Salvador"},
    {"SX", "Sint Maarten"}, {"SY", "Syria"}, {"SZ", "Eswatini"}, {"TC", "Turks and Caicos Islands"},
    {"TD", "Chad"}, {"TF", "French Southern Territories"}, {"TG", "Togo"}, {"TH", "Thailand"},
    {"TJ", "Tajikistan"}, {"TK", "Tokelau"}, {"TL", "Timor-Leste"}, {"TM", "Turkmenistan"}, {"TN", "Tunisia"},
    {"TO", "Tonga"}, {"TR", "Turkey"}, {"TT", "Trinidad and Tobago"}, {"TV", "Tuvalu"}, {"TW", "Taiwan"},
    {"TZ", "Tanzania"}, {"UA", "Ukraine"}, {"UG", "Uganda"}, {"UM", "US Minor Outlying Islands"},
    {"US", "United States"}, {"UY", "Uruguay"}, {"UZ", "Uzbekistan"}, {"VA", "Vatican City"},
    {"VC", "Saint Vincent and the Grenadines"}, {"VE", "Venezuela"}, {"VG", "British Virgin Islands"},
    {"VI", "US Virgin Islands"}, {"VN", "Vietnam"}, {"VU", "Vanuatu"}, {"WF", "Wallis and Futuna"},
    {"WS", "Samoa"}, {"XK", "Kosovo"}, {"YE", "Yemen"}, {"YT", "Mayotte"}, {"ZA", "South Africa"},
    {"ZM", "Zambia"}, {"ZW", "Zimbabwe"},
};

const char *setup_country_name(const char *cc)
{
    if (!cc || strlen(cc) != 2) {
        return NULL;
    }
    char k[3] = {cc[0], cc[1], '\0'};
    for (int i = 0; i < 2; i++) {
        if (k[i] >= 'a' && k[i] <= 'z') {
            k[i] = (char)(k[i] - 'a' + 'A');
        }
    }
    size_t lo = 0, hi = sizeof(k_countries) / sizeof(k_countries[0]);
    while (lo < hi) {
        const size_t mid = (lo + hi) / 2;
        const int c = strcmp(k_countries[mid].cc, k);
        if (c == 0) {
            return k_countries[mid].name;
        }
        if (c < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return NULL;
}

size_t setup_country_count(void) { return sizeof(k_countries) / sizeof(k_countries[0]); }
const char *setup_country_code(size_t i) { return i < setup_country_count() ? k_countries[i].cc : NULL; }

/* ---- build date ---- */

void setup_fmt_build_date(const char *date, const char *time, bool dmy, bool h24, char *buf, size_t n)
{
    char mon[4] = "";
    int day = 0, year = 0, hh = 0, mm = 0;
    if (!date || !time || sscanf(date, "%3s %d %d", mon, &day, &year) != 3 || sscanf(time, "%d:%d", &hh, &mm) != 2 ||
        day < 1 || day > 31 || hh < 0 || hh > 23 || mm < 0 || mm > 59) {
        snprintf(buf, n, "%s %s", date ? date : "", time ? time : "");
        return;
    }
    char clock[16];
    kit_fmt_minutes(hh * 60 + mm, h24, clock, sizeof(clock));
    if (dmy) {
        snprintf(buf, n, "%d %s %d, %s", day, mon, year, clock);
    } else {
        snprintf(buf, n, "%s %d, %d, %s", mon, day, year, clock);
    }
}
