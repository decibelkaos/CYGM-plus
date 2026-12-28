/* System rows, ids 500-599 (spec D.1). Device state, so none is exported. No include guard: the
 * includer defines SS_ROW. */
/*     id                                 export name              type          flags min  max def step len storage */
SS_ROW(CYGM_SETTING_SYSTEM_SETUP_STEP,    "system.setup_step",     CYGM_ST_INT,  0,     0, 255,  0,  1,  0, SS_KEY("setup_step"))
SS_ROW(CYGM_SETTING_SYSTEM_DISCLAIMER_OK, "system.disclaimer_ok",  CYGM_ST_BOOL, 0,     0,   1,  0,  1,  0, SS_KEY("disclaim_ok"))
SS_ROW(CYGM_SETTING_SYSTEM_SEEN_VERSION,  "system.seen_version",   CYGM_ST_STR,  0,     0,   0,  0,  0, 31, SS_KEYSTR("seen_ver"))
SS_ROW(CYGM_SETTING_SYSTEM_VOICE_VOLUME,  "system.voice_volume",   CYGM_ST_INT,  0,    10, 100, 100, 10, 0, SS_KEY("voice_vol"))
SS_ROW(CYGM_SETTING_SYSTEM_BETA_UPDATES,  "system.beta_updates",   CYGM_ST_BOOL, 0,     0,   1,  0,  1,  0, SS_KEY("beta_upd"))
SS_ROW(CYGM_SETTING_SYSTEM_SD_LOGGING,    "system.sd_logging",     CYGM_ST_BOOL, 0,     0,   1,  1,  1,  0, SS_KEY("sd_log"))
