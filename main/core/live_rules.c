/* W13 LIVE's rules: see live_rules.h. No IDF, no clock, no I/O. */
#include "live_rules.h"

#include <stdio.h>
#include <string.h>

#include "sd_rules.h"

#define SAME(a, b) ((int)(a) == (int)(b))
_Static_assert(SAME(CYGM_TREND_NONE, SD_TREND_NONE) && SAME(CYGM_TREND_DOUBLE_UP, SD_TREND_DOUBLE_UP) &&
                   SAME(CYGM_TREND_SINGLE_UP, SD_TREND_SINGLE_UP) &&
                   SAME(CYGM_TREND_FORTY_FIVE_UP, SD_TREND_FORTY_FIVE_UP) && SAME(CYGM_TREND_FLAT, SD_TREND_FLAT) &&
                   SAME(CYGM_TREND_FORTY_FIVE_DOWN, SD_TREND_FORTY_FIVE_DOWN) &&
                   SAME(CYGM_TREND_SINGLE_DOWN, SD_TREND_SINGLE_DOWN) &&
                   SAME(CYGM_TREND_DOUBLE_DOWN, SD_TREND_DOUBLE_DOWN) &&
                   SAME(CYGM_TREND_NOT_COMPUTABLE, SD_TREND_NOT_COMPUTABLE) &&
                   SAME(CYGM_TREND_RATE_OUT_OF_RANGE, SD_TREND_RATE_OUT_OF_RANGE),
               "the snapshot's trend numbering is the day files'");

static int clamp_i(long long v, long long lo, long long hi) { return (int)(v < lo ? lo : v > hi ? hi : v); }

/* The length snprintf reports, or 0 when it did not fit. */
static size_t fitted(int w, char *out, size_t n)
{
    if (w <= 0 || (size_t)w >= n) {
        if (n) out[0] = '\0';
        return 0;
    }
    return (size_t)w;
}

static const char *skip_spaces(const char *p)
{
    while (*p == ' ') p++;
    return p;
}

/* p starts `word`, and the word ends there (a space or the end of the line follows). */
static bool word_at(const char *p, const char *word)
{
    const size_t k = strlen(word);
    return strncmp(p, word, k) == 0 && (p[k] == '\0' || p[k] == ' ');
}

live_cmd_t live_cmd_kind(const char *line, const char **args)
{
    if (line == NULL) return LIVE_CMD_NONE;
    if (word_at(line, "live")) return *skip_spaces(line + 4) ? LIVE_CMD_NONE : LIVE_CMD_LIVE;
    if (!sd_console_line(line)) return LIVE_CMD_NONE;
    const char *sub = skip_spaces(line + 2);
    if (word_at(sub, "ls")) return *skip_spaces(sub + 2) ? LIVE_CMD_NONE : LIVE_CMD_SD_LS;
    if (word_at(sub, "cat")) {
        if (args) *args = sub + 3;
        return LIVE_CMD_SD_CAT;
    }
    return LIVE_CMD_NONE;
}

const char *live_err_word(live_err_t e)
{
    switch (e) {
    case LIVE_ERR_NO_CARD:     return "no-card";
    case LIVE_ERR_SUSPENDED:   return "suspended";
    case LIVE_ERR_BAD_NAME:    return "bad-name";
    case LIVE_ERR_NOT_FOUND:   return "not-found";
    case LIVE_ERR_OPEN_FAILED: return "open-failed";
    case LIVE_ERR_READ_FAILED:
    default:                   return "read-failed";
    }
}

const char *live_trend_word(int trend) { return sd_trend_word(trend); }

void live_fields_from(const cygm_snapshot_t *s, int cell_mv, uint32_t uptime_s, const char *fw, live_fields_t *out)
{
    memset(out, 0, sizeof(*out));
    out->valid = s->have_reading;
    out->mgdl = s->have_reading ? s->mgdl : 0;
    out->trend = (int)s->trend;
    out->age_known = s->reading_time != 0;
    out->age_s = s->age_s > 0 ? s->age_s / 60 * 60 : 0;
    out->mmol = s->mmol;
    out->batt_pct = s->battery_present && s->battery_pct > 0 ? clamp_i(s->battery_pct, 0, 100) : 0;
    out->batt_mv = s->battery_present && cell_mv > 0 ? cell_mv : 0;
    out->charging = s->charging;
    out->wifi = s->wifi_connected;
    out->rssi = s->wifi_connected ? s->wifi_rssi : 0;
    out->uptime_s = uptime_s;
    out->fw = fw;
}

