#include "publisher.h"

#include <inttypes.h>
#include <string.h>

#include "esp_check.h"
#include "esp_littlefs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "soc/soc_caps.h"

#if SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"
#endif
#include "sdkconfig.h"

#include "coredump.h"
#include "event_queue.h"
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
 * El seq de los eventos crece aunque el nodo se reinicie, y sin saltos: el
 * servidor descarta los repetidos y un salto parece un evento perdido. Antes
 * de usar un número se guarda el siguiente en la NVS; al arrancar se sigue
 * desde ahí o desde el último de la cola, el que sea mayor. La clave se llama
 * "seq_blk" porque antes se reservaban bloques de 100: se mantiene para que
 * una versión anterior, si vuelve por rollback, siga desde el mismo número.
 */
#define NVS_NAMESPACE "node"
#define NVS_SEQ_KEY "seq_blk"
/* Cola persistente de eventos (docs/decisions/0005-cola-de-eventos.md). */
#define EVENTQ_PARTITION "eventq"
#define EVENTQ_DIR "/eventq"
#define EVENTQ_FILES 48
#define EVENTQ_FILE_BYTES 4096
/* Eventos publicados que esperan a la vez la confirmación del broker. */
#define WINDOW 8
/* Confirmaciones que esperan a la tarea: las de los eventos, el core dump, `diag` y `status`. */
#define ACK_QUEUE_LEN 32
/* Si el broker no confirma nada en este tiempo, se vuelve a mandar desde el primero sin confirmar. */
#define ACK_TIMEOUT_US (30LL * 1000 * 1000)
/* Cada cuánto se guarda en la flash hasta dónde confirmó el broker. */
#define SAVE_PERIOD_US (30LL * 1000 * 1000)
#define TASK_STACK 6144
#define TASK_PRIORITY 4

static const char *TAG = "publisher";

/* Solo los usa la tarea publisher, después de occupancy_setup(). */
static occupancy_t s_occ;
static occupancy_config_t s_occ_cfg; /* para los nombres de las áreas en los eventos */

static nvs_handle_t s_nvs;
static uint32_t s_seq;
/* Eventos que no se pudieron publicar cuando la cola no está (no se montó la partición). */
static uint32_t s_dropped;

/* La cola y la ventana de publicación solo las toca la tarea publisher. */
static event_queue_t s_queue;
static bool s_queue_ok;
static QueueHandle_t s_acks; /* msg_id de los PUBACK, desde la tarea de esp-mqtt */

typedef struct {
    uint32_t seq;
    int msg_id;
    bool acked;
} inflight_t;

static inflight_t s_inflight[WINDOW]; /* en el orden de la cola: s_inflight[0] es el primero */
static size_t s_n_inflight;
static int64_t s_progress_us; /* la última vez que se mandó el primero o se confirmó alguno */
static uint32_t s_drain_connects;
#if SOC_TEMP_SENSOR_SUPPORTED
static temperature_sensor_handle_t s_tsens;
#endif

/* Requiere queue_setup(): si la cola guardó un seq más nuevo que la NVS, se sigue desde ese. */
static esp_err_t seq_init(void)
{
    ESP_RETURN_ON_ERROR(nvs_open(NVS_NAMESPACE, NVS_READWRITE, &s_nvs), TAG, "nvs_open");
    uint32_t next = 0;
    const esp_err_t err = nvs_get_u32(s_nvs, NVS_SEQ_KEY, &next);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) {
        return err;
    }
    uint32_t last = 0;
    const bool in_queue = s_queue_ok && event_queue_last_seq(&s_queue, &last) && last >= next;
    s_seq = in_queue ? last + 1 : next;
    ESP_LOGI(TAG, "seq_start seq=%" PRIu32 " nvs=%" PRIu32 " from_queue=%d", s_seq, next, in_queue);
    return ESP_OK;
}

static uint32_t seq_next(void)
{
    const uint32_t seq = s_seq++;
    esp_err_t err = nvs_set_u32(s_nvs, NVS_SEQ_KEY, s_seq);
    if (err == ESP_OK) {
        err = nvs_commit(s_nvs);
    }
    if (err != ESP_OK) {
        /* Se sigue igual: el evento queda en la cola y, después de un reinicio, el seq sale de ahí. */
        ESP_LOGW(TAG, "seq_store_failed err=%s", esp_err_to_name(err));
    }
    return seq;
}

/*
 * Monta la partición `eventq` y abre la cola. Si algo falla, el nodo sigue
 * publicando los eventos directo, como antes de la cola: sin conexión se
 * pierden.
 */
