#include "ota_check.h"

#include <stdio.h>
#include <string.h>

#define IMAGE_MAGIC 0xE9U
#define APP_DESC_MAGIC 0xABCD5432UL
/* esp_image_header_t (24 bytes) + el primer esp_image_segment_header_t (8 bytes): ahí empieza esp_app_desc_t. */
#define APP_DESC_OFFSET 32U
#define CHIP_ID_OFFSET 12U
#define VERSION_OFFSET (APP_DESC_OFFSET + 16U)
#define PROJECT_OFFSET (APP_DESC_OFFSET + 48U)

static const char *or_empty(const char *text)
{
    return text != NULL ? text : "";
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

bool ota_check_sha256_hex(const char *hex, uint8_t out[OTA_CHECK_SHA256_LEN])
{
    if (hex == NULL || strlen(hex) != 2U * OTA_CHECK_SHA256_LEN) {
        return false;
    }
    for (size_t i = 0; i < OTA_CHECK_SHA256_LEN; i++) {
        const int hi = hex_value(hex[2U * i]);
        const int lo = hex_value(hex[2U * i + 1U]);
        if (hi < 0 || lo < 0) {
            return false;
        }
        out[i] = (uint8_t)(hi * 16 + lo);
    }
    return true;
}

ota_check_request_t ota_check_request(const char *version, const char *url, const char *sha256_hex, uint32_t size,
                                      uint32_t slot_size, const char *running_version,
                                      uint8_t sha256[OTA_CHECK_SHA256_LEN])
{
    static const char HTTPS[] = "https://";
    if (version == NULL || version[0] == '\0') {
        return OTA_CHECK_BAD_VERSION;
    }
    if (strcmp(version, or_empty(running_version)) == 0) {
        return OTA_CHECK_SAME_VERSION;
    }
    if (url == NULL || strncmp(url, HTTPS, sizeof(HTTPS) - 1U) != 0 || url[sizeof(HTTPS) - 1U] == '\0') {
        return OTA_CHECK_BAD_URL;
    }
    uint8_t parsed[OTA_CHECK_SHA256_LEN];
    if (!ota_check_sha256_hex(sha256_hex, parsed)) {
        return OTA_CHECK_BAD_SHA256;
    }
    if (size < OTA_CHECK_HEADER_LEN) {
        return OTA_CHECK_TOO_SMALL;
    }
    if (size > slot_size) {
        return OTA_CHECK_TOO_BIG;
    }
    if (sha256 != NULL) {
        memcpy(sha256, parsed, sizeof(parsed));
    }
    return OTA_CHECK_OK;
}

const char *ota_check_request_text(ota_check_request_t result)
{
    switch (result) {
    case OTA_CHECK_OK:
        return "ok";
    case OTA_CHECK_BAD_VERSION:
        return "falta la versión de la imagen";
    case OTA_CHECK_SAME_VERSION:
        return "el nodo ya tiene esa versión";
    case OTA_CHECK_BAD_URL:
        return "la URL de la imagen no es https";
    case OTA_CHECK_BAD_SHA256:
        return "el sha256 no tiene 64 dígitos hexadecimales";
    case OTA_CHECK_TOO_SMALL:
        return "la imagen es demasiado chica para ser una app";
    case OTA_CHECK_TOO_BIG:
        return "la imagen no entra en el slot OTA";
    }
    return "pedido inválido";
}

/* Copia un string de largo fijo de la imagen: corta en el NUL o en @p len. */
static void copy_field(const uint8_t *src, size_t len, char *out, size_t out_size)
{
    size_t n = 0;
    while (n < len && n + 1U < out_size && src[n] != '\0') {
        out[n] = (char)src[n];
        n++;
    }
    out[n] = '\0';
}

static uint32_t read_u32_le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

ota_check_image_t ota_check_image(const uint8_t *data, size_t len, const ota_check_expect_t *expect,
                                  ota_check_header_t *out)
{
    ota_check_header_t local;
    ota_check_header_t *header = out != NULL ? out : &local;
    memset(header, 0, sizeof(*header));
    if (data == NULL || len < OTA_CHECK_HEADER_LEN || data[0] != IMAGE_MAGIC ||
        read_u32_le(data + APP_DESC_OFFSET) != APP_DESC_MAGIC) {
        return OTA_CHECK_IMAGE_NOT_APP;
    }
    header->chip_id = (uint16_t)(data[CHIP_ID_OFFSET] | (data[CHIP_ID_OFFSET + 1U] << 8));
    copy_field(data + VERSION_OFFSET, OTA_CHECK_TEXT_MAX, header->version, sizeof(header->version));
    copy_field(data + PROJECT_OFFSET, OTA_CHECK_TEXT_MAX, header->project, sizeof(header->project));
    if (header->version[0] == '\0' || header->project[0] == '\0') {
        return OTA_CHECK_IMAGE_NOT_APP;
    }
    if (expect == NULL) {
        return OTA_CHECK_IMAGE_OK;
    }
    if (header->chip_id != expect->chip_id) {
        return OTA_CHECK_IMAGE_OTHER_CHIP;
    }
    if (strcmp(header->project, or_empty(expect->project)) != 0) {
        return OTA_CHECK_IMAGE_OTHER_PROJECT;
    }
    if (strcmp(header->version, or_empty(expect->version)) != 0) {
        return OTA_CHECK_IMAGE_OTHER_VERSION;
    }
    return OTA_CHECK_IMAGE_OK;
}

void ota_check_image_detail(ota_check_image_t result, const ota_check_header_t *header,
                            const ota_check_expect_t *expect, char *buf, size_t size)
{
    if (buf == NULL || size == 0) {
        return;
    }
    static const ota_check_header_t EMPTY_HEADER = {.chip_id = 0};
    static const ota_check_expect_t EMPTY_EXPECT = {.chip_id = 0};
    const ota_check_header_t *h = header != NULL ? header : &EMPTY_HEADER;
    const ota_check_expect_t *e = expect != NULL ? expect : &EMPTY_EXPECT;
    switch (result) {
    case OTA_CHECK_IMAGE_OK:
        snprintf(buf, size, "imagen correcta");
        break;
    case OTA_CHECK_IMAGE_NOT_APP:
        snprintf(buf, size, "no es una imagen de app de ESP-IDF");
        break;
    case OTA_CHECK_IMAGE_OTHER_CHIP:
        snprintf(buf, size, "la imagen es para otro chip (id 0x%04x)", (unsigned)h->chip_id);
        break;
    case OTA_CHECK_IMAGE_OTHER_PROJECT:
        snprintf(buf, size, "la imagen es del proyecto %s, no de %s", h->project, or_empty(e->project));
        break;
    case OTA_CHECK_IMAGE_OTHER_VERSION:
        snprintf(buf, size, "la imagen trae la versión %s y se pidió la %s", h->version, or_empty(e->version));
        break;
    default:
        snprintf(buf, size, "imagen inválida");
        break;
    }
}

void ota_check_progress_init(ota_check_progress_t *progress, uint32_t total)
{
    progress->total = total;
    progress->last = 0;
}

int ota_check_progress_update(ota_check_progress_t *progress, uint32_t done)
{
    if (progress->total == 0) {
        return -1;
    }
    if (done > progress->total) {
        done = progress->total;
    }
    const int percent = (int)((uint64_t)done * 100U / progress->total);
    int step = percent / OTA_CHECK_PROGRESS_STEP * OTA_CHECK_PROGRESS_STEP;
    if (step > OTA_CHECK_PROGRESS_MAX) {
        step = OTA_CHECK_PROGRESS_MAX;
    }
    if (step <= progress->last) {
        return -1;
    }
    progress->last = step;
    return step;
}

ota_check_boot_t ota_check_after_boot(const ota_check_boot_in_t *in, char *detail, size_t size)
{
    char ignored[1];
    if (detail == NULL || size == 0) {
        detail = ignored;
        size = sizeof(ignored);
    }
    detail[0] = '\0';
    if (in == NULL || !in->has_pending) {
        return OTA_CHECK_BOOT_NOTHING;
    }
    const char *target = or_empty(in->target);
    const char *running = or_empty(in->running);
    if (strcmp(running, target) == 0) {
        if (in->trial) {
            return OTA_CHECK_BOOT_WAIT;
        }
        snprintf(detail, size, "versión %s funcionando", target);
        return OTA_CHECK_BOOT_DONE;
    }
    if (or_empty(in->fail_reason)[0] != '\0') {
        snprintf(detail, size, "la versión %s no pasó la autoverificación (%s); volvió a la %s", target,
                 in->fail_reason, running);
    } else if (strcmp(or_empty(in->invalid), target) == 0) {
        snprintf(detail, size, "la versión %s no arrancó bien; volvió a la %s", target, running);
    } else {
        snprintf(detail, size, "la versión %s no quedó instalada; sigue la %s", target, running);
    }
    return OTA_CHECK_BOOT_FAILED;
}

void ota_check_missing(uint32_t passed, char *buf, size_t size)
{
    static const struct {
        uint32_t bit;
        const char *text;
    } CHECKS[] = {
        {OTA_CHECK_WIFI, "sin Wi-Fi"},
        {OTA_CHECK_BROKER, "sin broker"},
        {OTA_CHECK_RADAR, "sin tramas del radar"},
    };
    if (buf == NULL || size == 0) {
        return;
    }
    buf[0] = '\0';
    size_t used = 0;
    for (size_t i = 0; i < sizeof(CHECKS) / sizeof(CHECKS[0]); i++) {
        if ((passed & CHECKS[i].bit) != 0) {
            continue;
        }
        const int n = snprintf(buf + used, size - used, "%s%s", used > 0 ? ", " : "", CHECKS[i].text);
        if (n < 0 || (size_t)n >= size - used) {
            buf[used] = '\0'; /* No entra: queda la lista hasta el último chequeo completo. */
            return;
        }
        used += (size_t)n;
    }
}
