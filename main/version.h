/*
 * Firmware version, the one place it is set. The top-level CMakeLists.txt parses the five fields
 * below into PROJECT_VER (the app descriptor's version) and stops the build if it cannot, so keep
 * each one a single #define on its own line in this form. Bump on every build that ships changed
 * behaviour; two binaries must never report the same string.
 */
#pragma once

// Version format: major.minor.patch.YYYY-MM-DD.stage
#define CYGM_VERSION_MAJOR 2
#define CYGM_VERSION_MINOR 0
#define CYGM_VERSION_PATCH 40
#define CYGM_VERSION_DATE "2026-12-04"
#define CYGM_VERSION_STAGE "Release"  // "Alpha", "Beta", or "Release"

// Full version string, assembled from the fields above: "2.0.1.2026-11-05.Beta"
#define CYGM_VERSION_STR_(x) #x
#define CYGM_VERSION_STR(x) CYGM_VERSION_STR_(x)
#define CYGM_VERSION_STRING                                                                          \
    CYGM_VERSION_STR(CYGM_VERSION_MAJOR) "." CYGM_VERSION_STR(CYGM_VERSION_MINOR) "."                \
    CYGM_VERSION_STR(CYGM_VERSION_PATCH) "." CYGM_VERSION_DATE "." CYGM_VERSION_STAGE
