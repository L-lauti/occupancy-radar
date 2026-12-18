#include "mqtt_msg.h"

#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "cJSON.h"

bool mqtt_msg_topic(char *out, size_t out_size, const char *device_id, const char *kind)
{
    if (out == NULL || out_size == 0) {
        return false;
    }
    out[0] = '\0';
    if (device_id == NULL || kind == NULL || device_id[0] == '\0' || strpbrk(device_id, "/+#") != NULL) {
        return false;
    }
    const int n = snprintf(out, out_size, MQTT_MSG_TOPIC_ROOT "/%s/%s", device_id, kind);
    if (n < 0 || (size_t)n >= out_size) {
        out[0] = '\0';
        return false;
    }
    return true;
}

/* Un objeto con "v" ya cargado. */
static cJSON *new_message(void)
{
    cJSON *msg = cJSON_CreateObject();
    if (msg != NULL && cJSON_AddNumberToObject(msg, "v", MQTT_MSG_VERSION) == NULL) {
        cJSON_Delete(msg);
        return NULL;
    }
    return msg;
}

/* Hora Unix con milisegundos, o nada si el reloj no está en hora. */
static bool add_ts(cJSON *msg, double ts)
{
    if (!(ts > 0)) {
        return true;
    }
    return cJSON_AddNumberToObject(msg, "ts", round(ts * 1000.0) / 1000.0) != NULL;
}

/* Imprime y libera el objeto. Si algo falló al armarlo (@p ok false) devuelve NULL. */
static char *finish(cJSON *msg, bool ok)
{
    char *json = ok && msg != NULL ? cJSON_PrintUnformatted(msg) : NULL;
    cJSON_Delete(msg);
    return json;
}

char *mqtt_msg_status_online(const char *type, const char *fw, const char *hw, const char *sensor,
                             const char *const *cmds, size_t n_cmds)
{
    if (type == NULL || fw == NULL || hw == NULL || sensor == NULL || (cmds == NULL && n_cmds > 0)) {
        return NULL;
    }
    cJSON *msg = new_message();
    bool ok = msg != NULL && cJSON_AddStringToObject(msg, "state", "online") != NULL &&
              cJSON_AddStringToObject(msg, "type", type) != NULL && cJSON_AddStringToObject(msg, "fw", fw) != NULL &&
              cJSON_AddStringToObject(msg, "hw", hw) != NULL &&
              cJSON_AddStringToObject(msg, "sensor", sensor) != NULL;
    cJSON *list = ok ? cJSON_AddArrayToObject(msg, "cmds") : NULL;
    ok = ok && list != NULL;
    for (size_t i = 0; ok && i < n_cmds; ++i) {
        cJSON *name = cmds[i] != NULL ? cJSON_CreateString(cmds[i]) : NULL;
        ok = name != NULL && cJSON_AddItemToArray(list, name);
        if (!ok) {
            cJSON_Delete(name);
        }
    }
    return finish(msg, ok);
}

char *mqtt_msg_status_offline(const char *reason)
{
    if (reason == NULL) {
        return NULL;
    }
    cJSON *msg = new_message();
    const bool ok = msg != NULL && cJSON_AddStringToObject(msg, "state", "offline") != NULL &&
                    cJSON_AddStringToObject(msg, "reason", reason) != NULL;
    return finish(msg, ok);
}

char *mqtt_msg_telemetry(double ts, unsigned count, const mqtt_msg_target_t *targets, size_t n_targets)
{
    if (targets == NULL && n_targets > 0) {
        return NULL;
    }
    cJSON *msg = new_message();
    bool ok = msg != NULL && add_ts(msg, ts) && cJSON_AddNumberToObject(msg, "count", count) != NULL;
    cJSON *list = ok ? cJSON_AddArrayToObject(msg, "targets") : NULL;
    ok = ok && list != NULL;
    for (size_t i = 0; ok && i < n_targets; ++i) {
        cJSON *t = cJSON_CreateObject();
        ok = t != NULL && cJSON_AddNumberToObject(t, "x", targets[i].x) != NULL &&
             cJSON_AddNumberToObject(t, "y", targets[i].y) != NULL &&
             cJSON_AddNumberToObject(t, "speed", targets[i].speed) != NULL &&
             cJSON_AddNumberToObject(t, "res", targets[i].res) != NULL &&
             cJSON_AddBoolToObject(t, "counted", targets[i].counted) != NULL;
        if (ok) {
            ok = cJSON_AddItemToArray(list, t);
        }
        if (!ok) {
            cJSON_Delete(t);
        }
    }
    return finish(msg, ok);
}

