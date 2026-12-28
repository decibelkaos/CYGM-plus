/* Alarm rows, ids 300-499 (spec D.1), stored in the cgm_alarms and alarm_ext blobs. Tier map:
 * urgent high = high_alarm, high = high_warning, low = low_warning; the urgent low is one control
 * over low_alarm and the floor (G4). The four thresholds each take the whole reading range, 40-400 mg/dL
 * (DECISIONS 2026-11-06); their order (urgent low < low < high < urgent high, 10 mg/dL apart) is the
 * editors' rule, almui_tier_bounds(), not a row range. No include guard: the includer defines SS_ROW. */
#define SF_ALM (SF_EXP | SF_LOCK)
/*     id                                       export name                    type          flags                       min   max  def step len storage */
SS_ROW(CYGM_SETTING_ALARM_URGENT_LOW_MGDL,       "alarm.urgent_low.mgdl",       CYGM_ST_INT,  SF_ALM | SF_GLU | SF_SAFE,   40,  400,  55,  1, 0, SS_URGENTLOW)
SS_ROW(CYGM_SETTING_ALARM_URGENT_LOW_TONE,       "alarm.urgent_low.tone",       CYGM_ST_ENUM, SF_ALM,                       0,   27,   2,  1, 0, SS_TIERF(SS_T_URGENT_LOW, SS_F_TONE))

SS_ROW(CYGM_SETTING_ALARM_LOW_ON,                "alarm.low.on",                CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_TIERF(SS_T_LOW, SS_F_ON))
SS_ROW(CYGM_SETTING_ALARM_LOW_MGDL,              "alarm.low.mgdl",              CYGM_ST_INT,  SF_ALM | SF_GLU,             40,  400,  80,  1, 0, SS_TIERF(SS_T_LOW, SS_F_MGDL))
SS_ROW(CYGM_SETTING_ALARM_LOW_SOUND,             "alarm.low.sound",             CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_TIERF(SS_T_LOW, SS_F_SOUND))
SS_ROW(CYGM_SETTING_ALARM_LOW_TONE,              "alarm.low.tone",              CYGM_ST_ENUM, SF_ALM,                       0,   27,   3,  1, 0, SS_TIERF(SS_T_LOW, SS_F_TONE))
SS_ROW(CYGM_SETTING_ALARM_LOW_VOLUME,            "alarm.low.volume",            CYGM_ST_INT,  SF_ALM,                      10,  100,  60,  5, 0, SS_TIERF(SS_T_LOW, SS_F_VOLUME))
SS_ROW(CYGM_SETTING_ALARM_LOW_KEEP,              "alarm.low.keep",              CYGM_ST_BOOL, SF_ALM,                       0,    1,   0,  1, 0, SS_MASKB(CYGM_PERSIST_LOW_WARNING))
SS_ROW(CYGM_SETTING_ALARM_LOW_FLASH,             "alarm.low.flash",             CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_TIERF(SS_T_LOW, SS_F_FLASH))

SS_ROW(CYGM_SETTING_ALARM_HIGH_ON,               "alarm.high.on",               CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_TIERF(SS_T_HIGH, SS_F_ON))
SS_ROW(CYGM_SETTING_ALARM_HIGH_MGDL,             "alarm.high.mgdl",             CYGM_ST_INT,  SF_ALM | SF_GLU,             40,  400, 180,  1, 0, SS_TIERF(SS_T_HIGH, SS_F_MGDL))
SS_ROW(CYGM_SETTING_ALARM_HIGH_SOUND,            "alarm.high.sound",            CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_TIERF(SS_T_HIGH, SS_F_SOUND))
SS_ROW(CYGM_SETTING_ALARM_HIGH_TONE,             "alarm.high.tone",             CYGM_ST_ENUM, SF_ALM,                       0,   27,   3,  1, 0, SS_TIERF(SS_T_HIGH, SS_F_TONE))
SS_ROW(CYGM_SETTING_ALARM_HIGH_VOLUME,           "alarm.high.volume",           CYGM_ST_INT,  SF_ALM,                      10,  100,  60,  5, 0, SS_TIERF(SS_T_HIGH, SS_F_VOLUME))
SS_ROW(CYGM_SETTING_ALARM_HIGH_KEEP,             "alarm.high.keep",             CYGM_ST_BOOL, SF_ALM,                       0,    1,   0,  1, 0, SS_MASKB(CYGM_PERSIST_HIGH_WARNING))
SS_ROW(CYGM_SETTING_ALARM_HIGH_FLASH,            "alarm.high.flash",            CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_TIERF(SS_T_HIGH, SS_F_FLASH))

SS_ROW(CYGM_SETTING_ALARM_URGENT_HIGH_ON,        "alarm.urgent_high.on",        CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_TIERF(SS_T_URGENT_HIGH, SS_F_ON))
SS_ROW(CYGM_SETTING_ALARM_URGENT_HIGH_MGDL,      "alarm.urgent_high.mgdl",      CYGM_ST_INT,  SF_ALM | SF_GLU,             40,  400, 250,  1, 0, SS_TIERF(SS_T_URGENT_HIGH, SS_F_MGDL))
SS_ROW(CYGM_SETTING_ALARM_URGENT_HIGH_SOUND,     "alarm.urgent_high.sound",     CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_TIERF(SS_T_URGENT_HIGH, SS_F_SOUND))
SS_ROW(CYGM_SETTING_ALARM_URGENT_HIGH_TONE,      "alarm.urgent_high.tone",      CYGM_ST_ENUM, SF_ALM,                       0,   27,   2,  1, 0, SS_TIERF(SS_T_URGENT_HIGH, SS_F_TONE))
SS_ROW(CYGM_SETTING_ALARM_URGENT_HIGH_VOLUME,    "alarm.urgent_high.volume",    CYGM_ST_INT,  SF_ALM,                      10,  100,  80,  5, 0, SS_TIERF(SS_T_URGENT_HIGH, SS_F_VOLUME))
SS_ROW(CYGM_SETTING_ALARM_URGENT_HIGH_KEEP,      "alarm.urgent_high.keep",      CYGM_ST_BOOL, SF_ALM,                       0,    1,   0,  1, 0, SS_MASKB(CYGM_PERSIST_HIGH_ALARM))
SS_ROW(CYGM_SETTING_ALARM_URGENT_HIGH_FLASH,     "alarm.urgent_high.flash",     CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_TIERF(SS_T_URGENT_HIGH, SS_F_FLASH))

