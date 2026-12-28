/*
 * The network lock. Every TLS or HTTP operation, and every use of a provider's connection
 * state, happens with this lock held by the calling task.
 *
 * Why it is enforced rather than documented: in the shipped firmware the boot sign-in ran
 * without it while other tasks closed the Dexcom client to free memory, and a close during an
 * in-flight request was a use-after-free (two LoadProhibited panics on 1.1.13). Here every
 * provider entry point calls NET_LOCK_ASSERT(), so a call from a task that does not hold the
 * lock stops the firmware with a log line naming the function instead of corrupting memory.
 * The core's network task is the only caller of any provider in this firmware.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "esp_log.h"

#ifdef __cplusplus
extern "C" {
#endif

void net_lock_init(void);
bool net_lock_take(uint32_t timeout_ms);
void net_lock_give(void);
bool net_lock_held_by_me(void);

#define NET_LOCK_ASSERT() do { \
    if (!net_lock_held_by_me()) { \
        ESP_LOGE("NET_LOCK", "%s called without the network lock", __func__); \
        abort(); \
    } \
} while (0)

#ifdef __cplusplus
}
#endif
