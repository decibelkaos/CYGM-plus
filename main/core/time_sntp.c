#include "time_sntp.h"

#include <stdlib.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_sntp.h"
#include "sdkconfig.h"
#include "tz_rules.h"

static const char *TAG = "TIME";

static void on_sync(struct timeval *tv)
{
    struct tm t;
    time_t now = tv->tv_sec;
    localtime_r(&now, &t);
    ESP_LOGI(TAG, "Time synchronized: %04d-%02d-%02d %02d:%02d:%02d", t.tm_year + 1900, t.tm_mon + 1,
             t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
}

void time_sntp_start(void)
{
    if (esp_sntp_enabled()) {
        ESP_LOGI(TAG, "SNTP already running, restarting");
        esp_sntp_stop();
    }
    esp_sntp_setoperatingmode(SNTP_OPMODE_POLL);
    // lwIP keeps only CONFIG_LWIP_SNTP_MAX_SERVERS slots; report what was armed.
    static const char *const servers[] = {"pool.ntp.org", "time.google.com", "time.nist.gov"};
    int armed = 0;
    for (int i = 0; i < (int)(sizeof(servers) / sizeof(servers[0])) && i < CONFIG_LWIP_SNTP_MAX_SERVERS; i++) {
        esp_sntp_setservername(i, servers[i]);
        armed++;
    }
    esp_sntp_set_time_sync_notification_cb(on_sync);
    esp_sntp_init();
    ESP_LOGI(TAG, "SNTP started with %d server%s", armed, armed == 1 ? "" : "s");
}

void time_apply_tz(const char *iana, bool have_coords, float lon)
{
    const char *posix = tz_posix_for(iana, have_coords, lon);
    setenv("TZ", posix, 1);
    tzset();
    ESP_LOGI(TAG, "Timezone set: %s -> %s", iana ? iana : "(none)", posix);
}

bool time_synced(void)
{
    return tz_time_plausible(time(NULL));
}