size_t live_frame_format(const live_fields_t *f, char *out, size_t n)
{
    if (f == NULL || out == NULL || n == 0) return 0;
    // Volts with two decimals from whole millivolts, rounded to the nearest 10 mV, without floating point.
    const unsigned cv = (unsigned)(clamp_i(f->batt_mv, 0, 99999) + 5) / 10u;
    const int w = snprintf(out, n,
                           "LIVE-BEGIN\r\n"
                           "valid=%d\r\n"
                           "value=%d\r\n"
                           "trend=%s\r\n"
                           "age_s=%d\r\n"
                           "age_known=%d\r\n"
                           "units=%s\r\n"
                           "batt_pct=%d\r\n"
                           "batt_v=%u.%02u\r\n"
                           "charging=%d\r\n"
                           "wifi=%d\r\n"
                           "rssi=%d\r\n"
                           "uptime_s=%lu\r\n"
                           "fw=%.*s\r\n"
                           "model=plus\r\n"
                           "LIVE-END\r\n",
                           f->valid ? 1 : 0, f->valid ? clamp_i(f->mgdl, -99999, 99999) : 0,
                           f->valid ? live_trend_word(f->trend) : "", clamp_i(f->age_s, 0, INT32_MAX),
                           f->age_known ? 1 : 0, f->mmol ? "mmol" : "mgdl", clamp_i(f->batt_pct, 0, 100), cv / 100u,
                           cv % 100u, f->charging ? 1 : 0, f->wifi ? 1 : 0, clamp_i(f->rssi, -128, 127),
                           (unsigned long)f->uptime_s, LIVE_FW_MAX, f->fw ? f->fw : "");
    return fitted(w, out, n);
}

size_t live_banner(const char *fw, char *out, size_t n)
{
    if (out == NULL || n == 0) return 0;
    return fitted(snprintf(out, n, "CYGM+ %.*s ready\r\n", LIVE_FW_MAX, fw ? fw : ""), out, n);
}

/* ---------------- sd ls ---------------- */

size_t live_ls_entry(const char *name, uint32_t size, char *out, size_t n)
{
    if (name == NULL || out == NULL || n == 0) return 0;
    return fitted(snprintf(out, n, "%.*s %lu\r\n", LIVE_NAME_SIZE - 1, name, (unsigned long)size), out, n);
}

size_t live_ls_end(uint32_t count, char *out, size_t n)
{
    if (out == NULL || n == 0) return 0;
    return fitted(snprintf(out, n, "SDLS-END count=%lu\r\n", (unsigned long)count), out, n);
}

size_t live_ls_err(live_err_t e, char *out, size_t n)
{
    if (out == NULL || n == 0) return 0;
    return fitted(snprintf(out, n, "SDLS-ERR %s\r\n", live_err_word(e)), out, n);
}

bool live_ls_stream(const live_entry_t *list, size_t count, char *buf, live_write_fn wr, void *ctx)
{
    size_t len = sizeof(LIVE_LS_BEGIN) - 1;
    memcpy(buf, LIVE_LS_BEGIN, len);
    for (size_t i = 0; i <= count; i++) {
        if (LIVE_BLOCK - len < LIVE_LINE_MAX) {
            if (!wr(ctx, buf, len)) return false;
            len = 0;
        }
        len += i < count ? live_ls_entry(list[i].name, list[i].size, buf + len, LIVE_BLOCK - len)
                         : live_ls_end((uint32_t)count, buf + len, LIVE_BLOCK - len);
    }
    return wr(ctx, buf, len);
}

/* ---------------- sd cat ---------------- */

