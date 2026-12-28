/*
 * Battery reading as pure logic: 16 ADC samples to one reading, what that reading means, the LiPo
 * voltage-to-percent table, and the debounce, dead band and smoothing that keep the status-row icon
 * from flapping. No ESP-IDF, so the host tests run it as is; core_battery.c samples the ADC and the
 * USB host flag and feeds them in.
 *
 * The board (docs/hardware/BOARD_JC3248W535C.md, Power and Q8/Q9): BAT+ reaches GPIO5 through R26 over
 * R27 100k, with nothing between the cell and R26, so the node always follows the cell. The schematic
 * draws R26 as 33k (1.33); measurements on other boards of this family give 1.68-1.72 (one R26 marked
 * 68k), and our unit's USB reading, pin 2407-2414 mV however it is sampled, is 4.09-4.10 V at 1.70: a
 * cell the charger holds near full, as the owner's meter read it. No clipped reading has been seen on
 * this unit; an earlier "clipped" note was a misreading of the home-screen icon. At 12 dB the ADC's
 * range ends near 3100 mV at the pin.
 *
 * One reading's kind (bat_kind):
 *   no ADC calibration                          UNCALIBRATED  never trusted: the USB symbol
 *   trimmed spread over BAT_NOISE_PIN_MV        NOISY         a floating node: the USB symbol
 *   V_bat under BAT_ABSENT_BELOW_MV              DEAD          no cell, or a dead one: the USB symbol
 *   [BAT_ABSENT_BELOW_MV, BAT_LOW_BELOW_MV)      LOW_CELL      a cell near its end: red 0 %
 *   [BAT_LOW_BELOW_MV, BAT_OVER_ABOVE_MV]        CELL          its percent from the table
 *   over BAT_OVER_ABOVE_MV, unclipped            OVER          above any LiPo
 *   clipped (raw at full scale)                 CELL_CLIPPED  past the ADC's range
 *
 * An outlier is an OVER or CELL_CLIPPED reading, or one whose V_bat is more than BAT_JUMP_MV from the
 * last accepted reading. Outliers are ignored as a transient until BAT_OUTLIER_CONFIRM in a row; the
 * third and those after are accepted (an over-range one as a full cell at 100 %, a jump as its own
 * value, such as a cell put in or a charger starting). An ignored reading changes nothing: presence,
 * its debounce and the average stay; only the bolt follows the USB host flag.
 *
 * What the status row shows changes after BAT_CONFIRM accepted readings in a row: a battery for a cell
 * reading (LOW_CELL, CELL, accepted over-range), the USB symbol otherwise. The percent is the table of
 * an average of cell readings; when the battery goes, the average and the percent go with it. The
 * bolt: a PC on USB (the host flag) and the accepted reading at BAT_LOW_BELOW_MV or more.
 *
 * On USB the charger holds the cell near 4.1-4.2 V, so the reading cannot show the true charge: with a
 * PC it reads 90-100 % with the bolt, on an adapter (no host flag) just the percent. A unit with no
 * cell on USB read the pin at 2433-2440 mV, 4136-4148 mV here, and shows as a full cell; accepted.
 *
 * Every threshold here is a cell voltage (V_bat), so changing BAT_DIV_NUM / BAT_DIV_DEN moves all of
 * them with the divider; only the clip and the noise limit are at the pin. Every value marked TUNE is
 * a first estimate to be replaced from bench data (`battery hist`, the owner's meter).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- one reading ---- */
#define BAT_SAMPLES           16     /* ADC reads per reading: about 1 ms, some 25 periods of the 25 kHz
                                        backlight PWM */
#define BAT_TRIM              4      /* dropped from each end before the mean and the spread (a quarter,
                                        for PWM edges and spikes) */

/* ---- divider and ADC range (schematic and ESP32-S3 datasheet; board doc Power and Q8) ---- */
#define BAT_DIV_NUM           170    /* TUNE: V_bat = V_pin x BAT_DIV_NUM / BAT_DIV_DEN: 1.68-1.72 measured
                                        on other boards of this family (R26 68k), to be calibrated against
                                        the owner's meter; 133/100 is the schematic's 33k */
