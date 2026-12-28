/* The memory card service's rules: see sd_rules.h. No IDF, no clock, no I/O. */
#include "sd_rules.h"

#include <stdio.h>
#include <string.h>

#include "cygm_sd.h"

static int clamp_i(long long v, long long lo, long long hi) { return (int)(v < lo ? lo : v > hi ? hi : v); }

const char *sd_trend_word(int trend)
{
    switch (trend) {
    case SD_TREND_DOUBLE_UP:         return "Rising quickly";
    case SD_TREND_SINGLE_UP:         return "Rising";
    case SD_TREND_FORTY_FIVE_UP:     return "Rising slowly";
    case SD_TREND_FLAT:              return "Steady";
    case SD_TREND_FORTY_FIVE_DOWN:   return "Falling slowly";
    case SD_TREND_SINGLE_DOWN:       return "Falling";
    case SD_TREND_DOUBLE_DOWN:       return "Falling quickly";
    case SD_TREND_NOT_COMPUTABLE:    return "Unknown";
    case SD_TREND_RATE_OUT_OF_RANGE: return "Out of range";
    default:                         return "None";
    }
}

const char *sd_provider_word(int provider)
{
    switch (provider) {
    case SD_PROV_LIBRE:      return "libre";
    case SD_PROV_NIGHTSCOUT: return "nightscout";
    default:                 return "dexcom";
    }
}

const char *sd_alarm_word(int tier)
{
    switch (tier) {
    case SD_TIER_HIGH_ALARM:   return "high-alarm";
    case SD_TIER_HIGH_WARNING: return "high-warning";
    case SD_TIER_LOW_WARNING:  return "low-warning";
    case SD_TIER_LOW_ALARM:    return "low-alarm";
    default:                   return "";
    }
}

size_t sd_row_format(const sd_row_t *r, char *out, size_t n)
{
    if (r == NULL || out == NULL || n == 0) return 0;
    // The 2.8-inch unit's format string, argument for argument (its sd_logger.c); each value is clamped
    // to its column so the row can never outgrow SD_ROW_MAX.
    const int pct = r->batt_pct < 0 ? 0 : clamp_i(r->batt_pct, 0, 100);
    const int w = snprintf(out, n, "%04d-%02d-%02d %02d:%02d:%02d,%d,%s,%ld,%s,%s,%d,%d,%.2f,%d,%d,%lu,%ld,%s\n",
                           clamp_i(r->year, 0, 9999), clamp_i(r->mon, 0, 99), clamp_i(r->mday, 0, 99),
                           clamp_i(r->hour, 0, 99), clamp_i(r->min, 0, 99), clamp_i(r->sec, 0, 99),
                           clamp_i(r->mgdl, -99999, 99999), sd_trend_word(r->trend),
                           (long)clamp_i(r->epoch, 0, INT32_MAX), sd_provider_word(r->provider), "ok",
                           clamp_i(r->age_min, -1, 999999), pct, (double)clamp_i(r->batt_mv, 0, 99999) / 1000.0,
                           r->charging ? 1 : 0, clamp_i(r->rssi, -128, 127), (unsigned long)r->heap_free,
                           (long)clamp_i(r->uptime_s, 0, INT32_MAX), sd_alarm_word(r->tier));
    if (w <= 0 || (size_t)w >= n) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)w;
}

uint32_t sd_day(int year, int mon, int mday)
{
    if (year < 2000 || year > 2099 || mon < 1 || mon > 12 || mday < 1 || mday > 31) return 0;
    return (uint32_t)year * 10000u + (uint32_t)mon * 100u + (uint32_t)mday;
}

bool sd_day_path(uint32_t day, char *out, size_t n)
{
    if (day == 0 || out == NULL || n < SD_PATH_MAX) return false;
    snprintf(out, n, SD_MOUNT_POINT "/G%02u%02u%02u.CSV", (unsigned)(day / 10000u % 100u),
             (unsigned)(day / 100u % 100u), (unsigned)(day % 100u));
    return true;
}

static char upper(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c; }

bool sd_day_name_ok(const char *name)
{
    if (name == NULL || strlen(name) != 11) return false;
    if (upper(name[0]) != 'G' || name[7] != '.') return false;
    for (int i = 1; i < 7; i++) {
        if (name[i] < '0' || name[i] > '9') return false;
    }
    return upper(name[8]) == 'C' && upper(name[9]) == 'S' && upper(name[10]) == 'V';
}

/* ---------------- the write buffer ---------------- */

