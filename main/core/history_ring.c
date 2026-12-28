/*
 * Glucose history ring and its file format. See history_ring.h for the format and the rules.
 * Ported from the shipped firmware's features/glucose_history.c (ordered insert with a 2-minute
 * dedupe, the 20-600 mg/dL plausibility range), resized from 288 points in NVS to a PSRAM ring
 * saved as a CRC-protected file.
 */
#include "history_ring.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const uint8_t k_magic[4] = {'C', 'Y', 'G', 'H'};

void hr_init(history_ring_t *r, cygm_point_t *storage, uint32_t cap)
{
    r->pts = storage;
    r->cap = cap;
    r->head = 0;
    r->count = 0;
}

void hr_clear(history_ring_t *r)
{
    r->head = 0;
    r->count = 0;
}

static inline uint32_t phys(const history_ring_t *r, uint32_t logical)
{
    return (r->head + logical) % r->cap;
}

static bool plausible(time_t t, int mgdl)
{
    return t > 0 && (int64_t)t <= (int64_t)UINT32_MAX &&
           mgdl >= HISTORY_MIN_MGDL && mgdl <= HISTORY_MAX_MGDL;
}

uint32_t hr_count(const history_ring_t *r) { return r->count; }

const cygm_point_t *hr_at(const history_ring_t *r, uint32_t i)
{
    return (i < r->count) ? &r->pts[phys(r, i)] : NULL;
}

time_t hr_newest_time(const history_ring_t *r)
{
    return r->count ? r->pts[phys(r, r->count - 1)].t : 0;
}

static void append(history_ring_t *r, time_t t, int mgdl)
{
    if (r->count == r->cap) {
        r->head = (r->head + 1) % r->cap;   // the oldest drops out
        r->count--;
    }
    cygm_point_t *p = &r->pts[phys(r, r->count)];
    p->t = t;
    p->mgdl = (int16_t)mgdl;
    r->count++;
}

bool hr_add(history_ring_t *r, time_t t, int mgdl)
{
    if (!plausible(t, mgdl)) return false;
    if (r->count == 0 || t > hr_newest_time(r)) {
        append(r, t, mgdl);
        return true;
    }
    return hr_insert(r, t, mgdl);
}

bool hr_insert(history_ring_t *r, time_t t, int mgdl)
{
    if (!plausible(t, mgdl)) return false;

    // Walk oldest to newest: reject a duplicate, and find the first reading that is newer.
    uint32_t pos = r->count;
    for (uint32_t i = 0; i < r->count; i++) {
        const cygm_point_t *p = &r->pts[phys(r, i)];
        int64_t d = (int64_t)p->t - (int64_t)t;
        if (d < 0) d = -d;
        if (d < HISTORY_DEDUPE_S) return false;
        if (p->t > t && pos == r->count) pos = i;
    }

    if (r->count == r->cap) {
        // Making room costs the oldest reading, so one older than that has nowhere to go.
        if (pos == 0) return false;
        r->head = (r->head + 1) % r->cap;
        r->count--;
        pos--;
    }
    for (uint32_t i = r->count; i > pos; i--) {
        r->pts[phys(r, i)] = r->pts[phys(r, i - 1)];
    }
    cygm_point_t *p = &r->pts[phys(r, pos)];
    p->t = t;
    p->mgdl = (int16_t)mgdl;
    r->count++;
    return true;
}

