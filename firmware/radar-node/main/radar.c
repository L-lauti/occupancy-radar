/*
 * Tarea del radar: lee la UART1, separa las tramas con el parser de
 * components/ld2450, publica el último reporte en un buzón de un elemento y
 * encola todos para la lógica de ocupación, que necesita ver cada trama.
 * Solo esta tarea toca la UART y el parser; los demás leen el buzón, la cola
 * y los contadores, y le piden cosas al radar (reiniciarlo, apagar el
 * Bluetooth) por otra cola.
 */
#include "radar.h"

#include <inttypes.h>
#include <string.h>

#include "driver/uart.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "remote_log.h"

#define RADAR_UART UART_NUM_1
/* El radar manda unos 300 B/s; 1 KB alcanza para varios segundos sin leer. */
#define RX_BUF_SIZE 1024
#define READ_CHUNK 64
#define READ_TIMEOUT_MS 50
#define ACK_TIMEOUT_MS 500
/* Sin tramas válidas durante este tiempo, el radar se considera callado. */
#define SILENCE_US (2 * 1000 * 1000)
#define TASK_STACK 4096
#define TASK_PRIORITY 5
/* El publisher saca los reportes cada 100 ms; 16 son un segundo y medio de margen si se atrasa. */
#define REPORT_QUEUE_LEN 16

static const char *TAG = "radar";

typedef enum {
    REQ_RESTART,
    REQ_BLUETOOTH_OFF,
    REQ_BLUETOOTH_ON,
} radar_request_t;

static QueueHandle_t s_latest;
static QueueHandle_t s_reports;
static ld2450_parser_t s_parser;
static portMUX_TYPE s_stats_lock = portMUX_INITIALIZER_UNLOCKED;
static radar_stats_t s_stats;
static uint8_t s_last_count = UINT8_MAX;

/* Pedidos de otras tareas: uno a la vez (s_req_lock), el resultado vuelve por s_req_done. */
static QueueHandle_t s_requests;
static SemaphoreHandle_t s_req_lock;
static SemaphoreHandle_t s_req_done;
static volatile bool s_req_ok;

static void log_report(const ld2450_report_t *report)
{
    for (unsigned i = 0; i < LD2450_MAX_TARGETS; ++i) {
        if ((report->present_mask & (1u << i)) == 0) {
            continue;
        }
        const ld2450_target_t *t = &report->targets[i];
        ESP_LOGI(TAG, "target slot=%u x_mm=%d y_mm=%d speed_cm_s=%d res_mm=%u", i, t->x_mm, t->y_mm,
                 t->speed_cm_s, t->resolution_mm);
    }
}

static void handle_report(const ld2450_report_t *report)
{
    const radar_sample_t sample = {.report = *report, .timestamp_us = esp_timer_get_time()};
    xQueueOverwrite(s_latest, &sample);
    if (xQueueSend(s_reports, &sample, 0) != pdTRUE) {
        /* Llena: se pierde la más vieja. La lógica de ocupación tolera tramas perdidas, no tramas viejas. */
        radar_sample_t oldest;
        xQueueReceive(s_reports, &oldest, 0);
        xQueueSend(s_reports, &sample, 0);
        taskENTER_CRITICAL(&s_stats_lock);
        s_stats.overruns++;
        taskEXIT_CRITICAL(&s_stats_lock);
    }

    if (report->count != s_last_count) {
        ESP_LOGI(TAG, "count=%u prev=%d", report->count, s_last_count == UINT8_MAX ? -1 : s_last_count);
        log_report(report);
        s_last_count = report->count;
    }
}

/*
 * Lee lo que haya en la UART (hasta READ_TIMEOUT_MS) y procesa las tramas.
 * Si llega el ACK del comando `wait_cmd`, lo copia en `ack` y devuelve true.
 */
static bool pump(uint16_t wait_cmd, ld2450_ack_t *ack)
{
    uint8_t buf[READ_CHUNK];
    const int n = uart_read_bytes(RADAR_UART, buf, sizeof(buf), pdMS_TO_TICKS(READ_TIMEOUT_MS));
    if (n <= 0) {
        return false;
    }

    bool got_ack = false;
    size_t off = 0;
    ld2450_frame_t frame;
    do {
        off += ld2450_parser_feed(&s_parser, buf + off, (size_t)n - off, &frame);
        if (frame.type == LD2450_FRAME_REPORT) {
            handle_report(&frame.report);
        } else if (frame.type == LD2450_FRAME_ACK) {
            if (ack != NULL && frame.ack.command == wait_cmd) {
                *ack = frame.ack;
                got_ack = true;
            } else {
                ESP_LOGW(TAG, "ack_unexpected cmd=0x%04X status=%u", frame.ack.command, frame.ack.status);
            }
        }
    } while (frame.type != LD2450_FRAME_NONE);

    taskENTER_CRITICAL(&s_stats_lock);
    s_stats.parser = s_parser.stats;
    s_stats.uart_bytes += (uint32_t)n;
    taskEXIT_CRITICAL(&s_stats_lock);
    return got_ack;
}