#define BAT_DIV_DEN           100
#define BAT_RAW_CLIP          4080   /* raw counts at or above: the 12-bit ADC is at full scale (4095) */
#define BAT_PIN_CLIP_MV       3080   /* TUNE: pin mV at or above: near the 12 dB range's 3100 mV, treated
                                        as clipped before raw saturates */

/* ---- what a reading means ---- */
#define BAT_NOISE_PIN_MV      100    /* TUNE: trimmed spread above this (pin mV) is a floating node; the
                                        USB readings had 0-17 mV, the 2.8" board's floating node 839-1493
                                        counts */
#define BAT_ABSENT_BELOW_MV   2800   /* TUNE: V_bat under this: nothing usable on the node (below a LiPo's
                                        protection cut-off) */
#define BAT_LOW_BELOW_MV      3300   /* TUNE: V_bat under this is a cell near its end: red 0 % (the table's
                                        0 % point); at or above it, with a PC on USB, the bolt */
#define BAT_OVER_ABOVE_MV     4250   /* TUNE: V_bat over this is above any LiPo (4.2 V full, plus margin) */
#define BAT_JUMP_MV           300    /* TUNE: a reading this far or more from the last accepted one is an
                                        outlier: a cell moves a few mV between readings, a charger starting
                                        about 0.4 V, and that is accepted at the third reading */
#define BAT_OUTLIER_CONFIRM   3      /* outliers in a row before they are accepted */
#define BAT_CONFIRM           3      /* accepted readings in a row to change what is shown (15 s at 5 s) */

/* ---- percent ---- */
#define BAT_EMA_N             16     /* the smoothing's time constant in readings (80 s): an exponential
                                        average behind the percent */
#define BAT_PCT_DEADBAND      2      /* the shown percent moves only by this much or more ... */
#define BAT_HYST_MV           8      /* TUNE: ... and only once the smoothed V_bat has moved this far from
                                        where it was when the percent last changed (a 2 % dead band alone
                                        flapped 13 times in 300 readings of +-15 mV noise) */

/* ---- outside power, told from the cell's own voltage ----
 * The board has no charge-status or VBUS pin, and only a computer on the cable can be seen (its USB
 * host). A wall adapter or a power bank is invisible, so the bolt also follows the smoothed V_bat: on
 * outside power it sits on the charger's plateau or climbs, on battery it only ever falls (the
 * 2026-11-08 discharge run fell 0.7 to 2 mV a minute, never rose). The board restarts when the cable
 * goes in or out, so the question is asked afresh at each boot, and the early rule answers it within a
 * few minutes; the slow rule corrects it afterwards. A large change of load (the backlight) clears the
 * samples, since the cell's voltage steps with the load and a step is not a trend. */
#define BAT_TREND_EVERY       6      /* accepted cell readings between trend samples (30 s at 5 s) */
#define BAT_TREND_N           40     /* samples kept: 20 minutes */
#define BAT_TREND_OLD         20     /* the newest half; the samples before it are 10 to 20 minutes old */
#define BAT_EXT_LEVEL_MV      4085   /* TUNE: at or above this the charger is holding the cell (on the
                                        cable it read 4087 to 4146 mV; just unplugged, 4061 to 4074) */
#define BAT_EXT_RISE_MV       2      /* TUNE: above the highest of the old samples by this: charging */
#define BAT_EXT_FALL_MV       4      /* TUNE: below the lowest of the old samples by this: on battery */
#define BAT_EXT_EARLY_N       5      /* samples (2.5 min) before the early rule speaks */
#define BAT_EXT_EARLY_RISE_MV 8      /* TUNE: early rule, against the first sample: charging */
#define BAT_EXT_EARLY_FALL_MV 5      /* TUNE: early rule, against the first sample: on battery */

