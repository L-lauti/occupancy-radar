#include "ota.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "mqtt_link.h"
#include "nvs.h"
#include "sdkconfig.h"

#define TASK_STACK 8192
#define TASK_PRIORITY 2
/* esp_ota_check_rollback_is_possible() verifica la firma RSA de la otra imagen y con 4 KB desborda la pila
 * (probado en el C3): igual que la tarea de la OTA, que también verifica la firma en esp_ota_end(). */
#define SELFTEST_STACK 8192
#define BUF_SIZE 4096
#define HTTP_TIMEOUT_MS 15000
/* Lecturas seguidas sin datos (cada una espera HTTP_TIMEOUT_MS) antes de dar la descarga por cortada. */
#define READ_RETRIES 3
/* Tiempo para que salgan el ack y el status offline antes de reiniciar. */
#define OFFLINE_TIMEOUT pdMS_TO_TICKS(3000)

#define NVS_NAMESPACE "ota"
#define KEY_ID "id"
#define KEY_TARGET "target"
#define KEY_PREV "prev"
#define KEY_FAIL "fail"

static const char *TAG = "ota";

typedef struct {
    char id[MQTT_MSG_CMD_ID_MAX];
    mqtt_msg_ota_args_t args;
    uint8_t sha256[OTA_CHECK_SHA256_LEN];
    const esp_partition_t *partition;
} job_t;

/* Respuesta que quedó para mandar cuando haya broker. */
typedef struct {
    char id[MQTT_MSG_CMD_ID_MAX];
    const char *status; /* NULL: no hay nada para mandar. */
    char detail[OTA_CHECK_DETAIL_MAX];
} report_t;

typedef struct {
    ota_selftest_fn_t checks;
    uint32_t timeout_s;
} selftest_t;

static const char *s_ca;
static job_t s_job;
static atomic_bool s_busy;
static atomic_bool s_trial;
static SemaphoreHandle_t s_lock;
static report_t s_report;
static selftest_t s_selftest;

/* --- Respuestas ------------------------------------------------------------ */

static int ack(const char *id, const char *status, int progress, const char *detail)
{
    char *json = mqtt_msg_cmd_ack(id, status, progress, detail);
    if (json == NULL) {
        ESP_LOGW(TAG, "ack_failed id=%s", id);
        return -1;
    }
    const int result = mqtt_link_publish("cmd/ack", json, 1, false);
    mqtt_msg_free(json);
    return result;
}

/* --- Comando pendiente en la NVS ------------------------------------------- */

typedef struct {
    char id[MQTT_MSG_CMD_ID_MAX];
    char target[MQTT_MSG_OTA_VERSION_MAX];
    char prev[MQTT_MSG_OTA_VERSION_MAX];
    char fail[OTA_CHECK_MISSING_MAX];
} pending_t;

static void get_str(nvs_handle_t nvs, const char *key, char *out, size_t size)
{
    size_t len = size;
    if (nvs_get_str(nvs, key, out, &len) != ESP_OK) {
        out[0] = '\0';
    }
}

static bool pending_load(pending_t *pending)
{
    memset(pending, 0, sizeof(*pending));
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs) != ESP_OK) {
        return false;
    }
    get_str(nvs, KEY_ID, pending->id, sizeof(pending->id));
    get_str(nvs, KEY_TARGET, pending->target, sizeof(pending->target));
    get_str(nvs, KEY_PREV, pending->prev, sizeof(pending->prev));
    get_str(nvs, KEY_FAIL, pending->fail, sizeof(pending->fail));
    nvs_close(nvs);
    return pending->id[0] != '\0' && pending->target[0] != '\0';
}

static bool pending_save(const char *id, const char *target, const char *prev)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return false;
    }
    nvs_erase_key(nvs, KEY_FAIL);
    const bool ok = nvs_set_str(nvs, KEY_ID, id) == ESP_OK && nvs_set_str(nvs, KEY_TARGET, target) == ESP_OK &&
                    nvs_set_str(nvs, KEY_PREV, prev) == ESP_OK && nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    return ok;
}