sd_add_t sd_add_decide(bool logging, bool card_ok, bool clock_set, const sd_buf_t *b, bool held, uint32_t day,
                       size_t row_len)
{
    if (!logging || !card_ok) return SD_ADD_SKIP;
    if (!clock_set || day == 0) return SD_ADD_LOST_CLOCK;
    if (row_len == 0 || held) return SD_ADD_LOST_ROOM;
    if (b->len > 0 && b->day != day) return SD_ADD_FLUSH_FIRST;
    if (b->len + row_len > SD_BUF_SIZE) return SD_ADD_LOST_ROOM;
    return SD_ADD_APPEND;
}

void sd_buf_appended(sd_buf_t *b, uint32_t day, size_t row_len, int64_t now_ms)
{
    if (b->len == 0) b->first_ms = now_ms;
    b->len += row_len;
    b->rows++;
    b->day = day;
}

void sd_buf_clear(sd_buf_t *b) { memset(b, 0, sizeof(*b)); }

bool sd_flush_due(const sd_buf_t *b, int64_t now_ms, bool held, bool forced)
{
    if (b->len == 0) return false;
    return forced || held || now_ms - b->first_ms >= SD_FLUSH_AFTER_MS || b->len > SD_BUF_SIZE / 2;
}

/* ---------------- the card's state and the probe ---------------- */

void sd_machine_init(sd_machine_t *m, int64_t now_ms)
{
    memset(m, 0, sizeof(*m));
    m->state = CYGM_SD_NONE;
    m->since_ms = now_ms;
    m->next_probe_ms = now_ms;
}

static bool looking(uint8_t s) { return s == CYGM_SD_NONE || s == CYGM_SD_NEEDS_FORMAT || s == CYGM_SD_UNUSABLE; }

bool sd_move_ok(uint8_t from, uint8_t to)
{
    if (from > CYGM_SD_FORMATTING || to > CYGM_SD_FORMATTING) return false;
    if (from == to) return true;
    if (to == CYGM_SD_FORMATTING) return from == CYGM_SD_MOUNTED || from == CYGM_SD_NEEDS_FORMAT;
    if (from == CYGM_SD_FORMATTING) return to != CYGM_SD_SUSPENDED;
    if (looking(from)) return looking(to) || to == CYGM_SD_MOUNTED;
    if (from == CYGM_SD_MOUNTED) return to == CYGM_SD_SUSPENDED;
    return to == CYGM_SD_MOUNTED || to == CYGM_SD_NEEDS_FORMAT || to == CYGM_SD_UNUSABLE;   // from SUSPENDED
}

int64_t sd_probe_delay_ms(uint8_t state, int64_t in_state_ms, uint32_t susp_probes)
{
    if (state == CYGM_SD_SUSPENDED) {
        int64_t d = SD_PROBE_SUSP_MS;
        for (uint32_t i = 0; i < susp_probes && d < SD_PROBE_SUSP_MAX_MS; i++) d *= 2;
        return d > SD_PROBE_SUSP_MAX_MS ? SD_PROBE_SUSP_MAX_MS : d;
    }
    if (!looking(state)) return 0;
    return in_state_ms < SD_PROBE_FAST_FOR_MS ? SD_PROBE_FAST_MS : SD_PROBE_SLOW_MS;
}

bool sd_probe_due(const sd_machine_t *m, int64_t now_ms)
{
    return m->state != CYGM_SD_MOUNTED && m->state != CYGM_SD_FORMATTING && now_ms >= m->next_probe_ms;
}

static void schedule(sd_machine_t *m, int64_t now_ms)
{
    m->next_probe_ms = now_ms + sd_probe_delay_ms(m->state, now_ms - m->since_ms, m->susp_probes);
}

static void enter(sd_machine_t *m, uint8_t to, int64_t now_ms)
{
    if (m->state == to || !sd_move_ok(m->state, to)) return;
    m->state = to;
    m->since_ms = now_ms;
    if (to == CYGM_SD_MOUNTED) m->fails = 0;
    if (looking(to)) m->susp_probes = 0;
}

uint8_t sd_after_probe(sd_machine_t *m, sd_mount_t r, int64_t now_ms)
{
    switch (r) {
    case SD_MOUNT_OK:       enter(m, CYGM_SD_MOUNTED, now_ms); break;
    case SD_MOUNT_NO_FS:    enter(m, CYGM_SD_NEEDS_FORMAT, now_ms); break;
    case SD_MOUNT_BAD_CARD: enter(m, CYGM_SD_UNUSABLE, now_ms); break;
    case SD_MOUNT_NO_CARD:
        if (m->state == CYGM_SD_SUSPENDED) {
            if (m->susp_probes < 255) m->susp_probes++;
        } else {
            enter(m, CYGM_SD_NONE, now_ms);
        }
        break;
    case SD_MOUNT_NO_MEM:
    default:
        break;
    }
    schedule(m, now_ms);
    return m->state;
}

void sd_probe_skipped(sd_machine_t *m, int64_t now_ms) { schedule(m, now_ms); }

