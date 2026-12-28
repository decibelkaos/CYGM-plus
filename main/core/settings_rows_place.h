/* Place rows, ids 200-299 (spec D.1). The chosen place itself goes through cygm_ops.h; place.name
 * is its read-only view. No include guard: the includer defines SS_ROW. */
/*     id                              export name          type          flags   min max def step len storage */
SS_ROW(CYGM_SETTING_PLACE_TIMEZONE,    "place.timezone",    CYGM_ST_STR,  SF_EXP,   0,  0,  0,  0, 63, SS_TIMEKEY("timezone"))
SS_ROW(CYGM_SETTING_PLACE_WEATHER_MIN, "place.weather_min", CYGM_ST_ENUM, SF_EXP,   0,  2,  0,  1,  0, SS_WXMIN("weather_int"))
SS_ROW(CYGM_SETTING_PLACE_NAME,        "place.name",        CYGM_ST_STR,  SF_RO,    0,  0,  0,  0, 63, SS_KEYSTR("wx_location"))
