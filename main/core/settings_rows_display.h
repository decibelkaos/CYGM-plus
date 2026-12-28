/* Display rows, ids 100-199 (spec D.1). One SS_ROW per line; see settings_schema.h for the columns.
 * display.flip defaults to 1, rotation 270, the way the unit stands (DECISIONS 2026-11-06); a unit with
 * a stored "flip" key keeps it. No include guard: the includer defines SS_ROW. */
/*     id                                export name            type          flags   min  max  def step len storage */
SS_ROW(CYGM_SETTING_DISPLAY_UNITS_MMOL,  "display.units_mmol",  CYGM_ST_BOOL, SF_EXP,   0,   1,   0,  1, 0, SS_KEY("glu_mmol"))
SS_ROW(CYGM_SETTING_DISPLAY_CLOCK_24H,   "display.clock_24h",   CYGM_ST_BOOL, SF_EXP,   0,   1,   0,  1, 0, SS_TIMEKEY("format_24hr"))
SS_ROW(CYGM_SETTING_DISPLAY_DATE_DMY,    "display.date_dmy",    CYGM_ST_BOOL, SF_EXP,   0,   1,   0,  1, 0, SS_KEY("date_dmy"))
SS_ROW(CYGM_SETTING_DISPLAY_TEMP_C,      "display.temp_c",      CYGM_ST_BOOL, SF_EXP,   0,   1,   0,  1, 0, SS_KEY("temp_celsius"))
SS_ROW(CYGM_SETTING_DISPLAY_HOME_LAYOUT, "display.home_layout", CYGM_ST_ENUM, SF_EXP,   0,   1,   0,  1, 0, SS_KEY("home_layout"))
SS_ROW(CYGM_SETTING_DISPLAY_CHART_RANGE, "display.chart_range", CYGM_ST_ENUM, SF_EXP,   0,   3,   0,  1, 0, SS_KEY("chart_range"))
SS_ROW(CYGM_SETTING_DISPLAY_BRIGHTNESS,  "display.brightness",  CYGM_ST_INT,  SF_EXP,   5, 100,  80,  5, 0, SS_KEY("brightness"))
SS_ROW(CYGM_SETTING_DISPLAY_FLIP,        "display.flip",        CYGM_ST_BOOL, SF_EXP,   0,   1,   1,  1, 0, SS_KEY("flip"))
SS_ROW(CYGM_SETTING_DISPLAY_NIGHT,       "display.night",       CYGM_ST_BOOL, SF_EXP,   0,   1,   0,  1, 0, SS_KEY("night"))
SS_ROW(CYGM_SETTING_DISPLAY_NIGHT_BRIGHTNESS, "display.night_brightness", CYGM_ST_INT, SF_EXP, 5, 100, 15, 5, 0, SS_KEY("night_bri"))
SS_ROW(CYGM_SETTING_DISPLAY_NIGHT_COLOR, "display.night_color", CYGM_ST_ENUM, SF_EXP,   0,   5,   0,  1, 0, SS_KEY("night_col"))