/* Manda un comando y espera su ACK. Las tramas de reporte que lleguen mientras tanto se procesan igual. */
static bool command(uint16_t cmd, const uint8_t *value, size_t value_len, ld2450_ack_t *ack)
{
    uint8_t frame[LD2450_CMD_MAX_LEN];
    const size_t len = ld2450_build_command(cmd, value, value_len, frame, sizeof(frame));
    if (len == 0 || uart_write_bytes(RADAR_UART, frame, len) != (int)len) {
        return false;
    }
    const int64_t deadline = esp_timer_get_time() + (int64_t)ACK_TIMEOUT_MS * 1000;
    while (esp_timer_get_time() < deadline) {
        esp_task_wdt_reset();
        if (pump(cmd, ack)) {
            if (ack->status != 0) {
                ESP_LOGW(TAG, "command_rejected cmd=0x%04X status=%u", cmd, ack->status);
                return false;
            }
            return true;
        }
    }
    ESP_LOGW(TAG, "command_timeout cmd=0x%04X", cmd);
    return false;
}

static bool enable_config(void)
{
    ld2450_ack_t ack;
    const uint8_t enable[] = {0x01, 0x00};
    return command(LD2450_CMD_ENABLE_CONFIG, enable, sizeof(enable), &ack);
}

#if !CONFIG_RADAR_NODE_FAKE_RADAR
static void query_firmware_version(void)
{
    ld2450_ack_t ack;
    if (!enable_config()) {
        rlog(RLOG_WARNING, TAG, "el radar no responde: revisar cables (TX del radar a GPIO%d) y baudios",
             CONFIG_RADAR_NODE_LD2450_RX_GPIO);
        return;
    }
    char version[LD2450_FW_VERSION_BUF_SIZE];
    if (command(LD2450_CMD_READ_FIRMWARE, NULL, 0, &ack) &&
        ld2450_ack_firmware_version(&ack, version, sizeof(version))) {
        ESP_LOGI(TAG, "radar_fw version=%s", version);
    }
    if (!command(LD2450_CMD_END_CONFIG, NULL, 0, &ack)) {
        ESP_LOGW(TAG, "end_config_failed: el radar puede quedar sin reportar hasta reiniciarlo");
    }
}
#endif

/* Después de un reinicio el radar vuelve solo al modo normal: no hace falta cerrar la configuración. */
static bool handle_request(radar_request_t req)
{
    ld2450_ack_t ack;
    if (!enable_config()) {
        return false;
    }
    if (req == REQ_BLUETOOTH_OFF || req == REQ_BLUETOOTH_ON) {
        const uint8_t value[] = {req == REQ_BLUETOOTH_ON ? 0x01 : 0x00, 0x00};
        if (!command(LD2450_CMD_BLUETOOTH, value, sizeof(value), &ack)) {
            command(LD2450_CMD_END_CONFIG, NULL, 0, &ack);
            return false;
        }
    }
    if (!command(LD2450_CMD_RESTART, NULL, 0, &ack)) {
        command(LD2450_CMD_END_CONFIG, NULL, 0, &ack);
        return false;
    }
    ESP_LOGI(TAG, "radar_restarted request=%d", (int)req);
    return true;
}

#if CONFIG_RADAR_NODE_FAKE_RADAR
#define FAKE_PERIOD_MS 100
#define FAKE_CYCLE_MS 30000
#define FAKE_WALK_MS 5000
#define FAKE_STAY_MS 10000
#define FAKE_NEAR_MM 1000
#define FAKE_FAR_MM 4000

/*
 * Radar simulado para la placa de pruebas (RADAR_NODE_FAKE_RADAR): una trama
 * cada 100 ms con una persona que entra caminando desde 4 m, se queda 10 s y
 * sale, y 10 s sin nadie. Pasa por handle_report() como una trama de verdad.
 */
static void fake_pump(void)
{
    vTaskDelay(pdMS_TO_TICKS(FAKE_PERIOD_MS));
    const int32_t t = (int32_t)((esp_timer_get_time() / 1000) % FAKE_CYCLE_MS);
    const int32_t span = FAKE_FAR_MM - FAKE_NEAR_MM;
    const int16_t walk_cm_s = (int16_t)(span / 10 * 1000 / FAKE_WALK_MS);
    ld2450_report_t report = {0};
    int32_t y = -1;
    int16_t speed = 0;
    if (t < FAKE_WALK_MS) {
        y = FAKE_FAR_MM - span * t / FAKE_WALK_MS;
        speed = (int16_t)-walk_cm_s;
    } else if (t < FAKE_WALK_MS + FAKE_STAY_MS) {
        y = FAKE_NEAR_MM;
    } else if (t < 2 * FAKE_WALK_MS + FAKE_STAY_MS) {
        y = FAKE_NEAR_MM + span * (t - FAKE_WALK_MS - FAKE_STAY_MS) / FAKE_WALK_MS;
        speed = walk_cm_s;
    }
    if (y > 0) {
        report.targets[0] = (ld2450_target_t){.x_mm = 200, .y_mm = (int16_t)y, .speed_cm_s = speed, .resolution_mm = 360};
        report.present_mask = 1;
        report.count = 1;
    }
    s_parser.stats.reports++;
    taskENTER_CRITICAL(&s_stats_lock);
    s_stats.parser = s_parser.stats;
    taskEXIT_CRITICAL(&s_stats_lock);
    handle_report(&report);
}
#endif

