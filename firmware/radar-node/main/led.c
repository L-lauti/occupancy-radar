#include "led.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#define BLINK_PERIOD_US (125 * 1000)

static const char *TAG = "led";

#if CONFIG_RADAR_NODE_LED_GPIO >= 0

static esp_timer_handle_t s_timer;
static uint32_t s_toggles_left;
static bool s_on;

static void set_led(bool on)
{
    s_on = on;
    const int level = on ? 1 : 0;
#if CONFIG_RADAR_NODE_LED_ACTIVE_LOW
    gpio_set_level(CONFIG_RADAR_NODE_LED_GPIO, !level);
#else
    gpio_set_level(CONFIG_RADAR_NODE_LED_GPIO, level);
#endif
}

static void blink_cb(void *arg)
{
    (void)arg;
    if (s_toggles_left == 0) {
        esp_timer_stop(s_timer);
        set_led(false);
        return;
    }
    s_toggles_left--;
    set_led(!s_on);
}

void led_init(void)
{
    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_RADAR_NODE_LED_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    const esp_timer_create_args_t args = {.callback = blink_cb, .name = "led_blink"};
    if (gpio_config(&io) != ESP_OK || esp_timer_create(&args, &s_timer) != ESP_OK) {
        ESP_LOGW(TAG, "led_init_failed gpio=%d", CONFIG_RADAR_NODE_LED_GPIO);
        s_timer = NULL;
        return;
    }
    set_led(false);
}

bool led_available(void)
{
    return s_timer != NULL;
}

bool led_identify(uint32_t duration_ms)
{
    if (s_timer == NULL) {
        return false;
    }
    esp_timer_stop(s_timer);
    s_toggles_left = (uint32_t)((uint64_t)duration_ms * 1000 / BLINK_PERIOD_US);
    return esp_timer_start_periodic(s_timer, BLINK_PERIOD_US) == ESP_OK;
}

#else

void led_init(void)
{
    ESP_LOGI(TAG, "led_disabled");
}

bool led_available(void)
{
    return false;
}

bool led_identify(uint32_t duration_ms)
{
    (void)duration_ms;
    return false;
}

#endif