/* Un evento con ts, seq y type ya cargados. */
static cJSON *new_event(double ts, uint32_t seq, const char *type)
{
    cJSON *msg = new_message();
    if (msg != NULL && !(add_ts(msg, ts) && cJSON_AddNumberToObject(msg, "seq", seq) != NULL &&
                         cJSON_AddStringToObject(msg, "type", type) != NULL)) {
        cJSON_Delete(msg);
        return NULL;
    }
    return msg;
}

char *mqtt_msg_count_changed(double ts, uint32_t seq, unsigned count, unsigned prev)
{
    cJSON *msg = new_event(ts, seq, "count_changed");
    const bool ok = msg != NULL && cJSON_AddNumberToObject(msg, "count", count) != NULL &&
                    cJSON_AddNumberToObject(msg, "prev", prev) != NULL;
    return finish(msg, ok);
}

char *mqtt_msg_zone_changed(double ts, uint32_t seq, const char *zone, unsigned count, unsigned prev)
{
    if (zone == NULL || zone[0] == '\0') {
        return NULL;
    }
    cJSON *msg = new_event(ts, seq, "zone_changed");
    const bool ok = msg != NULL && cJSON_AddStringToObject(msg, "zone", zone) != NULL &&
                    cJSON_AddNumberToObject(msg, "count", count) != NULL &&
                    cJSON_AddNumberToObject(msg, "prev", prev) != NULL;
    return finish(msg, ok);
}

char *mqtt_msg_line_crossed(double ts, uint32_t seq, bool inward)
{
    cJSON *msg = new_event(ts, seq, "line_crossed");
    const bool ok = msg != NULL && cJSON_AddStringToObject(msg, "dir", inward ? "in" : "out") != NULL;
    return finish(msg, ok);
}

char *mqtt_msg_diag(const mqtt_msg_diag_t *diag)
{
    if (diag == NULL || diag->fw == NULL || diag->reset_reason == NULL) {
        return NULL;
    }
    cJSON *msg = new_message();
    bool ok = msg != NULL && cJSON_AddStringToObject(msg, "fw", diag->fw) != NULL &&
              cJSON_AddNumberToObject(msg, "uptime_s", diag->uptime_s) != NULL &&
              cJSON_AddStringToObject(msg, "reset_reason", diag->reset_reason) != NULL;
    /* Lo que no se pudo medir va como null: el servidor lo ignora sin confundirlo con un cero. */
    if (ok) {
        ok = diag->has_rssi ? cJSON_AddNumberToObject(msg, "rssi", diag->rssi) != NULL
                            : cJSON_AddNullToObject(msg, "rssi") != NULL;
    }
    ok = ok && cJSON_AddNumberToObject(msg, "heap_min", diag->heap_min) != NULL;
    if (ok) {
        ok = diag->has_temp
                 ? cJSON_AddNumberToObject(msg, "temp_c", round((double)diag->temp_c * 10.0) / 10.0) != NULL
                 : cJSON_AddNullToObject(msg, "temp_c") != NULL;
    }
    ok = ok && cJSON_AddNumberToObject(msg, "queue_len", diag->queue_len) != NULL &&
         cJSON_AddNumberToObject(msg, "dropped", diag->dropped) != NULL;
    return finish(msg, ok);
}

char *mqtt_msg_log(double ts, const char *level, const char *tag, const char *text)
{
    if (level == NULL || tag == NULL || text == NULL) {
        return NULL;
    }
    cJSON *msg = new_message();
    const bool ok = msg != NULL && add_ts(msg, ts) && cJSON_AddStringToObject(msg, "level", level) != NULL &&
                    cJSON_AddStringToObject(msg, "tag", tag) != NULL &&
                    cJSON_AddStringToObject(msg, "msg", text) != NULL;
    return finish(msg, ok);
}

