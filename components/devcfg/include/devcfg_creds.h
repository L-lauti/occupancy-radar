#pragma once

/*
 * Credenciales de aprovisionamiento: lo que tools/provision escribe en la
 * partición `certs` a partir del .zip de alta del dispositivo y de los datos
 * del Wi-Fi.
 */

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Partición y espacio de nombres NVS donde tools/provision guarda las credenciales. */
#define DEVCFG_CREDS_PARTITION "certs"
#define DEVCFG_CREDS_NAMESPACE "occ"

typedef struct {
    char device_id[41];   /**< Id con el que se dio de alta: client id de MQTT y CN del certificado. */
    char name[65];        /**< Nombre que se le puso en la página. */
    char type[33];        /**< Tipo con el que se dio de alta, por ejemplo "radar-node". */
    char broker_host[65]; /**< IP o nombre del broker, tal como figura en el certificado del servidor. */
    uint16_t broker_port;
    char wifi_ssid[33];
    char wifi_pass[65];   /**< Vacía para una red abierta. */
    char prov_id[33];     /**< Cambia en cada aprovisionamiento. */
    char *ca_pem;         /**< PEM terminado en NUL, en el heap. */
    char *cert_pem;       /**< PEM terminado en NUL, en el heap. */
    char *key_pem;        /**< PEM terminado en NUL, en el heap. */
} devcfg_creds_t;

/**
 * Lee las credenciales. Devuelve ESP_ERR_NOT_FOUND si el dispositivo no está
 * aprovisionado y ESP_ERR_INVALID_SIZE si un valor no entra en su campo. Si
 * falla, @p out queda vacío y no hace falta liberarlo.
 */
esp_err_t devcfg_creds_load(devcfg_creds_t *out);

/** Libera los PEM y borra la clave de la memoria. */
void devcfg_creds_free(devcfg_creds_t *creds);

#ifdef __cplusplus
}
#endif
