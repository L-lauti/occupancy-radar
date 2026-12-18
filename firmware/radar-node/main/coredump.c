#include "coredump.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_core_dump.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "mbedtls/sha256.h"
#include "sdkconfig.h"

#include "mqtt_link.h"
#include "mqtt_msg.h"
#include "remote_log.h"

/* Partes publicadas que esperan a la vez la confirmación del broker. */
#define WINDOW 4
/* Si el broker no confirma nada en este tiempo, se vuelve a mandar lo que falta. */
#define ACK_TIMEOUT_US (30LL * 1000 * 1000)
/* La partición recién borrada empieza con este largo. */
#define BLANK_SIZE 0xFFFFFFFFu
#define INFO_PART (-1)

static const char *TAG = "coredump";

typedef struct {
    int part; /* número de parte, o INFO_PART para el resumen */
    int msg_id;
} inflight_t;

/* Todo lo usa solo la tarea publisher, salvo coredump_init(), que corre antes de crearla. */
static const esp_partition_t *s_partition;
static uint32_t s_size;
static char s_sha256[65];
static char *s_info_json;
static bool s_pending;
static uint32_t s_n_parts;
static uint8_t *s_acked;     /* una marca por parte */
static uint32_t s_n_acked;
static bool s_info_acked;
static uint32_t s_next;      /* la próxima parte a mandar en esta vuelta */
static bool s_info_sent;     /* el resumen ya salió en esta vuelta */
static inflight_t s_inflight[WINDOW];
static size_t s_n_inflight;
static int64_t s_progress_us;
static uint32_t s_connects;
static uint8_t s_buf[MQTT_MSG_COREDUMP_CHUNK_MAX];

#if CONFIG_IDF_TARGET_ARCH_XTENSA
/* EXCCAUSE de Xtensa, como los nombra el panic de ESP-IDF. */
static const char *const EXC_NAMES[] = {
    [0] = "IllegalInstruction",    [1] = "Syscall",
    [2] = "InstructionFetchError", [3] = "LoadStoreError",
    [4] = "Level1Interrupt",       [5] = "Alloca",
    [6] = "IntegerDivideByZero",   [7] = "PCValue",
    [8] = "Privileged",            [9] = "LoadStoreAlignment",
    [12] = "InstrPDAddrError",     [13] = "LoadStorePIFDataError",
    [14] = "InstrPIFAddrError",    [15] = "LoadStorePIFAddrError",
    [16] = "InstTLBMiss",          [17] = "InstTLBMultiHit",
    [18] = "InstFetchPrivilege",   [20] = "InstrFetchProhibited",
    [24] = "LoadStoreTLBMiss",     [25] = "LoadStoreTLBMultihit",
    [26] = "LoadStorePrivilege",   [28] = "LoadProhibited",
    [29] = "StoreProhibited",
};
#else
/* mcause de RISC-V, como los nombra el panic de ESP-IDF. */
static const char *const EXC_NAMES[] = {
    [0] = "Instruction address misaligned",
    [1] = "Instruction access fault",
    [2] = "Illegal instruction",
    [3] = "Breakpoint",
    [4] = "Load address misaligned",
    [5] = "Load access fault",
    [6] = "Store address misaligned",
    [7] = "Store access fault",
    [8] = "Environment call from U-mode",
    [9] = "Environment call from S-mode",
    [11] = "Environment call from M-mode",
};
#endif

static const char *exception_name(uint32_t cause)
{
    return cause < sizeof(EXC_NAMES) / sizeof(EXC_NAMES[0]) ? EXC_NAMES[cause] : NULL;
}

static void to_hex(char *out, const uint8_t *in, size_t len)
{
    static const char DIGITS[] = "0123456789abcdef";
    for (size_t i = 0; i < len; ++i) {
        out[2 * i] = DIGITS[in[i] >> 4];
        out[2 * i + 1] = DIGITS[in[i] & 0x0F];
    }
    out[2 * len] = '\0';
}

/* La versión de la app de la flash cuyo ELF empieza con @p elf_prefix: puede no ser la que corre ahora. */
static bool find_version(const char *elf_prefix, char *out, size_t out_size)
{
    const size_t prefix_len = strlen(elf_prefix);
    if (prefix_len == 0 || prefix_len > 64) {
        return false;
    }
    bool found = false;
    esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, NULL);
    while (it != NULL && !found) {
        esp_app_desc_t desc;
        if (esp_ota_get_partition_description(esp_partition_get(it), &desc) == ESP_OK) {
            char hex[65];
            to_hex(hex, desc.app_elf_sha256, sizeof(desc.app_elf_sha256));
            if (strncmp(hex, elf_prefix, prefix_len) == 0) {
                snprintf(out, out_size, "%s", desc.version);
                found = true;
            }
        }
        it = esp_partition_next(it);
    }
    esp_partition_iterator_release(it);
    return found;
}