char *mqtt_msg_cmd_ack(const char *id, const char *status, int progress, const char *detail)
{
    if (id == NULL || status == NULL) {
        return NULL;
    }
    cJSON *msg = new_message();
    bool ok = msg != NULL && cJSON_AddStringToObject(msg, "id", id) != NULL &&
              cJSON_AddStringToObject(msg, "status", status) != NULL;
    if (ok && progress >= 0 && progress <= 100) {
        ok = cJSON_AddNumberToObject(msg, "progress", progress) != NULL;
    }
    if (ok && detail != NULL) {
        ok = cJSON_AddStringToObject(msg, "detail", detail) != NULL;
    }
    return finish(msg, ok);
}

/* 0x y 8 dígitos: los PC se mandan como texto, que es como se buscan en el ELF. */
static cJSON *hex32(uint32_t value)
{
    char text[11];
    snprintf(text, sizeof(text), "0x%08" PRIx32, value);
    return cJSON_CreateString(text);
}

static bool is_sha256(const char *text)
{
    if (text == NULL || strlen(text) != 64) {
        return false;
    }
    return strspn(text, "0123456789abcdef") == 64;
}

char *mqtt_msg_coredump_info(const mqtt_msg_coredump_info_t *info)
{
    if (info == NULL || !is_sha256(info->sha256) || info->size == 0 || info->elf_sha256 == NULL || info->task == NULL || (info->backtrace == NULL && info->n_backtrace > 0)) {
        return NULL;
    }
    cJSON *msg = new_message();
    cJSON *pc = hex32(info->pc);
    bool ok = msg != NULL && pc != NULL && cJSON_AddStringToObject(msg, "sha256", info->sha256) != NULL &&
              cJSON_AddNumberToObject(msg, "size", info->size) != NULL &&
              (info->fw != NULL ? cJSON_AddStringToObject(msg, "fw", info->fw) : cJSON_AddNullToObject(msg, "fw")) !=
                  NULL &&
              cJSON_AddStringToObject(msg, "elf_sha256", info->elf_sha256) != NULL &&
              cJSON_AddStringToObject(msg, "task", info->task) != NULL && cJSON_AddItemToObject(msg, "pc", pc);
    if (!ok) {
        cJSON_Delete(pc); /* no quedó dentro de msg */
    }
    if (ok && info->has_addr) {
        cJSON *addr = hex32(info->addr);
        ok = addr != NULL && cJSON_AddItemToObject(msg, "addr", addr);
        if (!ok) {
            cJSON_Delete(addr);
        }
    }
    if (ok && info->reason != NULL) {
        char reason[MQTT_MSG_COREDUMP_REASON_MAX];
        snprintf(reason, sizeof(reason), "%s", info->reason);
        ok = cJSON_AddStringToObject(msg, "reason", reason) != NULL;
    }
    if (ok && info->n_backtrace > 0) {
        cJSON *list = cJSON_AddArrayToObject(msg, "backtrace");
        ok = list != NULL;
        const size_t n = info->n_backtrace < MQTT_MSG_COREDUMP_BT_MAX ? info->n_backtrace : MQTT_MSG_COREDUMP_BT_MAX;
        for (size_t i = 0; ok && i < n; ++i) {
            cJSON *addr = hex32(info->backtrace[i]);
            ok = addr != NULL && cJSON_AddItemToArray(list, addr);
            if (!ok) {
                cJSON_Delete(addr);
            }
        }
        ok = ok && cJSON_AddBoolToObject(msg, "backtrace_corrupted", info->backtrace_corrupted) != NULL;
    }
    return finish(msg, ok);
}

/* Base64 estándar, con relleno. @p out tiene que tener lugar para 4 * ceil(len / 3) + 1 caracteres. */
static void base64_encode(char *out, const uint8_t *in, size_t len)
{
    static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t o = 0;
    size_t i = 0;
    for (; i + 2 < len; i += 3) {
        const uint32_t n = (uint32_t)in[i] << 16 | (uint32_t)in[i + 1] << 8 | (uint32_t)in[i + 2];
        out[o++] = ALPHABET[(n >> 18) & 0x3F];
        out[o++] = ALPHABET[(n >> 12) & 0x3F];
        out[o++] = ALPHABET[(n >> 6) & 0x3F];
        out[o++] = ALPHABET[n & 0x3F];
    }
    if (i < len) {
        const uint32_t n = (uint32_t)in[i] << 16 | (i + 1 < len ? (uint32_t)in[i + 1] << 8 : 0);
        out[o++] = ALPHABET[(n >> 18) & 0x3F];
        out[o++] = ALPHABET[(n >> 12) & 0x3F];
        out[o++] = i + 1 < len ? ALPHABET[(n >> 6) & 0x3F] : '=';
        out[o++] = '=';
    }
    out[o] = '\0';
}

