#include "publisher.h"

#include <inttypes.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "soc/soc_caps.h"

#if SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"
#endif
#include "sdkconfig.h"

#include "mqtt_link.h"
#include "mqtt_msg.h"
#include "net.h"
#include "occupancy.h"
#include "radar.h"
#include "remote_log.h"
#include "sysinfo.h"
#include "wallclock.h"

#define LOOP_MS 100
/* Un reporte más viejo que esto no se publica: el radar está callado. */
#define FRESH_US (1000 * 1000)
/*
 * El seq de los eventos tiene que crecer aunque el nodo se reinicie. Para no
 * escribir la flash en cada evento se reservan bloques: en la NVS queda el
 * final del bloque y, después de un reinicio, se sigue desde ahí (los números
 * que quedaron sin usar se saltean).
 */
#define SEQ_BLOCK 100
#define NVS_NAMESPACE "node"
#define TASK_STACK 6144
#define TASK_PRIORITY 4

static const char *TAG = "publisher";

/* Solo los usa la tarea publisher, después de occupancy_setup(). */
static occupancy_t s_occ;
static occupancy_config_t s_occ_cfg; /* para los nombres de las áreas en los eventos */

static nvs_handle_t s_nvs;
static uint32_t s_seq;
static uint32_t s_seq_reserved;
static uint32_t s_dropped;
#if SOC_TEMP_SENSOR_SUPPORTED
static temperature_sensor_handle_t s_tsens;
#endif

static void seq_reserve(void)
{
    const uint32_t next = s_seq_reserved + SEQ_BLOCK;
    esp_err_t err = nvs_set_u32(s_nvs, "seq_blk", next);
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    if (err != ESP_OK) {
        /* Se sigue igual: en el peor caso, después de un reinicio se repiten seq y el servidor descarta
         * esos eventos como duplicados. */
        ESP_LOGW(TAG, "seq_reserve_failed err=%s", esp_err_to_name(err));
    }
    s_seq_reserved = next;
}

static esp_err_t seq_init(void)
{
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &s_nvs), TAG, "nvs_open");
    uint32_t block = 0;
    const esp_err_t err = nvs_get_u32(s_nvs, "seq_blk", &block);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        return err;
    }
    s_seq = block;
    s_seq_reserved = block;
    seq_reserve();
    ESP_LOGI(TAG, "seq_start seq=%" PRIu32, s_seq);
    return ESP_OK;
}

static uint32_t seq_next(void)
{
    if (s_seq >= s_seq_reserved) {
        seq_reserve();
    }
    return s_seq++;
}

/* El ESP32 clásico (la placa de pruebas) no tiene sensor de temperatura: ahí `diag` manda null. */
static void temp_init(void)
{
#if SOC_TEMP_SENSOR_SUPPORTED
    const temperature_sensor_config_t config = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    if (temperature_sensor_install(&config, &s_tsens) != ESP_OK || temperature_sensor_enable(s_tsens) != ESP_OK) {
        ESP_LOGW(TAG, "tsens_init_failed");
        s_tsens = NULL;
    }
#endif
}

static bool temp_read(float *celsius)
{
#if SOC_TEMP_SENSOR_SUPPORTED
    return s_tsens != NULL && temperature_sensor_get_celsius(s_tsens, celsius) == ESP_OK;
#else
    (void)celsius;
    return false;
#endif
}

static void publish_json(const char *kind, char *json, int qos, bool count_drop)
{
    if (json == NULL) {
        ESP_LOGW(TAG, "payload_failed kind=%s", kind);
        return;
    }
    const int id = mqtt_link_publish(kind, json, qos, false);
    if (id < 0 && count_drop) {
        s_dropped++;
    }
    mqtt_msg_free(json);
}

static void occupancy_config_from_kconfig(occupancy_config_t *cfg)
{
    occupancy_default_config(cfg);
    cfg->confirm_ms = CONFIG_RADAR_NODE_OCC_CONFIRM_MS;
    cfg->hold_ms = CONFIG_RADAR_NODE_OCC_HOLD_MS;
}

/*
 * Arma la configuración de la lógica de ocupación con el menuconfig. Si el
 * texto de las zonas tiene un error, el nodo cuenta igual, sin zonas.
 */
static void occupancy_setup(void)
{
    occupancy_config_from_kconfig(&s_occ_cfg);
    if (!occupancy_parse_zones(CONFIG_RADAR_NODE_OCC_ZONES, &s_occ_cfg) || !occupancy_init(&s_occ, &s_occ_cfg)) {
        rlog(RLOG_WARNING, TAG, "las zonas del menuconfig no sirven, se cuenta sin zonas: \"%s\"",
             CONFIG_RADAR_NODE_OCC_ZONES);
        occupancy_config_from_kconfig(&s_occ_cfg);
        occupancy_init(&s_occ, &s_occ_cfg);
    }
    ESP_LOGI(TAG, "occupancy confirm_ms=%" PRIu32 " hold_ms=%" PRIu32 " zones=%u line=%d", s_occ_cfg.confirm_ms,
             s_occ_cfg.hold_ms, s_occ_cfg.n_zones, s_occ_cfg.line.enabled);
}

