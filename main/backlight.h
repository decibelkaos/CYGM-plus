#pragma once

#include "esp_err.h"

/* LEDC PWM on the backlight pin, starting at 0 %, and the policy timer (backlight_policy.h) that
 * owns the level from then on. */
esp_err_t backlight_init(void);
/* An explicit level (main's boot level, the `bl` command): it becomes the policy's day level and is
 * applied now unless the alarm boost or a preview outranks it. Logged with the duty written. */
void backlight_set(int percent);
/* The percent last written to the PWM. */
int backlight_get(void);
/* The policy's writer: 0..100 to the PWM, no log, no wait. Only backlight_policy.c calls it. */
void backlight_write(int percent);
