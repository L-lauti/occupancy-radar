#include "devcfg_creds.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "devcfg";

/* Lee un string obligatorio (o opcional) en un buffer fijo. */
static esp_err_t read_str(nvs_handle_t h, const char *key, char *out, size_t out_size, bool required)
{
    size_t len = out_size;
    const esp_err_t err = nvs_get_str(h, key, out, &len);
    if (err == ESP_ERR_NVS_NOT_FOUND && !required) {
        out[0] = '\0';
        return ESP_OK;
    }
    if (err == ESP_ERR_NVS_INVALID_LENGTH) {
        ESP_LOGE(TAG, "creds_too_long key=%s max=%u", key, (unsigned)(out_size - 1));
        return ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_OK && required && out[0] == '\0') {
        ESP_LOGE(TAG, "creds_empty key=%s", key);
        return ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "creds_missing key=%s err=%s", key, esp_err_to_name(err));
    }
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : err;
}

/* Lee un PEM en un buffer nuevo del heap. */
static esp_err_t read_pem(nvs_handle_t h, const char *key, char **out)
{
    size_t len = 0;
    esp_err_t err = nvs_get_str(h, key, NULL, &len);
    if (err != ESP_OK || len <= 1) {
        ESP_LOGE(TAG, "creds_missing key=%s err=%s", key, esp_err_to_name(err));
        return err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : err;
    }
    char *buf = malloc(len);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    err = nvs_get_str(h, key, buf, &len);
    if (err != ESP_OK) {
        free(buf);
        return err;
    }
    *out = buf;
    return ESP_OK;
}

static void wipe_free(char *s)
{
    if (s != NULL) {
        /* Que la clave privada no quede en el heap liberado. */
        volatile char *p = s;
        while (*p != '\0') {
            *p++ = '\0';
        }
        free(s);
    }
}

void devcfg_creds_free(devcfg_creds_t *creds)
{
    if (creds == NULL) {
        return;
    }
    free(creds->ca_pem);
    free(creds->cert_pem);
    wipe_free(creds->key_pem);
    memset(creds, 0, sizeof(*creds));
}

esp_err_t devcfg_creds_load(devcfg_creds_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    esp_err_t err = nvs_flash_init_partition(DEVCFG_CREDS_PARTITION);
    if (err != ESP_OK) {
        /* No se borra: es mejor volver a aprovisionar a mano que perder las credenciales sin aviso. */
        ESP_LOGE(TAG, "creds_partition_error err=%s", esp_err_to_name(err));
        return err;
    }
    nvs_handle_t h;
    err = nvs_open_from_partition(DEVCFG_CREDS_PARTITION, DEVCFG_CREDS_NAMESPACE, NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return ESP_ERR_NOT_FOUND;
    }
    if (err != ESP_OK) {
        return err;
    }

    err = read_str(h, "device_id", out->device_id, sizeof(out->device_id), true);
    if (err == ESP_OK) {
        err = read_str(h, "name", out->name, sizeof(out->name), false);
    }
    if (err == ESP_OK) {
        err = read_str(h, "type", out->type, sizeof(out->type), false);
    }
    if (err == ESP_OK) {
        err = read_str(h, "broker_host", out->broker_host, sizeof(out->broker_host), true);
    }
    if (err == ESP_OK) {
        err = nvs_get_u16(h, "broker_port", &out->broker_port);
        if (err == ESP_OK && out->broker_port == 0) {
            err = ESP_ERR_INVALID_ARG;
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "creds_bad_port err=%s", esp_err_to_name(err));
        }
    }
    if (err == ESP_OK) {
        err = read_str(h, "wifi_ssid", out->wifi_ssid, sizeof(out->wifi_ssid), true);
    }
    if (err == ESP_OK) {
        err = read_str(h, "wifi_pass", out->wifi_pass, sizeof(out->wifi_pass), false);
    }
    if (err == ESP_OK) {
        err = read_str(h, "prov_id", out->prov_id, sizeof(out->prov_id), false);
    }
    if (err == ESP_OK) {
        err = read_pem(h, "ca", &out->ca_pem);
    }
    if (err == ESP_OK) {
        err = read_pem(h, "crt", &out->cert_pem);
    }
    if (err == ESP_OK) {
        err = read_pem(h, "key", &out->key_pem);
    }
    nvs_close(h);

    if (err != ESP_OK) {
        devcfg_creds_free(out);
    }
    return err;
}
