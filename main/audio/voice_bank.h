/*
 * The voice bank in the `voice` flash partition, as written by tools/make_voice_bank.py, and its
 * IMA ADPCM decoder. Pure C (host-tested in tests/audio).
 *
 * Layout, all little-endian:
 *   0   char[4]  magic "CYVB"
 *   4   uint16   version (1)
 *   6   uint16   clip count, must equal VOICE_CLIP_COUNT
 *   8   uint32   sample rate (16000)
 *   12  uint32   CRC-32 of the clip names joined by '\n' (the vocabulary the bank was made for)
 *   16  uint32   data bytes
 *   20  count x {uint16 id (= index), uint16 reserved 0, uint32 offset into data, uint32 samples}
 *   ..  uint32   CRC-32 (zlib) of every byte of the bank except these four
 *   ..  data     4-bit IMA ADPCM, low nibble first, predictor and step index start at 0 per clip
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VOICE_BANK_VERSION       1
#define VOICE_BANK_RATE          16000
#define VOICE_BANK_HEADER_BYTES  20
#define VOICE_BANK_ENTRY_BYTES   12
#define VOICE_BANK_CLIP_MAX      (10 * VOICE_BANK_RATE)   /* no clip is longer than 10 s */

typedef enum {
    VOICE_BANK_OK = 0,
    VOICE_BANK_EMPTY,          /* erased flash: nothing has been written */
    VOICE_BANK_SHORT,          /* fewer bytes than a header */
    VOICE_BANK_BAD_MAGIC,
    VOICE_BANK_BAD_VERSION,
    VOICE_BANK_BAD_COUNT,      /* clip count is not this firmware's vocabulary size */
    VOICE_BANK_BAD_VOCAB,      /* made for a different vocabulary list */
    VOICE_BANK_BAD_RATE,
    VOICE_BANK_TRUNCATED,      /* the header promises more bytes than there are */
    VOICE_BANK_BAD_CRC,
    VOICE_BANK_BAD_TABLE,      /* an entry out of order or outside the data */
} voice_bank_err_t;

typedef struct {
    uint16_t       count;
    uint32_t       rate;
    uint32_t       vocab_crc;
    uint32_t       data_bytes;
    uint32_t       total_bytes;     /* the whole bank, header to end of data */
    uint32_t       total_samples;   /* sum over all clips (set by voice_bank_parse) */
    const uint8_t *table;
    const uint8_t *data;
} voice_bank_info_t;

typedef struct {
    uint32_t offset;    /* into the data section */
    uint32_t samples;
} voice_clip_t;

/* zlib-compatible CRC-32; pass 0 to start. */
uint32_t voice_crc32(uint32_t crc, const void *buf, size_t len);

/* CRC-32 of this firmware's clip names joined by '\n'. */
uint32_t voice_vocab_crc(void);

/* The header alone (len >= VOICE_BANK_HEADER_BYTES): magic, version, count, vocabulary, rate, and
 * total_bytes, so a reader knows how much to fetch. */
voice_bank_err_t voice_bank_header(const uint8_t *buf, size_t len, voice_bank_info_t *info);

/* The whole bank: the header checks, then the length, then the CRC, then every table entry. */
voice_bank_err_t voice_bank_parse(const uint8_t *buf, size_t len, voice_bank_info_t *info);

/* Entry index of a parsed bank. */
voice_clip_t voice_bank_clip(const voice_bank_info_t *info, uint16_t index);

/* Decodes samples samples of 4-bit IMA ADPCM, starting from predictor 0 and step index 0. */
void voice_adpcm_decode(const uint8_t *in, uint32_t samples, int16_t *out);

const char *voice_bank_err_name(voice_bank_err_t e);