static void pending_set_fail(const char *reason)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    nvs_set_str(nvs, KEY_FAIL, reason);
    nvs_commit(nvs);
    nvs_close(nvs);
}

static void pending_clear(void)
{
    nvs_handle_t nvs;
    if (nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    nvs_erase_all(nvs);
    nvs_commit(nvs);
    nvs_close(nvs);
}

/* Manda la respuesta guardada si hay broker. Llamar con s_lock tomado. */
static void report_locked(void)
{
    if (s_report.status == NULL || !mqtt_link_is_connected()) {
        return;
    }
    if (ack(s_report.id, s_report.status, -1, s_report.detail) >= 0) {
        ESP_LOGI(TAG, "reported id=%s status=%s", s_report.id, s_report.status);
        s_report.status = NULL;
        pending_clear();
    }
}

static void set_report(const char *id, const char *status, const char *detail)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    snprintf(s_report.id, sizeof(s_report.id), "%s", id);
    snprintf(s_report.detail, sizeof(s_report.detail), "%s", detail);
    s_report.status = status;
    report_locked();
    xSemaphoreGive(s_lock);
}

/* --- Autotest -------------------------------------------------------------- */

static void selftest_task(void *arg)
{
    (void)arg;
    const char *running = esp_app_get_description()->version;
    uint32_t passed = 0;
    for (uint32_t elapsed = 0; elapsed <= s_selftest.timeout_s; elapsed++) {
        passed |= s_selftest.checks != NULL ? s_selftest.checks() : OTA_CHECK_ALL;
        if ((passed & OTA_CHECK_ALL) == OTA_CHECK_ALL) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    pending_t pending;
    const bool has_pending = pending_load(&pending);
    char detail[OTA_CHECK_DETAIL_MAX];

    if ((passed & OTA_CHECK_ALL) == OTA_CHECK_ALL) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "mark_valid_failed err=%s", esp_err_to_name(err));
        }
        atomic_store(&s_trial, false);
        ESP_LOGI(TAG, "selftest_passed version=%s", running);
        if (has_pending) {
            snprintf(detail, sizeof(detail), "versión %s funcionando", running);
            set_report(pending.id, "done", detail);
        }
        vTaskDelete(NULL);
        return;
    }

    char missing[OTA_CHECK_MISSING_MAX];
    ota_check_missing(passed, missing, sizeof(missing));
    ESP_LOGE(TAG, "selftest_failed version=%s missing=\"%s\"", running, missing);

    if (esp_ota_check_rollback_is_possible()) {
        pending_set_fail(missing);
        if (has_pending && mqtt_link_is_connected()) {
            snprintf(detail, sizeof(detail), "no pasó la autoverificación (%s); volviendo a la %s", missing,
                     pending.prev[0] != '\0' ? pending.prev : "anterior");
            ack(pending.id, "in_progress", -1, detail);
        }
        mqtt_link_go_offline("ota", OFFLINE_TIMEOUT);
        esp_ota_mark_app_invalid_rollback_and_reboot();
        ESP_LOGE(TAG, "rollback_failed");
        esp_restart();
    }

    /* No hay otra versión a la que volver: dejarla marcada como buena antes que quedarse sin app. */
    esp_ota_mark_app_valid_cancel_rollback();
    atomic_store(&s_trial, false);
    if (has_pending) {
        snprintf(detail, sizeof(detail), "la versión %s no pasó la autoverificación (%s) y no hay otra a la que volver",
                 running, missing);
        set_report(pending.id, "failed", detail);
    }
    vTaskDelete(NULL);
}