/* A decimal number of the word at p (ended by a space or the end), at most UINT32_MAX. */
static bool number(const char *p, size_t len, uint32_t *out)
{
    if (len == 0 || len > 10) return false;
    uint64_t v = 0;
    for (size_t i = 0; i < len; i++) {
        if (p[i] < '0' || p[i] > '9') return false;
        v = v * 10u + (uint64_t)(p[i] - '0');
    }
    if (v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

bool live_cat_parse(const char *args, live_cat_req_t *req)
{
    memset(req, 0, sizeof(*req));
    const char *words[3];
    size_t lens[3];
    int count = 0;
    bool extra = false;
    const char *p = args ? args : "";
    for (;;) {
        p = skip_spaces(p);
        if (!*p) break;
        const char *start = p;
        while (*p && *p != ' ') p++;
        if (count == 3) {
            extra = true;
            break;
        }
        words[count] = start;
        lens[count] = (size_t)(p - start);
        count++;
    }
    if (count == 0) {
        req->shown[0] = '-';
        return false;
    }
    const size_t shown = lens[0] > LIVE_ECHO_MAX ? LIVE_ECHO_MAX : lens[0];
    memcpy(req->shown, words[0], shown);
    req->shown[shown] = '\0';
    if (extra || lens[0] != LIVE_NAME_SIZE - 1) return false;
    char name[LIVE_NAME_SIZE];
    memcpy(name, words[0], LIVE_NAME_SIZE - 1);
    name[LIVE_NAME_SIZE - 1] = '\0';
    if (!sd_day_name_ok(name)) return false;
    if (count >= 2 && !number(words[1], lens[1], &req->offset)) return false;
    if (count == 3 && !number(words[2], lens[2], &req->length)) return false;
    for (int i = 0; i < LIVE_NAME_SIZE; i++) {
        const char c = name[i];
        req->name[i] = c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
    }
    memcpy(req->shown, req->name, sizeof(req->name));
    req->ranged = count >= 2;
    return true;
}

void live_slice(uint32_t size, bool ranged, uint32_t offset, uint32_t length, uint32_t *start, uint32_t *count)
{
    if (!ranged) {
        *start = 0;
        *count = size;
        return;
    }
    *start = offset < size ? offset : size;
    const uint32_t rest = size - *start;
    *count = length == 0 || length > rest ? rest : length;
}

uint32_t live_crc32(uint32_t crc, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

bool live_needs_newline(uint32_t sent, char last) { return sent > 0 && last != '\n'; }

size_t live_cat_begin(const char *name, uint32_t size, bool ranged, uint32_t offset, char *out, size_t n)
{
    if (name == NULL || out == NULL || n == 0) return 0;
    const int w = ranged ? snprintf(out, n, "SDCAT-BEGIN %s %lu %lu\r\n", name, (unsigned long)size,
                                    (unsigned long)offset)
                         : snprintf(out, n, "SDCAT-BEGIN %s %lu\r\n", name, (unsigned long)size);
    return fitted(w, out, n);
}

size_t live_cat_end(const char *name, uint32_t sent, uint32_t crc, char *out, size_t n)
{
    if (name == NULL || out == NULL || n == 0) return 0;
    return fitted(snprintf(out, n, "SDCAT-END %s %lu crc32=%08lx\r\n", name, (unsigned long)sent, (unsigned long)crc),
                  out, n);
}

size_t live_cat_err(const char *shown, live_err_t e, char *out, size_t n)
{
    if (out == NULL || n == 0) return 0;
    return fitted(snprintf(out, n, "SDCAT-ERR %.*s %s\r\n", LIVE_ECHO_MAX, shown && shown[0] ? shown : "-",
                           live_err_word(e)),
                  out, n);
}

bool live_cat_stream(const live_cat_req_t *req, char *buf, live_read_fn rd, live_write_fn wr, void *ctx)
{
    char line[LIVE_LINE_MAX];
    const size_t first = req->ranged && req->length > 0 && req->length < LIVE_BLOCK ? req->length : LIVE_BLOCK;
    size_t got = 0;
    uint32_t size = 0;
    live_err_t e = rd(ctx, req->name, req->ranged ? req->offset : 0, buf, first, &got, &size);
    if (e != LIVE_OK) return wr(ctx, line, live_cat_err(req->name, e, line, sizeof(line)));
    uint32_t start = 0, count = 0;
    live_slice(size, req->ranged, req->offset, req->length, &start, &count);
    if (!wr(ctx, line, live_cat_begin(req->name, size, req->ranged, req->offset, line, sizeof(line)))) return false;

    uint32_t sent = 0, crc = 0;
    char last = '\n';
    size_t have = got < count ? got : count;
    for (;;) {
        if (have > 0) {
            crc = live_crc32(crc, buf, have);
            if (!wr(ctx, buf, have)) return false;
            sent += (uint32_t)have;
            last = buf[have - 1];
        }
        if (sent >= count) break;
        const uint32_t left = count - sent;
        uint32_t now_size = 0;
        e = rd(ctx, req->name, start + sent, buf, left < LIVE_BLOCK ? left : LIVE_BLOCK, &got, &now_size);
        if (e == LIVE_OK && got == 0) e = LIVE_ERR_READ_FAILED;   // the file is shorter than it was
        if (e != LIVE_OK) {
            // The page takes an ERR line inside the frame as the reason, so it must start a line of its own.
            if (live_needs_newline(sent, last) && !wr(ctx, "\n", 1)) return false;
            return wr(ctx, line, live_cat_err(req->name, e, line, sizeof(line)));
        }
        have = got < left ? got : left;
    }
    if (live_needs_newline(sent, last) && !wr(ctx, "\n", 1)) return false;
    return wr(ctx, line, live_cat_end(req->name, sent, crc, line, sizeof(line)));
}