static void radar_task(void *arg)
{
    (void)arg;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
#if CONFIG_RADAR_NODE_FAKE_RADAR
    rlog(RLOG_WARNING, TAG, "radar simulado: los conteos son de prueba");
#else
    query_firmware_version();
#endif

    int64_t last_frame_us = esp_timer_get_time();
    bool silent = false;
    for (;;) {
        esp_task_wdt_reset();
        radar_request_t req;
        if (xQueueReceive(s_requests, &req, 0) == pdTRUE) {
            s_req_ok = handle_request(req);
            xSemaphoreGive(s_req_done);
        }
        const uint32_t before = s_parser.stats.reports;
#if CONFIG_RADAR_NODE_FAKE_RADAR
        fake_pump();
#else
        pump(0, NULL);
#endif
        const int64_t now = esp_timer_get_time();
        if (s_parser.stats.reports != before) {
            if (silent) {
                rlog(RLOG_INFO, TAG, "el radar volvió a mandar tramas después de %" PRId64 " ms",
                     (now - last_frame_us) / 1000);
                silent = false;
            }
            last_frame_us = now;
        } else if (!silent && now - last_frame_us > SILENCE_US) {
            silent = true;
            taskENTER_CRITICAL(&s_stats_lock);
            s_stats.silences++;
            taskEXIT_CRITICAL(&s_stats_lock);
            rlog(RLOG_WARNING, TAG, "el radar no manda tramas hace %" PRId64 " ms", (now - last_frame_us) / 1000);
        }
    }
}

esp_err_t radar_start(void)
{
    s_latest = xQueueCreate(1, sizeof(radar_sample_t));
    s_reports = xQueueCreate(REPORT_QUEUE_LEN, sizeof(radar_sample_t));
    s_requests = xQueueCreate(1, sizeof(radar_request_t));
    s_req_lock = xSemaphoreCreateMutex();
    s_req_done = xSemaphoreCreateBinary();
    if (s_latest == NULL || s_reports == NULL || s_requests == NULL || s_req_lock == NULL || s_req_done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    ld2450_parser_init(&s_parser);

    const uart_config_t config = {
        .baud_rate = CONFIG_RADAR_NODE_LD2450_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(uart_driver_install(RADAR_UART, RX_BUF_SIZE, 0, 0, NULL, 0), TAG, "uart_driver_install");
    ESP_RETURN_ON_ERROR(uart_param_config(RADAR_UART, &config), TAG, "uart_param_config");
    ESP_RETURN_ON_ERROR(uart_set_pin(RADAR_UART, CONFIG_RADAR_NODE_LD2450_TX_GPIO, CONFIG_RADAR_NODE_LD2450_RX_GPIO,
                                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE),
                        TAG, "uart_set_pin");
    if (xTaskCreate(radar_task, "radar", TASK_STACK, NULL, TASK_PRIORITY, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "uart=1 rx_gpio=%d tx_gpio=%d baud=%d", CONFIG_RADAR_NODE_LD2450_RX_GPIO,
             CONFIG_RADAR_NODE_LD2450_TX_GPIO, CONFIG_RADAR_NODE_LD2450_BAUD);
    return ESP_OK;
}

bool radar_latest(radar_sample_t *out)
{
    return s_latest != NULL && out != NULL && xQueuePeek(s_latest, out, 0) == pdTRUE;
}

bool radar_next(radar_sample_t *out, TickType_t timeout)
{
    return s_reports != NULL && out != NULL && xQueueReceive(s_reports, out, timeout) == pdTRUE;
}

void radar_get_stats(radar_stats_t *out)
{
    taskENTER_CRITICAL(&s_stats_lock);
    *out = s_stats;
    taskEXIT_CRITICAL(&s_stats_lock);
}

static bool request(radar_request_t req, TickType_t timeout)
{
    if (s_requests == NULL || xSemaphoreTake(s_req_lock, timeout) != pdTRUE) {
        return false;
    }
    /* Si un pedido anterior venció, su resultado pudo llegar tarde: se descarta. */
    xSemaphoreTake(s_req_done, 0);
    const bool ok = xQueueSend(s_requests, &req, 0) == pdTRUE && xSemaphoreTake(s_req_done, timeout) == pdTRUE &&
                    s_req_ok;
    xSemaphoreGive(s_req_lock);
    return ok;
}

bool radar_restart(TickType_t timeout)
{
    return request(REQ_RESTART, timeout);
}

bool radar_set_bluetooth(bool on, TickType_t timeout)
{
    return request(on ? REQ_BLUETOOTH_ON : REQ_BLUETOOTH_OFF, timeout);
}