esp_err_t ota_boot(ota_selftest_fn_t checks, uint32_t timeout_s)
{
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
        if (s_lock == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    const bool trial = running != NULL && esp_ota_get_state_partition(running, &state) == ESP_OK &&
                       state == ESP_OTA_IMG_PENDING_VERIFY;
    atomic_store(&s_trial, trial);

    char invalid[OTA_CHECK_TEXT_MAX] = "";
    /* Ojo: con las imágenes firmadas, esta llamada verifica la firma de la imagen inválida y usa varios KB de pila.
     * Corre en la tarea main en cada arranque después de un rollback (ver CONFIG_ESP_MAIN_TASK_STACK_SIZE). */
    const esp_partition_t *bad = esp_ota_get_last_invalid_partition();
    esp_app_desc_t bad_desc;
    if (bad != NULL && esp_ota_get_partition_description(bad, &bad_desc) == ESP_OK) {
        snprintf(invalid, sizeof(invalid), "%s", bad_desc.version);
    }

    pending_t pending;
    const ota_check_boot_in_t in = {
        .has_pending = pending_load(&pending),
        .target = pending.target,
        .fail_reason = pending.fail,
        .running = app->version,
        .trial = trial,
        .invalid = invalid,
    };
    char detail[OTA_CHECK_DETAIL_MAX];
    const ota_check_boot_t decision = ota_check_after_boot(&in, detail, sizeof(detail));
    /* Pila mínima que le quedó libre a quien llamó (la tarea main), después de verificar la firma de la imagen
     * inválida: si se acerca a cero, hay que agrandar CONFIG_ESP_MAIN_TASK_STACK_SIZE. */
    ESP_LOGI(TAG, "boot partition=%s trial=%d pending=%s decision=%d invalid=%s stack_min_free=%u",
             running != NULL ? running->label : "?", trial, in.has_pending ? pending.target : "-", (int)decision,
             invalid[0] != '\0' ? invalid : "-", (unsigned)uxTaskGetStackHighWaterMark(NULL));

    if (decision == OTA_CHECK_BOOT_DONE || decision == OTA_CHECK_BOOT_FAILED) {
        xSemaphoreTake(s_lock, portMAX_DELAY);
        snprintf(s_report.id, sizeof(s_report.id), "%s", pending.id);
        snprintf(s_report.detail, sizeof(s_report.detail), "%s", detail);
        s_report.status = decision == OTA_CHECK_BOOT_DONE ? "done" : "failed";
        xSemaphoreGive(s_lock);
    }

    if (trial) {
        s_selftest.checks = checks;
        s_selftest.timeout_s = timeout_s;
        if (xTaskCreate(selftest_task, "ota_selftest", SELFTEST_STACK, NULL, TASK_PRIORITY, NULL) != pdPASS) {
            /* Sin autotest la versión no se confirma: en el próximo reinicio el bootloader vuelve a la anterior. */
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

void ota_set_ca(const char *ca_pem)
{
    s_ca = ca_pem;
}

void ota_on_connect(void)
{
    if (s_lock == NULL) {
        return;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    report_locked();
    xSemaphoreGive(s_lock);
}

bool ota_busy(void)
{
    return atomic_load(&s_busy);
}

/* --- Descarga -------------------------------------------------------------- */

/* Lee hasta llenar @p want bytes o hasta que se termine la respuesta. Devuelve los bytes leídos o -1. */
static int read_some(esp_http_client_handle_t client, uint8_t *buf, int want, bool fill)
{
    int got = 0;
    int retries = 0;
    while (got < want) {
        const int n = esp_http_client_read(client, (char *)buf + got, want - got);
        if (n > 0) {
            got += n;
            retries = 0;
            if (!fill) {
                break;
            }
        } else if (n == -ESP_ERR_HTTP_EAGAIN && retries < READ_RETRIES) {
            retries++;
        } else if (n == 0) {
            break; /* Fin de la respuesta. */
        } else {
            return -1;
        }
    }
    return got;
}

static bool sha256_equal(const uint8_t *a, const uint8_t *b)
{
    uint8_t diff = 0;
    for (size_t i = 0; i < OTA_CHECK_SHA256_LEN; i++) {
        diff |= (uint8_t)(a[i] ^ b[i]);
    }
    return diff == 0;
}

/* Descarga y escribe la imagen. Si sale bien no vuelve (reinicia); si no, deja el motivo en @p detail. */
static void download(job_t *job, uint8_t *buf, char *detail, size_t size)
{
    const mqtt_msg_ota_args_t *args = &job->args;
    if (s_ca == NULL) {
        snprintf(detail, size, "falta la CA para verificar el servidor de firmware");
        return;
    }
    const esp_http_client_config_t config = {
        .url = args->url,
        .cert_pem = s_ca,
        .timeout_ms = HTTP_TIMEOUT_MS,
        .buffer_size = 2048,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        snprintf(detail, size, "no hay memoria para la conexión HTTPS");
        return;
    }
    esp_ota_handle_t handle = 0;
    bool begun = false;
    mbedtls_sha256_context sha;
    mbedtls_sha256_init(&sha);

    esp_err_t err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
        snprintf(detail, size, "no se pudo conectar al servidor de firmware (%s)", esp_err_to_name(err));
        goto out;
    }
    const int64_t length = esp_http_client_fetch_headers(client);
    const int status = esp_http_client_get_status_code(client);
    if (status != 200) {
        snprintf(detail, size, "el servidor de firmware respondió %d", status);
        goto out;
    }
    if (length > 0 && length != (int64_t)args->size) {
        snprintf(detail, size, "el servidor manda %lld bytes y se esperaban %lu", (long long)length,
                 (unsigned long)args->size);
        goto out;
    }

    /* El encabezado primero: si la imagen no es para este nodo, no se toca el slot. */
    if (read_some(client, buf, OTA_CHECK_HEADER_LEN, true) != OTA_CHECK_HEADER_LEN) {
        snprintf(detail, size, "la descarga se cortó antes del encabezado");
        goto out;
    }
    const esp_app_desc_t *app = esp_app_get_description();
    const ota_check_expect_t expect = {
        .chip_id = CONFIG_IDF_FIRMWARE_CHIP_ID,
        .project = app->project_name,
        .version = args->version,
    };
    ota_check_header_t header;
    const ota_check_image_t image = ota_check_image(buf, OTA_CHECK_HEADER_LEN, &expect, &header);
    if (image != OTA_CHECK_IMAGE_OK) {
        ota_check_image_detail(image, &header, &expect, detail, size);
        goto out;
    }

    err = esp_ota_begin(job->partition, OTA_WITH_SEQUENTIAL_WRITES, &handle);
    if (err != ESP_OK) {
        snprintf(detail, size, "no se pudo preparar el slot %s (%s)", job->partition->label, esp_err_to_name(err));
        goto out;
    }
    begun = true;
    mbedtls_sha256_starts(&sha, 0);

    ota_check_progress_t progress;
    ota_check_progress_init(&progress, args->size);
    uint32_t written = 0;
    int n = OTA_CHECK_HEADER_LEN;
    for (;;) {
        if ((uint32_t)n > args->size - written) {
            snprintf(detail, size, "el servidor mandó más de %lu bytes", (unsigned long)args->size);
            goto out;
        }
        mbedtls_sha256_update(&sha, buf, (size_t)n);
        err = esp_ota_write(handle, buf, (size_t)n);
        if (err != ESP_OK) {
            snprintf(detail, size, "falló la escritura en el slot (%s)", esp_err_to_name(err));
            goto out;
        }
        written += (uint32_t)n;
        const int percent = ota_check_progress_update(&progress, written);
        if (percent > 0) {
            ack(job->id, "in_progress", percent, "escribiendo en el otro slot");
        }
        if (written == args->size) {
            break;
        }
        n = read_some(client, buf, BUF_SIZE, false);
        if (n <= 0) {
            snprintf(detail, size, "la descarga se cortó en %lu de %lu bytes", (unsigned long)written,
                     (unsigned long)args->size);
            goto out;
        }
    }

    uint8_t digest[OTA_CHECK_SHA256_LEN];
    mbedtls_sha256_finish(&sha, digest);
    if (!sha256_equal(digest, job->sha256)) {
        snprintf(detail, size, "el sha256 de la descarga no coincide con el pedido");
        goto out;
    }
    begun = false; /* esp_ota_end() libera el handle aunque falle. */
    err = esp_ota_end(handle);
    if (err == ESP_ERR_OTA_VALIDATE_FAILED) {
        snprintf(detail, size, "la imagen no es válida o no está firmada con la clave del proyecto");
        goto out;
    }
    if (err != ESP_OK) {
        snprintf(detail, size, "no se pudo cerrar la escritura (%s)", esp_err_to_name(err));
        goto out;
    }
    err = esp_ota_set_boot_partition(job->partition);
    if (err != ESP_OK) {
        snprintf(detail, size, "no se pudo elegir el slot nuevo para arrancar (%s)", esp_err_to_name(err));
        goto out;
    }

    mbedtls_sha256_free(&sha);
    esp_http_client_cleanup(client);
    ESP_LOGI(TAG, "image_ready version=%s partition=%s", args->version, job->partition->label);
    ack(job->id, "in_progress", 100, "imagen verificada, reiniciando");
    mqtt_link_go_offline("ota", OFFLINE_TIMEOUT);
    esp_restart();

out:
    if (begun) {
        esp_ota_abort(handle);
    }
    mbedtls_sha256_free(&sha);
    esp_http_client_cleanup(client);
}

static void ota_task(void *arg)
{
    job_t *job = arg;
    char detail[OTA_CHECK_DETAIL_MAX] = "";
    uint8_t *buf = malloc(BUF_SIZE);
    if (buf == NULL) {
        snprintf(detail, sizeof(detail), "no hay memoria para la descarga");
    } else {
        download(job, buf, detail, sizeof(detail));
        free(buf);
    }
    ESP_LOGW(TAG, "failed id=%s detail=\"%s\"", job->id, detail);
    ack(job->id, "failed", -1, detail);
    pending_clear();
    atomic_store(&s_busy, false);
    vTaskDelete(NULL);
}

void ota_start(const char *cmd_id, const mqtt_msg_ota_args_t *args)
{
    if (atomic_exchange(&s_busy, true)) {
        ack(cmd_id, "failed", -1, "ya hay otra actualización en curso");
        return;
    }
    if (atomic_load(&s_trial)) {
        ack(cmd_id, "failed", -1, "todavía está verificando la versión actual");
        atomic_store(&s_busy, false);
        return;
    }
    job_t *job = &s_job;
    memset(job, 0, sizeof(*job));
    snprintf(job->id, sizeof(job->id), "%s", cmd_id);
    job->args = *args;
    job->partition = esp_ota_get_next_update_partition(NULL);
    if (job->partition == NULL) {
        ack(cmd_id, "failed", -1, "no hay un slot OTA libre");
        atomic_store(&s_busy, false);
        return;
    }
    const char *running = esp_app_get_description()->version;
    const ota_check_request_t request = ota_check_request(args->version, args->url, args->sha256, args->size,
                                                          (uint32_t)job->partition->size, running, job->sha256);
    if (request != OTA_CHECK_OK) {
        ack(cmd_id, "failed", -1, ota_check_request_text(request));
        atomic_store(&s_busy, false);
        return;
    }
    /* Guardado desde el principio: si se corta la luz a mitad de la descarga, al arrancar se responde failed. */
    if (!pending_save(cmd_id, args->version, running)) {
        ESP_LOGW(TAG, "pending_save_failed id=%s", cmd_id);
    }
    char detail[64];
    snprintf(detail, sizeof(detail), "descargando %s", args->version);
    ack(cmd_id, "accepted", 0, detail);
    ESP_LOGI(TAG, "start id=%s version=%s size=%lu partition=%s", cmd_id, args->version, (unsigned long)args->size,
             job->partition->label);
    if (xTaskCreate(ota_task, "ota", TASK_STACK, job, TASK_PRIORITY, NULL) != pdPASS) {
        ack(cmd_id, "failed", -1, "no hay memoria para la tarea de descarga");
        pending_clear();
        atomic_store(&s_busy, false);
    }
}
