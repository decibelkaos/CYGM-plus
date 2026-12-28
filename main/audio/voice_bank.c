#include "voice_bank.h"

#include <string.h>

#include "voice_compose.h"

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t voice_crc32(uint32_t crc, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    crc = ~crc;
    while (len--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return ~crc;
}

uint32_t voice_vocab_crc(void)
{
    uint32_t crc = 0;
    for (int i = 0; i < VOICE_CLIP_COUNT; i++) {
        if (i) {
            crc = voice_crc32(crc, "\n", 1);
        }
        const char *name = voice_clip_name((uint8_t)i);
        crc = voice_crc32(crc, name, strlen(name));
    }
    return crc;
}

voice_bank_err_t voice_bank_header(const uint8_t *buf, size_t len, voice_bank_info_t *info)
{
    memset(info, 0, sizeof *info);
    if (len < VOICE_BANK_HEADER_BYTES) {
        return VOICE_BANK_SHORT;
    }
    if (rd32(buf) == 0xFFFFFFFFu) {
        return VOICE_BANK_EMPTY;
    }
    if (memcmp(buf, "CYVB", 4)) {
        return VOICE_BANK_BAD_MAGIC;
    }
    if (rd16(buf + 4) != VOICE_BANK_VERSION) {
        return VOICE_BANK_BAD_VERSION;
    }
    info->count = rd16(buf + 6);
    info->rate = rd32(buf + 8);
    info->vocab_crc = rd32(buf + 12);
    info->data_bytes = rd32(buf + 16);
    if (info->count != VOICE_CLIP_COUNT) {
        return VOICE_BANK_BAD_COUNT;
    }
    if (info->vocab_crc != voice_vocab_crc()) {
        return VOICE_BANK_BAD_VOCAB;
    }
    if (info->rate != VOICE_BANK_RATE) {
        return VOICE_BANK_BAD_RATE;
    }
    if (info->data_bytes > (uint32_t)VOICE_CLIP_COUNT * (VOICE_BANK_CLIP_MAX / 2 + 1)) {
        return VOICE_BANK_TRUNCATED;
    }
    info->total_bytes = VOICE_BANK_HEADER_BYTES + (uint32_t)info->count * VOICE_BANK_ENTRY_BYTES + 4 + info->data_bytes;
    return VOICE_BANK_OK;
}

voice_bank_err_t voice_bank_parse(const uint8_t *buf, size_t len, voice_bank_info_t *info)
{
    voice_bank_err_t e = voice_bank_header(buf, len, info);
    if (e != VOICE_BANK_OK) {
        return e;
    }
    if (len < info->total_bytes) {
        return VOICE_BANK_TRUNCATED;
    }
    const size_t crc_at = VOICE_BANK_HEADER_BYTES + (size_t)info->count * VOICE_BANK_ENTRY_BYTES;
    uint32_t crc = voice_crc32(0, buf, crc_at);
    crc = voice_crc32(crc, buf + crc_at + 4, info->total_bytes - crc_at - 4);
    if (crc != rd32(buf + crc_at)) {
        return VOICE_BANK_BAD_CRC;
    }
    info->table = buf + VOICE_BANK_HEADER_BYTES;
    info->data = buf + crc_at + 4;
    info->total_samples = 0;
    for (uint16_t i = 0; i < info->count; i++) {
        const uint8_t *t = info->table + (size_t)i * VOICE_BANK_ENTRY_BYTES;
        const uint32_t off = rd32(t + 4), n = rd32(t + 8);
        if (rd16(t) != i || n == 0 || n > VOICE_BANK_CLIP_MAX || off > info->data_bytes ||
            (n + 1) / 2 > info->data_bytes - off) {
            return VOICE_BANK_BAD_TABLE;
        }
        info->total_samples += n;
    }
    return VOICE_BANK_OK;
}

voice_clip_t voice_bank_clip(const voice_bank_info_t *info, uint16_t index)
{
    const uint8_t *t = info->table + (size_t)index * VOICE_BANK_ENTRY_BYTES;
    return (voice_clip_t){ .offset = rd32(t + 4), .samples = rd32(t + 8) };
}

static const int16_t s_step[89] = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
static const int8_t s_index[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

void voice_adpcm_decode(const uint8_t *in, uint32_t samples, int16_t *out)
{
    int32_t pred = 0;
    int index = 0;
    for (uint32_t i = 0; i < samples; i++) {
        const unsigned nib = (i & 1) ? (in[i >> 1] >> 4) : (in[i >> 1] & 0x0F);
        const int32_t step = s_step[index];
        int32_t diff = step >> 3;
        if (nib & 4) {
            diff += step;
        }
        if (nib & 2) {
            diff += step >> 1;
        }
        if (nib & 1) {
            diff += step >> 2;
        }
        pred += (nib & 8) ? -diff : diff;
        if (pred > 32767) {
            pred = 32767;
        } else if (pred < -32768) {
            pred = -32768;
        }
        index += s_index[nib & 7];
        if (index < 0) {
            index = 0;
        } else if (index > 88) {
            index = 88;
        }
        out[i] = (int16_t)pred;
    }
}

const char *voice_bank_err_name(voice_bank_err_t e)
{
    switch (e) {
    case VOICE_BANK_OK:          return "ok";
    case VOICE_BANK_EMPTY:       return "empty (erased partition)";
    case VOICE_BANK_SHORT:       return "short";
    case VOICE_BANK_BAD_MAGIC:   return "bad magic";
    case VOICE_BANK_BAD_VERSION: return "bad version";
    case VOICE_BANK_BAD_COUNT:   return "wrong clip count";
    case VOICE_BANK_BAD_VOCAB:   return "made for a different vocabulary";
    case VOICE_BANK_BAD_RATE:    return "wrong sample rate";
    case VOICE_BANK_TRUNCATED:   return "truncated";
    case VOICE_BANK_BAD_CRC:     return "CRC mismatch";
    case VOICE_BANK_BAD_TABLE:   return "bad clip table";
    default:                     return "?";
    }
}