uint8_t sd_after_flush(sd_machine_t *m, bool ok, int64_t now_ms)
{
    if (m->state != CYGM_SD_MOUNTED) return m->state;
    if (ok) {
        m->fails = 0;
        m->susp_probes = 0;
        return m->state;
    }
    if (++m->fails >= SD_SUSPEND_AFTER) {
        enter(m, CYGM_SD_SUSPENDED, now_ms);
        m->fails = 0;
        schedule(m, now_ms);
    }
    return m->state;
}

/* ---------------- the format ---------------- */

bool sd_format_ok(uint8_t state, bool pending)
{
    return !pending && (state == CYGM_SD_MOUNTED || state == CYGM_SD_NEEDS_FORMAT);
}

bool sd_format_begin(sd_machine_t *m, int64_t now_ms)
{
    if (!sd_format_ok(m->state, false)) return false;
    enter(m, CYGM_SD_FORMATTING, now_ms);
    return true;
}

uint8_t sd_after_format(sd_machine_t *m, sd_mount_t r, int64_t now_ms)
{
    if (m->state != CYGM_SD_FORMATTING) return m->state;
    const uint8_t to = r == SD_MOUNT_OK         ? CYGM_SD_MOUNTED
                       : r == SD_MOUNT_NO_FS    ? CYGM_SD_NEEDS_FORMAT
                       : r == SD_MOUNT_BAD_CARD ? CYGM_SD_UNUSABLE
                                                : CYGM_SD_NONE;
    enter(m, to, now_ms);
    m->fails = 0;
    m->susp_probes = 0;
    schedule(m, now_ms);
    return m->state;
}

/* ---------------- keeping SD_KEEP_DAYS day files ---------------- */

uint32_t sd_name_day(const char *name)
{
    if (!sd_day_name_ok(name)) return 0;
    uint32_t v = 0;
    for (int i = 1; i < 7; i++) v = v * 10u + (uint32_t)(name[i] - '0');
    return 20000000u + v;
}

void sd_prune_begin(sd_prune_t *p, uint32_t keep_a, uint32_t keep_b)
{
    memset(p, 0, sizeof(*p));
    p->keep[0] = keep_a;
    p->keep[1] = keep_b;
}

void sd_prune_offer(sd_prune_t *p, const char *name)
{
    const uint32_t day = sd_name_day(name);
    if (day == 0) return;
    p->total++;
    if (day == p->keep[0] || day == p->keep[1]) return;
    if (p->n == SD_PRUNE_MAX && day >= p->oldest[SD_PRUNE_MAX - 1]) return;
    size_t i = p->n < SD_PRUNE_MAX ? p->n++ : SD_PRUNE_MAX - 1;   // the newest kept falls off when full
    for (; i > 0 && p->oldest[i - 1] > day; i--) p->oldest[i] = p->oldest[i - 1];
    p->oldest[i] = day;
}

size_t sd_prune_count(const sd_prune_t *p, uint32_t keep_days)
{
    const uint32_t over = p->total > keep_days ? p->total - keep_days : 0;
    return over < p->n ? over : p->n;
}

void sd_prune_ask(sd_prune_sched_t *s) { s->asked = true; }

bool sd_prune_due(const sd_prune_sched_t *s, int64_t now_ms)
{
    return s->asked && (!s->ran || now_ms - s->last_ms >= SD_PRUNE_EVERY_MS);
}

void sd_prune_ran(sd_prune_sched_t *s, int64_t now_ms, bool more)
{
    s->ran = true;
    s->last_ms = now_ms;
    s->asked = more;
}

/* ---------------- the console ---------------- */

bool sd_console_line(const char *line)
{
    return line != NULL && line[0] == 's' && line[1] == 'd' && (line[2] == '\0' || line[2] == ' ');
}

const char *sd_state_name(uint8_t state)
{
    static const char *const names[] = {"none", "mounted", "needs_format", "unusable", "suspended", "formatting"};
    return state < sizeof(names) / sizeof(names[0]) ? names[state] : "?";
}

const char *sd_format_result_name(uint8_t result)
{
    static const char *const names[] = {"none", "ok", "failed"};
    return result < sizeof(names) / sizeof(names[0]) ? names[result] : "?";
}

size_t sd_tail_start(const char *buf, size_t len, int lines, bool from_start)
{
    if (buf == NULL || lines <= 0) return len;
    size_t end = len;
    if (end > 0 && buf[end - 1] == '\n') end--;
    int found = 0;
    for (size_t i = end; i > 0; i--) {
        if (buf[i - 1] == '\n' && ++found == lines) return i;
    }
    if (from_start) return len > 0 ? 0 : len;
    for (size_t i = 0; i < len; i++) {
        if (buf[i] == '\n') return i + 1;   // the end of the partial first line
    }
    return len;
}
