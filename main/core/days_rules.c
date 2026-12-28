/* Past days: the rules (days_rules.h). Pure C: the host suite compiles this file. */
#include "days_rules.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DAY_S 86400

/* ---------------- dates ---------------- */

static bool leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

static int month_days(int y, int m)
{
    static const int k[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && leap(y) ? 29 : k[m - 1];
}

void days_split(int32_t ymd, int *y, int *m, int *d)
{
    *y = (int)(ymd / 10000);
    *m = (int)(ymd / 100 % 100);
    *d = (int)(ymd % 100);
}

bool days_valid(int32_t ymd)
{
    int y, m, d;
    days_split(ymd, &y, &m, &d);
    return ymd > 0 && y >= 2000 && y <= 2099 && m >= 1 && m <= 12 && d >= 1 && d <= month_days(y, m);
}

int32_t days_make(int y, int m, int d)
{
    if (y < 2000 || y > 2099 || m < 1 || m > 12 || d < 1 || d > month_days(y, m)) {
        return 0;
    }
    return (int32_t)(y * 10000 + m * 100 + d);
}

/* Days from 1970-01-01 to a civil date and back (H. Hinnant's algorithms, proleptic Gregorian). */
long days_number(int32_t ymd)
{
    int y, m, d;
    days_split(ymd, &y, &m, &d);
    y -= m <= 2;
    const long era = (long)((y >= 0 ? y : y - 399) / 400);
    const long yoe = (long)y - era * 400;
    const long doy = (153L * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const long doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

int32_t days_from_number(long n)
{
    n += 719468;
    const long era = (n >= 0 ? n : n - 146096) / 146097;
    const long doe = n - era * 146097;
    const long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const long mp = (5 * doy + 2) / 153;
    const int d = (int)(doy - (153 * mp + 2) / 5 + 1);
    const int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    const int y = (int)(yoe + era * 400 + (m <= 2));
    return days_make(y, m, d);
}

int32_t days_add(int32_t ymd, int n)
{
    return days_valid(ymd) ? days_from_number(days_number(ymd) + n) : 0;
}

int days_weekday(int32_t ymd)
{
    const long w = (days_number(ymd) + 4) % 7;   /* 1970-01-01 was a Thursday */
    return (int)(w < 0 ? w + 7 : w);
}

bool days_file_name(int32_t ymd, char *out)
{
    if (!days_valid(ymd)) {
        return false;
    }
    int y, m, d;
    days_split(ymd, &y, &m, &d);
    const int v[3] = {y % 100, m, d};
    out[0] = 'G';
    for (int i = 0; i < 3; i++) {
        out[1 + 2 * i] = (char)('0' + v[i] / 10);
        out[2 + 2 * i] = (char)('0' + v[i] % 10);
    }
    memcpy(out + 7, ".CSV", 5);
    return true;
}

static int upper(int c) { return c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c; }

int32_t days_from_file_name(const char *name)
{
    if (name == NULL || strlen(name) != 11 || upper(name[0]) != 'G' || name[7] != '.' || upper(name[8]) != 'C' ||
        upper(name[9]) != 'S' || upper(name[10]) != 'V') {
        return 0;
    }
    int v[6];
    for (int i = 0; i < 6; i++) {
        if (name[1 + i] < '0' || name[1 + i] > '9') {
            return 0;
        }
        v[i] = name[1 + i] - '0';
    }
    return days_make(2000 + v[0] * 10 + v[1], v[2] * 10 + v[3], v[4] * 10 + v[5]);
}

void days_words(int32_t ymd, int32_t today, char *out, size_t n)
{
    static const char *const k_wd[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    static const char *const k_mon[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                          "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
    if (n == 0) {
        return;
    }
    if (!days_valid(ymd)) {
        snprintf(out, n, "--");
        return;
    }
    if (ymd == today) {
        snprintf(out, n, "Today");
        return;
    }
    if (ymd == days_add(today, -1)) {
        snprintf(out, n, "Yesterday");
        return;
    }
    int y, m, d;
    days_split(ymd, &y, &m, &d);
    if (y == (int)(today / 10000)) {
        snprintf(out, n, "%s %d %s", k_wd[days_weekday(ymd)], d, k_mon[m - 1]);
    } else {
        snprintf(out, n, "%s %d %s %d", k_wd[days_weekday(ymd)], d, k_mon[m - 1], y);
    }
}

/* ---------------- local days ---------------- */

int64_t days_local_midnight(int32_t ymd) { return (int64_t)days_number(ymd) * DAY_S; }

time_t days_local_to_utc(int64_t local, days_offset_fn off)
{
    /* The offsets a day either side give the candidates: a clock change happens at most once in two days.
     * When both are exact the hour is repeated and the earlier wins. When neither is, `local` was skipped,
     * and between the two local time only moves forward, so the first instant past it is found by halving. */
    const int oa = off((time_t)(local - DAY_S)), ob = off((time_t)(local + DAY_S));
    const int64_t ca = local - oa, cb = local - ob;
    const bool a_ok = ca + off((time_t)ca) == local, b_ok = cb + off((time_t)cb) == local;
    if (a_ok || b_ok) {
        return (time_t)(a_ok && b_ok ? (ca < cb ? ca : cb) : a_ok ? ca : cb);
    }
    int64_t lo = ca < cb ? ca : cb, hi = ca < cb ? cb : ca;
    while (lo < hi) {
        const int64_t mid = lo + (hi - lo) / 2;
        if (mid + off((time_t)mid) >= local) {
            hi = mid;
        } else {
            lo = mid + 1;
        }
    }
    return (time_t)lo;
}

void days_bounds(int32_t ymd, days_offset_fn off, time_t *start, time_t *end)
{
    const int64_t m = days_local_midnight(ymd);
    *start = days_local_to_utc(m, off);
    *end = days_local_to_utc(m + DAY_S, off);
}

int32_t days_of(time_t t, days_offset_fn off)
{
    const int64_t local = (int64_t)t + off(t);
    const int64_t n = local >= 0 ? local / DAY_S : -((-local + DAY_S - 1) / DAY_S);
    return days_from_number((long)n);
}

/* ---------------- the source ---------------- */

days_from_t days_source(time_t start, bool today, time_t ring_oldest, bool card_mounted)
{
    if (today || !card_mounted || (ring_oldest != 0 && ring_oldest <= start)) {
        return DAYS_FROM_MEMORY;
    }
    return DAYS_FROM_CARD;
}

/* ---------------- the list ---------------- */

static int newest_first(const void *a, const void *b)
{
    const int32_t x = *(const int32_t *)a, y = *(const int32_t *)b;
    return x > y ? -1 : x < y ? 1 : 0;
}

size_t days_list_merge(int32_t *ring, size_t nr, int32_t *card, size_t nc, int32_t today, int32_t *out, size_t max)
{
    if (nr > 1) {
        qsort(ring, nr, sizeof(*ring), newest_first);
    }
    if (nc > 1) {
        qsort(card, nc, sizeof(*card), newest_first);
    }
    size_t i = 0, j = 0, n = 0;
    int32_t last = 0;
    while ((i < nr || j < nc) && n < max) {
        const int32_t v = (j >= nc || (i < nr && ring[i] >= card[j])) ? ring[i++] : card[j++];
        if (v == last || v > today || !days_valid(v)) {
            continue;
        }
        out[n++] = v;
        last = v;
    }
    return n;
}

/* ---------------- a day file ---------------- */

/* Digits only, an optional leading minus, at most `digits` of them. */
static bool parse_num(const char *s, size_t len, int digits, long long *out)
{
    bool neg = false;
    if (len && *s == '-') {
        neg = true;
        s++;
        len--;
    }
    if (len == 0 || len > (size_t)digits) {
        return false;
    }
    long long v = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return false;
        }
        v = v * 10 + (s[i] - '0');
    }
    *out = neg ? -v : v;
    return true;
}

/* "YYYY-MM-DD HH:MM:SS" as seconds counted as if the local time were UTC. */
static bool parse_local(const char *s, size_t len, int64_t *local)
{
    static const char k_shape[] = "dddd-dd-dd dd:dd:dd";
    if (len != sizeof(k_shape) - 1) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        const bool digit = s[i] >= '0' && s[i] <= '9';
        if (k_shape[i] == 'd' ? !digit : s[i] != k_shape[i]) {
            return false;
        }
    }
#define N2(i) ((s[i] - '0') * 10 + (s[(i) + 1] - '0'))
    const int y = N2(0) * 100 + N2(2), mo = N2(5), d = N2(8), h = N2(11), mi = N2(14), se = N2(17);
#undef N2
    const int32_t ymd = days_make(y, mo, d);
    if (!ymd || h > 23 || mi > 59 || se > 59) {
        return false;
    }
    *local = days_local_midnight(ymd) + h * 3600 + mi * 60 + se;
    return true;
}

days_row_t days_parse_row(const char *line, size_t len, time_t start, time_t end, days_offset_fn off, time_t *t,
                          int *mgdl)
{
    if (len && line[len - 1] == '\r') {
        len--;
    }
    if (len >= 5 && memcmp(line, "time,", 5) == 0) {
        return DAYS_ROW_HEADER;
    }
    const char *col[4] = {0};
    size_t cl[4] = {0};
    int cols = 0;
    size_t from = 0;
    for (size_t i = 0; i <= len; i++) {
        if (i == len || line[i] == ',') {
            if (cols < 4) {
                col[cols] = line + from;
                cl[cols] = i - from;
            }
            cols++;
            from = i + 1;
        }
    }
    if (cols < 3) {
        return DAYS_ROW_SHORT;
    }
    long long v = 0, ep = 0;
    if (!parse_num(col[1], cl[1], 4, &v)) {
        return DAYS_ROW_BAD;
    }
    time_t when;
    if (cols >= 4 && parse_num(col[3], cl[3], 12, &ep) && ep > 0) {
        when = (time_t)ep;
    } else {
        int64_t local;
        if (!parse_local(col[0], cl[0], &local)) {
            return DAYS_ROW_BAD;
        }
        when = days_local_to_utc(local, off);
    }
    if (v < DAYS_MIN_MGDL || v > DAYS_MAX_MGDL) {
        return DAYS_ROW_RANGE;
    }
    if (when < start || when >= end) {
        return DAYS_ROW_OUTSIDE;
    }
    *t = when;
    *mgdl = (int)v;
    return DAYS_ROW_OK;
}

void days_acc_init(days_acc_t *a, cygm_point_t *buf, size_t cap)
{
    memset(a, 0, sizeof(*a));
    a->pts = buf;
    a->cap = cap;
    a->stride = 1;
}

void days_acc_add(days_acc_t *a, time_t t, int mgdl)
{
    if (a->cap == 0 || (a->seen > 0 && a->last == t)) {
        return;
    }
    a->last = t;
    const uint32_t k = a->seen++;
    if (k % a->stride) {
        return;
    }
    if (a->n == a->cap) {
        /* Kept so far: candidates 0, stride, 2 stride ...; keep every second of them and double the stride. */
        size_t w = 0;
        for (size_t j = 0; j < a->n; j += 2) {
            a->pts[w++] = a->pts[j];
        }
        a->n = w;
        a->stride *= 2;
        if (k % a->stride) {
            return;
        }
    }
    a->pts[a->n].t = t;
    a->pts[a->n].mgdl = (int16_t)mgdl;
    a->n++;
}

static int oldest_first(const void *a, const void *b)
{
    const time_t x = ((const cygm_point_t *)a)->t, y = ((const cygm_point_t *)b)->t;
    return x < y ? -1 : x > y ? 1 : 0;
}

size_t days_acc_finish(days_acc_t *a)
{
    if (a->n > 1) {
        qsort(a->pts, a->n, sizeof(*a->pts), oldest_first);
    }
    size_t w = 0;
    for (size_t i = 0; i < a->n; i++) {
        if (w == 0 || a->pts[i].t != a->pts[w - 1].t) {
            a->pts[w++] = a->pts[i];
        }
    }
    a->n = w;
    return w;
}

void days_parser_init(days_parser_t *p, cygm_point_t *buf, size_t cap, time_t start, time_t end, days_offset_fn off)
{
    memset(p, 0, sizeof(*p));
    days_acc_init(&p->acc, buf, cap);
    p->start = start;
    p->end = end;
    p->off = off;
}

static void line_done(days_parser_t *p)
{
    const size_t len = p->len && p->line[p->len - 1] == '\r' ? p->len - 1 : p->len;
    if (p->too_long) {
        p->rows++;
        p->rejected++;
    } else if (len > 0) {
        time_t t = 0;
        int v = 0;
        const days_row_t r = days_parse_row(p->line, len, p->start, p->end, p->off, &t, &v);
        if (r == DAYS_ROW_OK) {
            p->rows++;
            days_acc_add(&p->acc, t, v);
        } else if (r != DAYS_ROW_HEADER) {
            p->rows++;
            p->rejected++;
        }
    }
    p->len = 0;
    p->too_long = false;
}

void days_parser_feed(days_parser_t *p, const char *buf, size_t n)
{
    while (n > 0) {
        const char *nl = memchr(buf, '\n', n);
        const size_t take = nl ? (size_t)(nl - buf) : n;
        if (!p->too_long) {
            if (p->len + take > sizeof(p->line)) {
                p->too_long = true;
            } else {
                memcpy(p->line + p->len, buf, take);
                p->len += take;
            }
        }
        if (!nl) {
            return;
        }
        line_done(p);
        buf += take + 1;
        n -= take + 1;
    }
}

size_t days_parser_end(days_parser_t *p)
{
    if (p->len > 0 || p->too_long) {
        line_done(p);
    }
    return days_acc_finish(&p->acc);
}
