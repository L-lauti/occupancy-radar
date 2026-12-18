#pragma once

/*
 * Lógica pura de la OTA, sin ESP-IDF: validación del pedido, lectura del
 * encabezado de la imagen, avance de la descarga y qué responder después de
 * reiniciar. tests/host la prueba en la PC.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define OTA_CHECK_SHA256_LEN 32
/** Versión y proyecto de esp_app_desc_t, con el NUL. */
#define OTA_CHECK_TEXT_MAX 32
/** Bytes del comienzo de la imagen que hacen falta para leer el chip, la versión y el proyecto. */
#define OTA_CHECK_HEADER_LEN 112
/** Alcanza para cualquier `detail` que arman estas funciones. */
#define OTA_CHECK_DETAIL_MAX 200
/** Alcanza para lo que escribe ota_check_missing() con todos los chequeos fallados. */
#define OTA_CHECK_MISSING_MAX 64

/* Chequeos del autotest de una versión nueva. */
#define OTA_CHECK_WIFI (1U << 0)
#define OTA_CHECK_BROKER (1U << 1)
#define OTA_CHECK_RADAR (1U << 2)
#define OTA_CHECK_ALL (OTA_CHECK_WIFI | OTA_CHECK_BROKER | OTA_CHECK_RADAR)

/* --- Pedido ---------------------------------------------------------------- */

typedef enum {
    OTA_CHECK_OK,
    OTA_CHECK_BAD_VERSION,  /**< Falta la versión. */
    OTA_CHECK_SAME_VERSION, /**< Es la que ya está corriendo. */
    OTA_CHECK_BAD_URL,      /**< No es https://. */
    OTA_CHECK_BAD_SHA256,   /**< No son 64 dígitos hexadecimales. */
    OTA_CHECK_TOO_SMALL,    /**< No llega ni al encabezado de una app. */
    OTA_CHECK_TOO_BIG,      /**< No entra en el slot. */
} ota_check_request_t;

/**
 * Valida los argumentos de un comando `ota`. Si da OTA_CHECK_OK, deja en
 * @p sha256 el hash esperado en binario.
 */
ota_check_request_t ota_check_request(const char *version, const char *url, const char *sha256_hex, uint32_t size,
                                      uint32_t slot_size, const char *running_version,
                                      uint8_t sha256[OTA_CHECK_SHA256_LEN]);

/** Texto para el `detail` de un `failed`. */
const char *ota_check_request_text(ota_check_request_t result);

/** Convierte 64 dígitos hexadecimales (mayúsculas o minúsculas) en 32 bytes. */
bool ota_check_sha256_hex(const char *hex, uint8_t out[OTA_CHECK_SHA256_LEN]);

/* --- Encabezado de la imagen ----------------------------------------------- */

typedef struct {
    uint16_t chip_id; /**< esp_chip_id_t del encabezado (5 es el ESP32-C3). */
    const char *project;
    const char *version;
} ota_check_expect_t;

typedef struct {
    uint16_t chip_id;
    char project[OTA_CHECK_TEXT_MAX];
    char version[OTA_CHECK_TEXT_MAX];
} ota_check_header_t;

typedef enum {
    OTA_CHECK_IMAGE_OK,
    OTA_CHECK_IMAGE_NOT_APP, /**< No empieza con 0xE9, no trae esp_app_desc_t o le faltan datos. */
    OTA_CHECK_IMAGE_OTHER_CHIP,
    OTA_CHECK_IMAGE_OTHER_PROJECT,
    OTA_CHECK_IMAGE_OTHER_VERSION,
} ota_check_image_t;

/**
 * Lee el chip, la versión y el proyecto del comienzo de la imagen (al menos
 * OTA_CHECK_HEADER_LEN bytes) y los compara con lo esperado. Así una imagen
 * equivocada se descarta antes de borrar el slot.
 */
ota_check_image_t ota_check_image(const uint8_t *data, size_t len, const ota_check_expect_t *expect,
                                  ota_check_header_t *out);

/** Arma el `detail` de un `failed` por la imagen. */
void ota_check_image_detail(ota_check_image_t result, const ota_check_header_t *header,
                            const ota_check_expect_t *expect, char *buf, size_t size);

/* --- Avance ---------------------------------------------------------------- */

/** Escalón del avance que se informa con `in_progress`. */
#define OTA_CHECK_PROGRESS_STEP 10
/** El 100 queda para "imagen verificada", después de comprobar el sha256 y la firma. */
#define OTA_CHECK_PROGRESS_MAX 90

typedef struct {
    uint32_t total;
    int last;
} ota_check_progress_t;

void ota_check_progress_init(ota_check_progress_t *progress, uint32_t total);

/**
 * Devuelve el porcentaje para informar (10, 20... hasta 90) cuando la
 * escritura pasa un escalón nuevo, o -1 si no hay nada nuevo para informar.
 */
int ota_check_progress_update(ota_check_progress_t *progress, uint32_t done);

/* --- Después de reiniciar -------------------------------------------------- */

typedef struct {
    bool has_pending;        /**< Hay un comando `ota` sin responder guardado en la NVS. */
    const char *target;      /**< Versión que pidió ese comando. */
    const char *fail_reason; /**< Lo que no pasó el autotest de la versión nueva, o "". */
    const char *running;     /**< Versión que arrancó. */
    bool trial;              /**< La que arrancó está a prueba (ESP_OTA_IMG_PENDING_VERIFY). */
    const char *invalid;     /**< Versión del slot que el bootloader marcó inválido, o "". */
} ota_check_boot_in_t;

typedef enum {
    OTA_CHECK_BOOT_NOTHING, /**< No hay nada que responder. */
    OTA_CHECK_BOOT_WAIT,    /**< Arrancó la versión nueva: responde el autotest cuando termine. */
    OTA_CHECK_BOOT_DONE,    /**< La versión nueva quedó: responder `done`. */
    OTA_CHECK_BOOT_FAILED,  /**< Volvió a la anterior: responder `failed`. */
} ota_check_boot_t;

/** Decide qué responder al comando pendiente y arma el `detail` en @p detail. */
ota_check_boot_t ota_check_after_boot(const ota_check_boot_in_t *in, char *detail, size_t size);

/** Escribe lo que no pasó del autotest, por ejemplo "sin broker, sin tramas del radar". */
void ota_check_missing(uint32_t passed, char *buf, size_t size);

#ifdef __cplusplus
}
#endif