char *mqtt_msg_coredump_chunk(const char *sha256, uint32_t off, const uint8_t *data, size_t len)
{
    if (!is_sha256(sha256) || data == NULL || len == 0 || len > MQTT_MSG_COREDUMP_CHUNK_MAX) {
        return NULL;
    }
    char encoded[(MQTT_MSG_COREDUMP_CHUNK_MAX + 2) / 3 * 4 + 1];
    base64_encode(encoded, data, len);
    cJSON *msg = new_message();
    const bool ok = msg != NULL && cJSON_AddStringToObject(msg, "sha256", sha256) != NULL &&
                    cJSON_AddNumberToObject(msg, "off", off) != NULL &&
                    cJSON_AddStringToObject(msg, "data", encoded) != NULL;
    return finish(msg, ok);
}

void mqtt_msg_free(char *json)
{
    cJSON_free(json);
}

/* Copia un string del objeto si existe y entra completo (con el NUL) en @p out. */
static bool copy_string(const cJSON *obj, const char *key, char *out, size_t out_size)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsString(item) || item->valuestring == NULL) {
        return false;
    }
    const size_t len = strlen(item->valuestring);
    if (len == 0 || len >= out_size) {
        return false;
    }
    memcpy(out, item->valuestring, len + 1);
    return true;
}

mqtt_msg_cmd_result_t mqtt_msg_parse_cmd(const char *data, size_t len, mqtt_msg_cmd_t *out)
{
    if (out == NULL) {
        return MQTT_MSG_CMD_BAD_JSON;
    }
    memset(out, 0, sizeof(*out));
    if (data == NULL || len == 0) {
        return MQTT_MSG_CMD_BAD_JSON;
    }
    cJSON *msg = cJSON_ParseWithLength(data, len);
    mqtt_msg_cmd_result_t result = MQTT_MSG_CMD_OK;
    if (!cJSON_IsObject(msg)) {
        result = MQTT_MSG_CMD_BAD_JSON;
    } else if (!copy_string(msg, "id", out->id, sizeof(out->id))) {
        result = MQTT_MSG_CMD_NO_ID;
    } else {
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(msg, "v");
        if (!cJSON_IsNumber(v) || v->valuedouble != MQTT_MSG_VERSION) {
            result = MQTT_MSG_CMD_BAD_VERSION;
        } else if (!copy_string(msg, "cmd", out->cmd, sizeof(out->cmd))) {
            result = MQTT_MSG_CMD_NO_CMD;
        }
    }
    cJSON_Delete(msg);
    return result;
}

bool mqtt_msg_parse_ota_args(const char *data, size_t len, mqtt_msg_ota_args_t *out)
{
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (data == NULL || len == 0) {
        return false;
    }
    cJSON *msg = cJSON_ParseWithLength(data, len);
    const cJSON *args = cJSON_GetObjectItemCaseSensitive(msg, "args");
    const cJSON *size = cJSON_GetObjectItemCaseSensitive(args, "size");
    bool ok = cJSON_IsObject(args) && copy_string(args, "version", out->version, sizeof(out->version)) &&
              copy_string(args, "url", out->url, sizeof(out->url)) &&
              copy_string(args, "sha256", out->sha256, sizeof(out->sha256)) && cJSON_IsNumber(size) &&
              size->valuedouble >= 1.0 && size->valuedouble <= (double)UINT32_MAX &&
              floor(size->valuedouble) == size->valuedouble;
    if (ok) {
        out->size = (uint32_t)size->valuedouble;
    } else {
        memset(out, 0, sizeof(*out));
    }
    cJSON_Delete(msg);
    return ok;
}