static bool queue_setup(void)
{
    const esp_vfs_littlefs_conf_t conf = {
        .base_path = EVENTQ_DIR,
        .partition_label = EVENTQ_PARTITION,
        /* La partición llega vacía de fábrica. Si después se rompe, es mejor perder lo que había en la cola
         * que todos los eventos que siguen. */
        .format_if_mount_failed = true,
    };
    const esp_err_t err = esp_vfs_littlefs_register(&conf);
    if (err != ESP_OK) {
        rlog(RLOG_ERROR, TAG, "no se pudo montar la cola de eventos (%s): se publican sin guardarlos",
             esp_err_to_name(err));
        return false;
    }
    const event_queue_config_t cfg = {.dir = EVENTQ_DIR, .files = EVENTQ_FILES, .file_bytes = EVENTQ_FILE_BYTES};
    if (!event_queue_open(&s_queue, &cfg)) {
        rlog(RLOG_ERROR, TAG, "no se pudo abrir la cola de eventos: se publican sin guardarlos");
        return false;
    }
    event_queue_stats_t st;
    event_queue_get_stats(&s_queue, &st);
    size_t total = 0;
    size_t used = 0;
    esp_littlefs_info(EVENTQ_PARTITION, &total, &used);
    ESP_LOGI(TAG, "eventq_open recovered=%" PRIu32 " files=%" PRIu32 " fs_used=%u fs_total=%u", st.recovered,
             st.files, (unsigned)used, (unsigned)total);
    if (st.recovered > 0) {
        rlog(RLOG_INFO, TAG, "quedaron %" PRIu32 " eventos sin confirmar de antes del reinicio: salen ahora",
             st.recovered);
    }
    return true;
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
    cfg->smooth_ms = CONFIG_RADAR_NODE_OCC_SMOOTH_MS;
    cfg->still_mm = CONFIG_RADAR_NODE_OCC_STILL_MM;
    cfg->freeze_ms = CONFIG_RADAR_NODE_OCC_FREEZE_MS;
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
    ESP_LOGI(TAG,
             "occupancy confirm_ms=%" PRIu32 " hold_ms=%" PRIu32 " smooth_ms=%" PRIu32 " still_mm=%u freeze_ms=%" PRIu32
             " zones=%u line=%d",
             s_occ_cfg.confirm_ms, s_occ_cfg.hold_ms, s_occ_cfg.smooth_ms, s_occ_cfg.still_mm, s_occ_cfg.freeze_ms,
             s_occ_cfg.n_zones, s_occ_cfg.line.enabled);
}

/* Guarda el evento en la cola; sin cola, lo publica directo. Libera @p json. */
static void queue_event(uint32_t seq, char *json)
{
    if (!s_queue_ok) {
        publish_json("events", json, 1, true);
        return;
    }
    if (json == NULL) {
        ESP_LOGW(TAG, "payload_failed kind=events");
        return;
    }
    if (!event_queue_push(&s_queue, seq, json)) {
        /* Ya quedó contado en el `dropped` de la cola. */
        ESP_LOGW(TAG, "eventq_push_failed seq=%" PRIu32, seq);
    }
    mqtt_msg_free(json);
}

/*
 * Publica los eventos de la cola de a WINDOW, sin esperar la confirmación de
 * cada uno, y los saca de la cola en orden a medida que el broker los
 * confirma. Si la conexión se corta o el broker no confirma, se vuelve a
 * mandar desde el primero sin confirmar: alguno puede llegar dos veces y el
 * servidor descarta la copia por el seq.
 */
static void drain(int64_t now)
{
    size_t done = 0;
    while (done < s_n_inflight && s_inflight[done].acked && event_queue_pop(&s_queue, s_inflight[done].seq)) {
        ++done;
    }
    if (done > 0) {
        memmove(s_inflight, s_inflight + done, (s_n_inflight - done) * sizeof(s_inflight[0]));
        s_n_inflight -= done;
        s_progress_us = now;
    }

    /* Se reconectó, el broker no confirma o la cola, llena, descartó lo que estaba en vuelo. */
    const uint32_t connects = mqtt_link_connects();
    event_queue_record_t head;
    if (s_n_inflight > 0 && (connects != s_drain_connects || now - s_progress_us > ACK_TIMEOUT_US ||
                             !event_queue_peek(&s_queue, 0, &head) || head.seq != s_inflight[0].seq)) {
        ESP_LOGI(TAG, "events_resend from_seq=%" PRIu32 " inflight=%u", s_inflight[0].seq, (unsigned)s_n_inflight);
        s_n_inflight = 0;
    }
    s_drain_connects = connects;

    if (!mqtt_link_is_connected()) {
        return;
    }
    event_queue_record_t r;
    while (s_n_inflight < WINDOW && event_queue_peek(&s_queue, s_n_inflight, &r)) {
        const int id = mqtt_link_publish("events", r.payload, 1, false);
        if (id <= 0) {
            break; /* la cola de esp-mqtt está llena o se cortó: se sigue en la próxima vuelta */
        }
        if (s_n_inflight == 0) {
            s_progress_us = now;
        }
        s_inflight[s_n_inflight++] = (inflight_t){.seq = r.seq, .msg_id = id, .acked = false};
    }
}

/* Reparte las confirmaciones del broker entre el core dump y los eventos en vuelo. */
static void take_acks(void)
{
    int msg_id;
    while (xQueueReceive(s_acks, &msg_id, 0) == pdTRUE) {
        if (coredump_on_ack(msg_id)) {
            continue;
        }
        for (size_t i = 0; i < s_n_inflight; ++i) {
            if (s_inflight[i].msg_id == msg_id) {
                s_inflight[i].acked = true;
                break;
            }
        }
    }
}