static bool hash_image(void)
{
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    bool ok = mbedtls_sha256_starts(&ctx, 0) == 0;
    for (uint32_t off = 0; ok && off < s_size; off += sizeof(s_buf)) {
        const size_t len = s_size - off < sizeof(s_buf) ? s_size - off : sizeof(s_buf);
        ok = esp_partition_read(s_partition, off, s_buf, len) == ESP_OK && mbedtls_sha256_update(&ctx, s_buf, len) == 0;
    }
    uint8_t digest[32];
    ok = ok && mbedtls_sha256_finish(&ctx, digest) == 0;
    mbedtls_sha256_free(&ctx);
    if (ok) {
        to_hex(s_sha256, digest, sizeof(digest));
    }
    return ok;
}

static void erase(void)
{
    const esp_err_t err = esp_core_dump_image_erase();
    if (err != ESP_OK) {
        rlog(RLOG_WARNING, TAG, "no se pudo borrar el core dump de la flash (%s)", esp_err_to_name(err));
    }
}

/* Arma el resumen que se manda antes del volcado. Devuelve NULL si no se puede leer. */
static char *build_info(void)
{
    esp_core_dump_summary_t *summary = calloc(1, sizeof(*summary));
    if (summary == NULL) {
        return NULL;
    }
    char *json = NULL;
    const esp_err_t err = esp_core_dump_get_summary(summary);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "summary_failed err=%s", esp_err_to_name(err));
        free(summary);
        return NULL;
    }
    char reason[MQTT_MSG_COREDUMP_REASON_MAX] = "";
    if (esp_core_dump_get_panic_reason(reason, sizeof(reason)) != ESP_OK) {
        reason[0] = '\0';
    }
    /* ESP-IDF guarda el comienzo del sha256 del ELF como texto, en un arreglo de uint8_t. */
    const char *elf_sha256 = (const char *)summary->app_elf_sha256;
    char version[sizeof(((esp_app_desc_t *)0)->version)];
    const bool has_version = find_version(elf_sha256, version, sizeof(version));
    mqtt_msg_coredump_info_t info = {
        .sha256 = s_sha256,
        .size = s_size,
        .fw = has_version ? version : NULL,
        .elf_sha256 = elf_sha256,
        .task = summary->exc_task,
        .pc = summary->exc_pc,
    };
#if CONFIG_IDF_TARGET_ARCH_XTENSA
    info.has_addr = true;
    info.addr = summary->ex_info.exc_vaddr;
    info.reason = reason[0] != '\0' ? reason : exception_name(summary->ex_info.exc_cause);
    info.backtrace = summary->exc_bt_info.bt;
    info.n_backtrace = summary->exc_bt_info.depth;
    info.backtrace_corrupted = summary->exc_bt_info.corrupted;
#else
    info.has_addr = true;
    info.addr = summary->ex_info.mtval;
    info.reason = reason[0] != '\0' ? reason : exception_name(summary->ex_info.mcause);
#endif
    json = mqtt_msg_coredump_info(&info);
    ESP_LOGW(TAG, "coredump_found size=%" PRIu32 " sha256=%.16s task=%s pc=0x%08" PRIx32 " reason=%s fw=%s",
             s_size, s_sha256, info.task, info.pc, info.reason != NULL ? info.reason : "?",
             info.fw != NULL ? info.fw : "?");
    free(summary);
    return json;
}

void coredump_init(void)
{
    s_partition = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    uint32_t first = BLANK_SIZE;
    if (s_partition == NULL || esp_partition_read(s_partition, 0, &first, sizeof(first)) != ESP_OK ||
        first == BLANK_SIZE) {
        return; /* no hubo ninguna falla desde el último borrado */
    }
    esp_err_t err = esp_core_dump_image_check();
    size_t addr = 0;
    size_t size = 0;
    if (err == ESP_OK) {
        err = esp_core_dump_image_get(&addr, &size);
    }
    if (err != ESP_OK || size == 0 || size > s_partition->size) {
        rlog(RLOG_WARNING, TAG, "había un core dump dañado en la flash (%s): se borra", esp_err_to_name(err));
        erase();
        return;
    }
    s_size = (uint32_t)size;
    s_n_parts = (s_size + MQTT_MSG_COREDUMP_CHUNK_MAX - 1) / MQTT_MSG_COREDUMP_CHUNK_MAX;
    s_acked = calloc(s_n_parts, 1);
    if (s_acked == NULL || !hash_image() || (s_info_json = build_info()) == NULL) {
        /* Queda en la flash: se intenta de nuevo en el próximo arranque. */
        rlog(RLOG_WARNING, TAG, "no se pudo leer el core dump de la flash: queda para el próximo arranque");
        free(s_acked);
        s_acked = NULL;
        return;
    }
    s_pending = true;
}