size_t hr_copy_window(const history_ring_t *r, time_t now, uint32_t window_s,
                      cygm_point_t *out, size_t max)
{
    if (r->count == 0 || out == NULL || max == 0) return 0;
    const int64_t cutoff = (int64_t)now - (int64_t)window_s;

    uint32_t first = r->count;
    for (uint32_t i = 0; i < r->count; i++) {
        if ((int64_t)r->pts[phys(r, i)].t >= cutoff) { first = i; break; }
    }
    if (first == r->count) return 0;

    // Two passes: count what would be emitted, then skip the oldest overflow.
    size_t total = 0;
    for (uint32_t i = first; i < r->count; i++) {
        if (i > first && (int64_t)r->pts[phys(r, i)].t - (int64_t)r->pts[phys(r, i - 1)].t > HISTORY_GAP_S) {
            total++;
        }
        total++;
    }
    size_t skip = (total > max) ? total - max : 0;

    size_t n = 0, seen = 0;
    for (uint32_t i = first; i < r->count; i++) {
        const cygm_point_t *p = &r->pts[phys(r, i)];
        if (i > first) {
            const cygm_point_t *prev = &r->pts[phys(r, i - 1)];
            if ((int64_t)p->t - (int64_t)prev->t > HISTORY_GAP_S) {
                if (seen++ >= skip) {
                    out[n].t = prev->t + 300;
                    out[n].mgdl = 0;
                    n++;
                }
            }
        }
        if (seen++ >= skip) out[n++] = *p;
    }
    return n;
}

int hr_recent(const history_ring_t *r, cygm_point_t *out, int n)
{
    if (n <= 0 || r->count == 0) return 0;
    uint32_t take = (r->count < (uint32_t)n) ? r->count : (uint32_t)n;
    for (uint32_t i = 0; i < take; i++) {
        out[i] = r->pts[phys(r, r->count - take + i)];
    }
    return (int)take;
}

time_t hr_oldest_time(const history_ring_t *r)
{
    return r->count ? r->pts[phys(r, 0)].t : 0;
}