static void log_queue_stats(void)
{
    if (!s_queue_ok) {
        return;
    }
    event_queue_stats_t st;
    event_queue_get_stats(&s_queue, &st);
    ESP_LOGI(TAG,
             "eventq len=%" PRIu32 " files=%" PRIu32 " inflight=%u dropped=%" PRIu32 " recovered=%" PRIu32
             " write_errors=%" PRIu32,
             st.len, st.files, (unsigned)s_n_inflight, st.dropped, st.recovered, st.write_errors);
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
    queue_event(seq, json);
}

/* Los objetivos de la última trama, con la posición suavizada de los que se siguen (la que dibuja la página). */
static void publish_telemetry(const ld2450_report_t *report, const occupancy_result_t *result)
{
    mqtt_msg_target_t targets[LD2450_MAX_TARGETS];
    size_t n = 0;
    for (unsigned i = 0; i < LD2450_MAX_TARGETS; ++i) {
        if (report->present_mask & (1u << i)) {
            const ld2450_target_t *t = &report->targets[i];
            targets[n++] = (mqtt_msg_target_t){.x = result->x_mm[i],
                                               .y = result->y_mm[i],
                                               .speed = t->speed_cm_s,
                                               .res = t->resolution_mm,
                                               .counted = (result->counted_mask & (1u << i)) != 0};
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
             "occupancy count=%u frames=%" PRIu32 " rejected=%" PRIu32 " excluded=%" PRIu32 " frozen=%" PRIu32
             " started=%" PRIu32 " confirmed=%" PRIu32 " dropped=%" PRIu32 " handovers=%" PRIu32 " line_in=%" PRIu32
             " line_out=%" PRIu32 " overruns=%" PRIu32,
             occupancy_count(&s_occ), st.frames, st.rejected, st.excluded, st.frozen, st.tracks_started,
             st.tracks_confirmed, st.tracks_dropped, st.handovers, st.line_in, st.line_out, radar.overruns);
}

static void publish_diag(void)
{
    /* Se leen antes: el orden en que se evalúan los campos de un inicializador no está definido. */
    int8_t rssi = 0;
    const bool has_rssi = net_rssi(&rssi);
    float temp = 0;
    const bool has_temp = temp_read(&temp);
    event_queue_stats_t queue = {0};
    if (s_queue_ok) {
        event_queue_get_stats(&s_queue, &queue);
    }
    const mqtt_msg_diag_t diag = {
        .fw = sysinfo_fw_version(),
        .uptime_s = (uint32_t)(esp_timer_get_time() / 1000000),
        .reset_reason = sysinfo_reset_reason(),
        .has_rssi = has_rssi,
        .rssi = rssi,
        .heap_min = esp_get_minimum_free_heap_size(),
        .has_temp = has_temp,
        .temp_c = temp,
        .queue_len = queue.len,
        .dropped = queue.dropped + s_dropped,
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
    int64_t last_stats = 0;
    int64_t last_save = 0;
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
        take_acks();
        if (s_queue_ok) {
            drain(now);
            if (now - last_save >= SAVE_PERIOD_US) {
                last_save = now;
                event_queue_save(&s_queue);
            }
        }

        if (mqtt_link_is_connected()) {
            if (fresh && now - last_telemetry >= telemetry_us) {
                last_telemetry = now;
                publish_telemetry(&sample.report, &result);
            }
            /* Un diag apenas se conecta (y en cada reconexión), después uno por periodo. */
            const uint32_t connects = mqtt_link_connects();
            if (connects != connects_seen || now - last_diag >= diag_us) {
                connects_seen = connects;
                last_diag = now;
                publish_diag();
                last_stats = 0;
            }
        }
        coredump_poll(now);
        /* Los contadores van a la consola también sin broker: es cuando interesa ver crecer la cola. */
        if (last_stats == 0 || now - last_stats >= diag_us) {
            last_stats = now;
            log_occupancy_stats();
            log_queue_stats();
        }
        rlog_flush();
    }
}

esp_err_t publisher_start(void)
{
    s_acks = xQueueCreate(ACK_QUEUE_LEN, sizeof(int));
    if (s_acks == NULL) {
        return ESP_ERR_NO_MEM;
    }
    coredump_init();
    s_queue_ok = queue_setup();
    ESP_RETURN_ON_ERROR(seq_init(), TAG, "seq_init");
    temp_init();
    occupancy_setup();
    if (xTaskCreate(publisher_task, "publisher", TASK_STACK, NULL, TASK_PRIORITY, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void publisher_on_published(int msg_id)
{
    /* Si no hay lugar se pierde la confirmación: el evento o la parte del core dump salen de nuevo y el servidor
     * descarta la copia. */
    if (s_acks != NULL) {
        xQueueSend(s_acks, &msg_id, 0);
    }
}