static void finish(void)
{
    erase();
    rlog(RLOG_INFO, TAG, "core dump de la última falla enviado al servidor (%" PRIu32 " bytes)", s_size);
    s_pending = false;
    mqtt_msg_free(s_info_json);
    s_info_json = NULL;
    free(s_acked);
    s_acked = NULL;
}

/* Publica una parte o el resumen. Devuelve el msg_id, o <= 0 si esp-mqtt no la tomó. */
static int send_part(int part)
{
    if (part == INFO_PART) {
        return mqtt_link_publish("coredump", s_info_json, 1, false);
    }
    const uint32_t off = (uint32_t)part * MQTT_MSG_COREDUMP_CHUNK_MAX;
    const size_t len = s_size - off < MQTT_MSG_COREDUMP_CHUNK_MAX ? s_size - off : MQTT_MSG_COREDUMP_CHUNK_MAX;
    if (esp_partition_read(s_partition, off, s_buf, len) != ESP_OK) {
        return -1;
    }
    char *json = mqtt_msg_coredump_chunk(s_sha256, off, s_buf, len);
    if (json == NULL) {
        return -1;
    }
    const int id = mqtt_link_publish("coredump", json, 1, false);
    mqtt_msg_free(json);
    return id;
}

/* La próxima parte sin confirmar de esta vuelta, el resumen primero. Devuelve false si no queda ninguna. */
static bool next_part(int *part)
{
    if (!s_info_acked && !s_info_sent) {
        *part = INFO_PART;
        return true;
    }
    while (s_next < s_n_parts && s_acked[s_next]) {
        ++s_next;
    }
    if (s_next >= s_n_parts) {
        return false;
    }
    *part = (int)s_next;
    return true;
}

void coredump_poll(int64_t now_us)
{
    if (!s_pending) {
        return;
    }
    if (s_info_acked && s_n_acked == s_n_parts) {
        finish();
        return;
    }
    /*
     * Se reconectó, el broker no confirma o terminó la vuelta y falta alguna
     * parte (se perdió su confirmación): se vuelve a mandar lo que falta. El
     * servidor descarta las partes repetidas.
     */
    int part;
    const uint32_t connects = mqtt_link_connects();
    const bool round_done = s_n_inflight == 0 && !next_part(&part);
    if (connects != s_connects || (s_n_inflight > 0 && now_us - s_progress_us > ACK_TIMEOUT_US) || round_done) {
        if (s_n_inflight > 0) {
            ESP_LOGI(TAG, "coredump_resend acked=%" PRIu32 "/%" PRIu32, s_n_acked, s_n_parts);
        }
        s_connects = connects;
        s_n_inflight = 0;
        s_next = 0;
        s_info_sent = false;
    }
    if (!mqtt_link_is_connected()) {
        return;
    }
    while (s_n_inflight < WINDOW && next_part(&part)) {
        const int id = send_part(part);
        if (id <= 0) {
            break; /* la cola de esp-mqtt está llena o se cortó: se sigue en la próxima vuelta */
        }
        if (s_n_inflight == 0) {
            s_progress_us = now_us;
        }
        s_inflight[s_n_inflight++] = (inflight_t){.part = part, .msg_id = id};
        if (part == INFO_PART) {
            s_info_sent = true;
        } else {
            ++s_next;
        }
    }
}

bool coredump_on_ack(int msg_id)
{
    for (size_t i = 0; i < s_n_inflight; ++i) {
        if (s_inflight[i].msg_id != msg_id) {
            continue;
        }
        const int part = s_inflight[i].part;
        if (part == INFO_PART) {
            s_info_acked = true;
        } else if (!s_acked[part]) {
            s_acked[part] = 1;
            ++s_n_acked;
        }
        s_inflight[i] = s_inflight[--s_n_inflight];
        s_progress_us = esp_timer_get_time();
        return true;
    }
    return false;
}