static void publish_event(const occupancy_event_t *ev)
{
    const uint32_t seq = seq_next();
    const double ts = wallclock_now();
    char *json = NULL;
    switch (ev->type) {
    case OCCUPANCY_EVENT_COUNT:
        ESP_LOGI(TAG, "count_changed seq=%" PRIu32 " count=%u prev=%u", seq, ev->count, ev->prev);
        json = mqtt_msg_count_changed(ts, seq, ev->count, ev->prev);
        break;
    case OCCUPANCY_EVENT_ZONE: {
        const char *zone = s_occ_cfg.zones[ev->zone].name;
        ESP_LOGI(TAG, "zone_changed seq=%" PRIu32 " zone=%s count=%u prev=%u", seq, zone, ev->count, ev->prev);
        json = mqtt_msg_zone_changed(ts, seq, zone, ev->count, ev->prev);
        break;
    }
    case OCCUPANCY_EVENT_LINE:
        ESP_LOGI(TAG, "line_crossed seq=%" PRIu32 " dir=%s", seq, ev->inward ? "in" : "out");
        json = mqtt_msg_line_crossed(ts, seq, ev->inward);
        break;
    }
    publish_json("events", json, 1, true);
}

static void publish_telemetry(const ld2450_report_t *report, uint8_t counted_mask)
{
    mqtt_msg_target_t targets[LD2450_MAX_TARGETS];
    size_t n = 0;
    for (unsigned i = 0; i < LD2450_MAX_TARGETS; ++i) {
        if (report->present_mask & (1u << i)) {
            const ld2450_target_t *t = &report->targets[i];
            targets[n++] = (mqtt_msg_target_t){.x = t->x_mm,
                                               .y = t->y_mm,
                                               .speed = t->speed_cm_s,
                                               .res = t->resolution_mm,
                                               .counted = (counted_mask & (1u << i)) != 0};
        }
    }
    publish_json("telemetry", mqtt_msg_telemetry(wallclock_now(), occupancy_count(&s_occ), targets, n), 0, false);
}

/* Contadores de la lógica de ocupación en la consola, para ajustar los tiempos y las zonas en el lugar. */
static void log_occupancy_stats(void)
{
    occupancy_stats_t st;
    occupancy_get_stats(&s_occ, &st);
    radar_stats_t radar;
    radar_get_stats(&radar);
    ESP_LOGI(TAG,
             "occupancy count=%u frames=%" PRIu32 " rejected=%" PRIu32 " excluded=%" PRIu32 " started=%" PRIu32
             " confirmed=%" PRIu32 " dropped=%" PRIu32 " handovers=%" PRIu32 " line_in=%" PRIu32
             " line_out=%" PRIu32 " overruns=%" PRIu32,
             occupancy_count(&s_occ), st.frames, st.rejected, st.excluded, st.tracks_started, st.tracks_confirmed,
             st.tracks_dropped, st.handovers, st.line_in, st.line_out, radar.overruns);
}

static void publish_diag(void)
{
    /* Se leen antes: el orden en que se evalúan los campos de un inicializador no está definido. */
    int8_t rssi = 0;
    const bool has_rssi = net_rssi(&rssi);
    float temp = 0;
    const bool has_temp = temp_read(&temp);
    const mqtt_msg_diag_t diag = {
        .fw = sysinfo_fw_version(),
        .uptime_s = (uint32_t)(esp_timer_get_time() / 1000000),
        .reset_reason = sysinfo_reset_reason(),
        .has_rssi = has_rssi,
        .rssi = rssi,
        .heap_min = esp_get_minimum_free_heap_size(),
        .has_temp = has_temp,
        .temp_c = temp,
        .queue_len = 0, /* la cola persistente llega en la fase 4 */
        .dropped = s_dropped,
    };
    publish_json("diag", mqtt_msg_diag(&diag), 1, false);
}

static void publisher_task(void *arg)
{
    (void)arg;
    radar_sample_t sample;
    bool have_sample = false;
    occupancy_result_t result = {0};
    int64_t last_telemetry = 0;
    int64_t last_diag = 0;
    uint32_t connects_seen = 0;
    const int64_t telemetry_us = (int64_t)CONFIG_RADAR_NODE_TELEMETRY_PERIOD_MS * 1000;
    const int64_t diag_us = (int64_t)CONFIG_RADAR_NODE_DIAG_PERIOD_S * 1000000;

    TickType_t wake = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(LOOP_MS));
        /*
         * Todas las tramas pasan por la lógica de ocupación, con la hora en que
         * llegaron: así los tiempos de confirmación y de espera no dependen de
         * cuándo corre esta tarea. Si el radar se calla, el conteo queda como
         * estaba (el aviso lo da la tarea del radar).
         */
        while (radar_next(&sample, 0)) {
            have_sample = true;
            occupancy_update(&s_occ, &sample.report, sample.timestamp_us / 1000, &result);
            for (uint8_t i = 0; i < result.n_events; ++i) {
                publish_event(&result.events[i]);
            }
        }
        const int64_t now = esp_timer_get_time();
        const bool fresh = have_sample && now - sample.timestamp_us < FRESH_US;

        if (mqtt_link_is_connected()) {
            if (fresh && now - last_telemetry >= telemetry_us) {
                last_telemetry = now;
                publish_telemetry(&sample.report, result.counted_mask);
            }
            /* Un diag apenas se conecta (y en cada reconexión), después uno por periodo. */
            const uint32_t connects = mqtt_link_connects();
            if (connects != connects_seen || now - last_diag >= diag_us) {
                connects_seen = connects;
                last_diag = now;
                publish_diag();
                log_occupancy_stats();
            }
        }
        rlog_flush();
    }
}

esp_err_t publisher_start(void)
{
    ESP_RETURN_ON_ERROR(seq_init(), TAG, "seq_init");
    temp_init();
    occupancy_setup();
    if (xTaskCreate(publisher_task, "publisher", TASK_STACK, NULL, TASK_PRIORITY, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

uint32_t publisher_dropped(void)
{
    return s_dropped;
}
