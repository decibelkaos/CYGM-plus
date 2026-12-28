#include "net_lock.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

static SemaphoreHandle_t s_net_mutex;

void net_lock_init(void)
{
    if (s_net_mutex == NULL) s_net_mutex = xSemaphoreCreateMutex();
}

bool net_lock_take(uint32_t timeout_ms)
{
    return s_net_mutex != NULL && xSemaphoreTake(s_net_mutex, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

void net_lock_give(void)
{
    xSemaphoreGive(s_net_mutex);
}

bool net_lock_held_by_me(void)
{
    return s_net_mutex != NULL && xSemaphoreGetMutexHolder(s_net_mutex) == xTaskGetCurrentTaskHandle();
}
