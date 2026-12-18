#include "remote_log.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#include "mqtt_link.h"
#include "mqtt_msg.h"
#include "wallclock.h"

#define QUEUE_LEN 8
#define TAG_MAX 16
#define TEXT_MAX 160
/* Hasta BURST mensajes seguidos; después, uno cada REFILL_US. */
#define BURST 10
#define REFILL_US (6 * 1000 * 1000)

typedef struct {
    double ts;
    rlog_level_t level;
    char tag[TAG_MAX];
    char text[TEXT_MAX];
} entry_t;

static const char *TAG = "rlog";
static const char *const LEVEL_NAMES[] = {"debug", "info", "warning", "error"};

static QueueHandle_t s_queue;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_dropped;
/* Solo los usa rlog_flush(), desde una única tarea. */
static uint32_t s_tokens = BURST;
static int64_t s_refill_us;

void rlog_init(void)
{
    if (s_queue == NULL) {
        s_queue = xQueueCreate(QUEUE_LEN, sizeof(entry_t));
    }
}

void rlog(rlog_level_t level, const char *tag, const char *fmt, ...)
{
    if ((unsigned)level > RLOG_ERROR) {
        level = RLOG_ERROR;
    }
    entry_t e = {.ts = wallclock_now(), .level = level};
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(e.text, sizeof(e.text), fmt, ap);
    va_end(ap);
    snprintf(e.tag, sizeof(e.tag), "%s", tag);

    static const esp_log_level_t local[] = {ESP_LOG_DEBUG, ESP_LOG_INFO, ESP_LOG_WARN, ESP_LOG_ERROR};
    ESP_LOG_LEVEL(local[level], tag, "%s", e.text);

    if (s_queue != NULL && xQueueSend(s_queue, &e, 0) != pdTRUE) {
        taskENTER_CRITICAL(&s_lock);
        s_dropped++;
        taskEXIT_CRITICAL(&s_lock);
    }
}

static bool take_token(void)
{
    const int64_t now = esp_timer_get_time();
    while (s_tokens < BURST && now - s_refill_us >= REFILL_US) {
        s_tokens++;
        s_refill_us += REFILL_US;
    }
    if (s_tokens == BURST) {
        s_refill_us = now;
    }
    if (s_tokens == 0) {
        return false;
    }
    s_tokens--;
    return true;
}

static void publish(double ts, rlog_level_t level, const char *tag, const char *text)
{
    char *json = mqtt_msg_log(ts, LEVEL_NAMES[level], tag, text);
    if (json != NULL) {
        mqtt_link_publish("log", json, 1, false);
        mqtt_msg_free(json);
    }
}

void rlog_flush(void)
{
    if (s_queue == NULL || !mqtt_link_is_connected()) {
        return;
    }
    entry_t e;
    while (uxQueueMessagesWaiting(s_queue) > 0 && take_token()) {
        uint32_t dropped;
        taskENTER_CRITICAL(&s_lock);
        dropped = s_dropped;
        s_dropped = 0;
        taskEXIT_CRITICAL(&s_lock);
        if (dropped > 0) {
            char text[64];
            snprintf(text, sizeof(text), "se descartaron %" PRIu32 " mensajes de log", dropped);
            publish(wallclock_now(), RLOG_WARNING, TAG, text);
            continue;
        }
        if (xQueueReceive(s_queue, &e, 0) == pdTRUE) {
            publish(e.ts, e.level, e.tag, e.text);
        }
    }
}