/* One reading: the trimmed mean of up to BAT_SAMPLES samples. */
typedef struct {
    int  raw;          /* trimmed mean, raw counts (-1 when not known, as in a recorded fixture) */
    int  pin_mv;       /* trimmed mean, calibrated mV at the pin */
    int  spread_mv;    /* trimmed spread, pin mV */
    bool clipped;      /* at or past the top of the ADC's range */
    bool calibrated;   /* the ADC had a calibration scheme (eFuse data); without one mV is a guess */
} bat_reading_t;

typedef enum {
    BAT_KIND_UNCALIBRATED = 0,
    BAT_KIND_NOISY,
    BAT_KIND_DEAD,
    BAT_KIND_LOW_CELL,
    BAT_KIND_CELL,
    BAT_KIND_CELL_CLIPPED,
    BAT_KIND_OVER,
} bat_kind_t;

/* What the status row shows: present false is the USB symbol; pct -1 is unknown. */
typedef struct {
    bool present;
    int  pct;
    bool charging;
} bat_view_t;

typedef struct {
    /* what is shown */
    bool present;              /* a battery (true) or the USB symbol, after the debounce */
    int  streak;               /* accepted readings in a row that disagree with `present` */
    bool charging;             /* the bolt */
    /* outside power from the voltage trend */
    bool ext;                  /* the voltage says outside power is present */
    uint8_t trend_n;           /* samples held in trend[] */
    uint8_t trend_div;         /* accepted cell readings since the last sample */
    int16_t trend[BAT_TREND_N];   /* smoothed V_bat, oldest first, one every BAT_TREND_EVERY readings */
    /* outliers */
    int  outlier_streak;       /* outliers in a row, held at BAT_OUTLIER_CONFIRM */
    bool ignored;              /* the newest reading was ignored as a transient */
    bool have_ref;
    int  ref_mv;               /* V_bat of the last accepted reading with a meaningful voltage */
    int  cell_mv;              /* V_bat of the last accepted reading if it was a cell, else 0 */
    /* percent */
    int  ema_x16;              /* smoothed V_bat x 16, valid when have_ema */
    bool have_ema;
    int  shown_pct;            /* -1 until a battery is shown */
    int  anchor_mv;            /* smoothed V_bat when shown_pct last changed */
    /* the newest reading, for the console */
    bat_kind_t last_kind;
    int  last_vbat_mv;
    int  last_smooth_mv;
} bat_state_t;

/* One sample: true with the raw count and its calibrated pin mV; false when the read or the
 * conversion failed, and then whatever is in *raw and *pin_mv is not a value. */
typedef bool (*bat_sample_fn)(void *ctx, int *raw, int *pin_mv);

/* BAT_SAMPLES samples through fn into one reading; a failed sample is dropped, never used. False,
 * with *out untouched, when fewer than half succeeded. */
bool bat_take(bat_sample_fn fn, void *ctx, bool calibrated, bat_reading_t *out);

/* Reduce n (<= BAT_SAMPLES) raw and calibrated samples to one reading. */
bat_reading_t bat_reduce(const int *raw, const int *pin_mv, int n, bool calibrated);

int bat_vbat_mv(int pin_mv);

/* The cell table, monotonic and clamped: 3300 mV = 0 % up to 4050 mV = 100 %, each point the voltage
 * at which that share of the measured runtime was left (the 2026-11-08 discharge run); the top is
 * flattened so a full cell that sags when USB is pulled stays at 100 %; a clipped reading is 100 %. */
int bat_percent(int vbat_mv, bool clipped);

/* What one reading means on its own (the table at the top of this file). */
bat_kind_t bat_kind(const bat_reading_t *r);
const char *bat_kind_name(bat_kind_t k);

/* A boot: nothing seen, the USB symbol. */
void bat_init(bat_state_t *s);

/* `battery forget`: back to the USB symbol; what is shown starts again from the next readings. */
void bat_forget(bat_state_t *s);

/* The load changed by a lot (the backlight): forget the trend samples, keep what was concluded. */
void bat_trend_reset(bat_state_t *s);

/* Feed one reading and the USB-host flag; fills *view and returns true when it changed. */
bool bat_update(bat_state_t *s, const bat_reading_t *r, bool usb_host, bat_view_t *view);

#ifdef __cplusplus
}
#endif