/* The logical index of the first reading at or after t (count when there is none). */
static uint32_t lower_bound(const history_ring_t *r, time_t t)
{
    uint32_t lo = 0, hi = r->count;
    while (lo < hi) {
        const uint32_t mid = lo + (hi - lo) / 2;
        if ((int64_t)r->pts[phys(r, mid)].t < (int64_t)t) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

size_t hr_copy_range(const history_ring_t *r, cygm_point_t *out, size_t max, time_t from, time_t to)
{
    if (r->count == 0 || out == NULL || max == 0 || (int64_t)to <= (int64_t)from) return 0;
    const uint32_t a = lower_bound(r, from), b = lower_bound(r, to);
    if (b <= a) return 0;
    const size_t k = ((size_t)(b - a) + max - 1) / max;
    size_t n = 0;
    for (uint32_t i = a; i < b && n < max; i += (uint32_t)k) {
        out[n++] = r->pts[phys(r, i)];
    }
    return n;
}

void hr_days_present(const history_ring_t *r, const time_t *bounds, size_t n, uint8_t *present)
{
    for (size_t i = 0; i < n; i++) {
        const uint32_t a = lower_bound(r, bounds[i]);
        present[i] = (a < r->count && (int64_t)r->pts[phys(r, a)].t < (int64_t)bounds[i + 1]) ? 1 : 0;
    }
}

uint32_t hr_crc32(const uint8_t *p, size_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

static void put16(uint8_t *b, uint16_t v) { b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
}
static uint16_t get16(const uint8_t *b) { return (uint16_t)(b[0] | (b[1] << 8)); }
static uint32_t get32(const uint8_t *b)
{
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

size_t hr_serialize(const history_ring_t *r, uint8_t *buf, size_t buflen)
{
    size_t need = HISTORY_FILE_SIZE(r->count);
    if (buf == NULL || buflen < need) return 0;
    memcpy(buf, k_magic, 4);
    put16(buf + 4, HISTORY_FILE_VERSION);
    put16(buf + 6, HISTORY_RECORD_SIZE);
    put32(buf + 8, r->count);
    uint8_t *rec = buf + HISTORY_HEADER_SIZE;
    for (uint32_t i = 0; i < r->count; i++, rec += HISTORY_RECORD_SIZE) {
        const cygm_point_t *p = &r->pts[phys(r, i)];
        put32(rec, (uint32_t)p->t);
        put16(rec + 4, (uint16_t)p->mgdl);
    }
    put32(rec, hr_crc32(buf, need - 4));
    return need;
}

hr_result_t hr_deserialize(history_ring_t *r, const uint8_t *buf, size_t len)
{
    hr_clear(r);
    if (buf == NULL || len < HISTORY_FILE_SIZE(0)) return HR_ERR_SHORT;
    if (memcmp(buf, k_magic, 4) != 0) return HR_ERR_MAGIC;
    if (get16(buf + 4) != HISTORY_FILE_VERSION) return HR_ERR_VERSION;
    uint32_t count = get32(buf + 8);
    if (get16(buf + 6) != HISTORY_RECORD_SIZE || count > r->cap) return HR_ERR_FORMAT;
    size_t need = HISTORY_FILE_SIZE(count);
    if (len < need) return HR_ERR_SHORT;
    if (len != need) return HR_ERR_FORMAT;
    if (get32(buf + need - 4) != hr_crc32(buf, need - 4)) return HR_ERR_CRC;

    const uint8_t *rec = buf + HISTORY_HEADER_SIZE;
    uint32_t prev_t = 0;
    for (uint32_t i = 0; i < count; i++, rec += HISTORY_RECORD_SIZE) {
        uint32_t t = get32(rec);
        int mgdl = (int16_t)get16(rec + 4);
        if (t == 0 || t <= prev_t || mgdl < HISTORY_MIN_MGDL || mgdl > HISTORY_MAX_MGDL) {
            hr_clear(r);
            return HR_ERR_RECORD;
        }
        prev_t = t;
        r->pts[i].t = (time_t)t;
        r->pts[i].mgdl = (int16_t)mgdl;
    }
    r->head = 0;
    r->count = count;
    return HR_OK;
}

hr_result_t hr_save_file(const history_ring_t *r, const char *path, uint8_t *scratch, size_t scratch_len)
{
    size_t n = hr_serialize(r, scratch, scratch_len);
    if (n == 0) return HR_ERR_FORMAT;
    return hr_write_file(path, scratch, n);
}

hr_result_t hr_write_file(const char *path, const uint8_t *image, size_t n)
{
    char tmp[96];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int)sizeof(tmp)) return HR_ERR_IO;

    FILE *f = fopen(tmp, "wb");
    if (f == NULL) return HR_ERR_IO;
    bool ok = fwrite(image, 1, n, f) == n;
    ok = (fflush(f) == 0) && ok;
    ok = (fsync(fileno(f)) == 0) && ok;
    ok = (fclose(f) == 0) && ok;
    if (!ok) {
        remove(tmp);
        return HR_ERR_IO;
    }
    if (rename(tmp, path) != 0) {
        // A filesystem that will not rename over an existing file: the loader falls back to
        // the .tmp copy if power is lost between these two calls.
        remove(path);
        if (rename(tmp, path) != 0) return HR_ERR_IO;
    }
    return HR_OK;
}

static hr_result_t load_one(history_ring_t *r, const char *path, uint8_t *scratch, size_t scratch_len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return HR_ERR_IO;
    size_t n = fread(scratch, 1, scratch_len, f);
    // A file larger than the scratch buffer cannot be a valid image for this capacity.
    bool more = (n == scratch_len) && (fgetc(f) != EOF);
    fclose(f);
    if (more) return HR_ERR_FORMAT;
    return hr_deserialize(r, scratch, n);
}

hr_result_t hr_load_file(history_ring_t *r, const char *path, uint8_t *scratch, size_t scratch_len)
{
    hr_result_t res = load_one(r, path, scratch, scratch_len);
    if (res == HR_ERR_IO) {
        char tmp[96];
        if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) < (int)sizeof(tmp)) {
            res = load_one(r, tmp, scratch, scratch_len);
        }
    }
    if (res != HR_OK) hr_clear(r);
    return res;
}