SS_ROW(CYGM_SETTING_ALARM_QUIET_ON,              "alarm.quiet.on",              CYGM_ST_BOOL, SF_ALM,                       0,    1,   0,  1, 0, SS_EXTB(quiet_enabled))
SS_ROW(CYGM_SETTING_ALARM_QUIET_START,           "alarm.quiet.start",           CYGM_ST_INT,  SF_ALM | SF_MIN,              0, 1435, 1320, 5, 0, SS_QUIETM(quiet_start_hour))
SS_ROW(CYGM_SETTING_ALARM_QUIET_END,             "alarm.quiet.end",             CYGM_ST_INT,  SF_ALM | SF_MIN,              0, 1435, 420,  5, 0, SS_QUIETM(quiet_end_hour))
SS_ROW(CYGM_SETTING_ALARM_SNOOZE_MIN,            "alarm.snooze_min",            CYGM_ST_INT,  SF_ALM,                       5,  120,  30,  5, 0, SS_EXTB(snooze_default_min))
SS_ROW(CYGM_SETTING_ALARM_ESCALATE_ON,           "alarm.escalate.on",           CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_EXTB(escalate_enabled))
SS_ROW(CYGM_SETTING_ALARM_ESCALATE_STEP_MIN,     "alarm.escalate.step_min",     CYGM_ST_INT,  SF_ALM,                       1,   30,   3,  1, 0, SS_EXTB(escalate_step_min))
SS_ROW(CYGM_SETTING_ALARM_ESCALATE_MAX,          "alarm.escalate.max",          CYGM_ST_INT,  SF_ALM,                      10,  100, 100, 10, 0, SS_EXTB(escalate_max_volume))
SS_ROW(CYGM_SETTING_ALARM_REPEAT_AFTER_MIN,      "alarm.repeat_after_min",      CYGM_ST_INT,  SF_ALM,                       5,  120,  30,  5, 0, SS_EXTB(suppress_min))
SS_ROW(CYGM_SETTING_ALARM_GAP_ON,                "alarm.gap.on",                CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_EXTB(gap_enabled))
SS_ROW(CYGM_SETTING_ALARM_GAP_MIN,               "alarm.gap.min",               CYGM_ST_INT,  SF_ALM,                      10,   60,  20,  5, 0, SS_EXTB(gap_minutes))
SS_ROW(CYGM_SETTING_ALARM_GAP_TONE,              "alarm.gap.tone",              CYGM_ST_ENUM, SF_ALM,                       0,   27,   9,  1, 0, SS_EXTB(gap_tone))
SS_ROW(CYGM_SETTING_ALARM_GAP_VOLUME,            "alarm.gap.volume",            CYGM_ST_INT,  SF_ALM,                      10,  100,  70, 10, 0, SS_EXTB(gap_volume))
SS_ROW(CYGM_SETTING_ALARM_GAP_NIGHT_AUDIBLE_MIN, "alarm.gap.night_audible_min", CYGM_ST_INT,  SF_ALM,                       0,  120,  30, 10, 0, SS_EXTB_OR0(gap_night_audible_min, 20))
SS_ROW(CYGM_SETTING_ALARM_PREDICT_ON,            "alarm.predict.on",            CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_EXTB(predict_enabled))
SS_ROW(CYGM_SETTING_ALARM_PREDICT_HORIZON,       "alarm.predict.horizon",       CYGM_ST_INT,  SF_ALM,                       5,   45,  20,  5, 0, SS_EXTB(predict_horizon_min))
SS_ROW(CYGM_SETTING_ALARM_PREDICT_SOUND,         "alarm.predict.sound",         CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_EXTNOT(predict_muted))
SS_ROW(CYGM_SETTING_ALARM_PREDICT_TONE,          "alarm.predict.tone",          CYGM_ST_ENUM, SF_ALM,                       0,   27,   3,  1, 0, SS_EXTB(predict_tone))
SS_ROW(CYGM_SETTING_ALARM_PREDICT_VOLUME,        "alarm.predict.volume",        CYGM_ST_INT,  SF_ALM,                      10,  100,  60,  5, 0, SS_EXTB(predict_volume))
SS_ROW(CYGM_SETTING_ALARM_RATE_ON,               "alarm.rate.on",               CYGM_ST_BOOL, SF_ALM,                       0,    1,   0,  1, 0, SS_EXTB(rate_enabled))
SS_ROW(CYGM_SETTING_ALARM_RATE_X10,              "alarm.rate.x10",              CYGM_ST_INT,  SF_ALM,                      10,   60,  30,  1, 0, SS_EXTB(rate_threshold_x10))
SS_ROW(CYGM_SETTING_ALARM_UNATTENDED_ON,         "alarm.unattended.on",         CYGM_ST_BOOL, SF_ALM,                       0,    1,   1,  1, 0, SS_EXTNOT(auto_snooze_disabled))
#undef SF_ALM
