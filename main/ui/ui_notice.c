/*
 * The notice table and the home chips; see ui_notice.h.
 */
#include "ui_notice.h"

static const ui_notice_t k_rows[] = {
    {CYGM_FAULT_WIFI_DOWN,           UI_SHOWN_ICON,   UI_LEVEL_ALERT, "Wi-Fi is down",                                            "N01"},
    {CYGM_FAULT_NO_INTERNET,         UI_SHOWN_ICON,   UI_LEVEL_WARN,  "No internet connection",                                   "N02"},
    {CYGM_FAULT_SERVICE_UNREACHABLE, UI_SHOWN_CAUSE,  UI_LEVEL_WARN,  "Can't reach the glucose service",                          "N03"},
    {CYGM_FAULT_AUTH,                UI_SHOWN_BANNER, UI_LEVEL_ALERT, "Not signed in to the glucose service",                     "N04"},
    {CYGM_FAULT_NO_NEW_DATA,         UI_SHOWN_CAUSE,  UI_LEVEL_WARN,  "The glucose service has no new data. Check the phone app", "N05"},
    {CYGM_FAULT_CLOCK_UNSET,         UI_SHOWN_CHIP,   UI_LEVEL_INFO,  "Clock not set",                                            "N06"},
    {CYGM_FAULT_SPEAKER,             UI_SHOWN_CHIP,   UI_LEVEL_ALERT, "Alarms can't sound",                                       "N07"},
    {CYGM_FAULT_MEM_SKIP,            UI_SHOWN_CAUSE,  UI_LEVEL_WARN,  "Device low on memory",                                     "N08"},
    {CYGM_FAULT_STORAGE,             UI_SHOWN_BANNER, UI_LEVEL_WARN,  "Could not save",                                           "N09"},
    {CYGM_FAULT_SD,                  UI_SHOWN_BANNER, UI_LEVEL_WARN,  "Memory card problem",                                      "N10"},
    {CYGM_FAULT_UPDATE,              UI_SHOWN_BANNER, UI_LEVEL_INFO,  "Update problem",                                           "N11"},
    {CYGM_FAULT_POWER,               UI_SHOWN_BANNER, UI_LEVEL_WARN,  "Power problem",                                            "N12"},
};

const char ui_notice_speaker_help_title[] = "Alarms can't sound";
const char ui_notice_speaker_help[] =
    "The speaker plugs into connector P6 on the board. The urgent-low alarm always plays at full volume; no "
    "setting turns it down. Restart the device and try again. If it is still silent, do not rely on this "
    "device's alarms and contact support.";

const ui_notice_t *ui_notice_for(uint32_t bit)
{
    for (size_t i = 0; i < sizeof(k_rows) / sizeof(k_rows[0]); i++) {
        if (k_rows[i].bit == bit) {
            return &k_rows[i];
        }
    }
    return NULL;
}

const ui_notice_t *ui_notice_table(size_t *n)
{
    if (n) {
        *n = sizeof(k_rows) / sizeof(k_rows[0]);
    }
    return k_rows;
}

bool ui_notice_speaker_fault(const cygm_snapshot_t *s)
{
    return !s->speaker_ok || (s->faults & CYGM_FAULT_SPEAKER) != 0;
}

size_t ui_notice_chips(const ui_chip_in_t *in, uint8_t *out, size_t max)
{
    const bool on[UI_CHIP_KINDS] = {in->speaker_fault, in->alarms, in->setup_unfinished, in->update};
    size_t n = 0;
    for (int c = 0; c < UI_CHIP_KINDS && n < max; c++) {
        if (on[c]) {
            out[n++] = (uint8_t)c;
        }
    }
    return n;
}

const char *ui_notice_chip_text(ui_chip_t c)
{
    switch (c) {
    case UI_CHIP_SPEAKER: return ui_notice_for(CYGM_FAULT_SPEAKER)->text;
    case UI_CHIP_SETUP: return "Finish setup";
    case UI_CHIP_UPDATE: return "Update";
    default: return "";
    }
}

uint8_t ui_notice_chip_level(ui_chip_t c)
{
    return c == UI_CHIP_SPEAKER ? UI_LEVEL_ALERT
           : c == UI_CHIP_SETUP || c == UI_CHIP_UPDATE ? UI_LEVEL_INFO
                                                         : UI_LEVEL_WARN;
}
