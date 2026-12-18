#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "mqtt_msg.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

/* --- Ayudantes ------------------------------------------------------------- */

/* Parsea lo que devolvió un armador y lo libera. */
static cJSON *parse(char *json)
{
    TEST_ASSERT_NOT_NULL(json);
    cJSON *obj = cJSON_Parse(json);
    mqtt_msg_free(json);
    TEST_ASSERT_TRUE(cJSON_IsObject(obj));
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, "v");
    TEST_ASSERT_TRUE(cJSON_IsNumber(v));
    TEST_ASSERT_EQUAL_INT(1, v->valueint);
    return obj;
}

static const char *str(const cJSON *obj, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsString(item), key);
    return item->valuestring;
}

static double num(const cJSON *obj, const char *key)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    TEST_ASSERT_TRUE_MESSAGE(cJSON_IsNumber(item), key);
    return item->valuedouble;
}

static int has(const cJSON *obj, const char *key)
{
    return cJSON_HasObjectItem(obj, key);
}

/* --- Topics ---------------------------------------------------------------- */

static void test_topic(void)
{
    char out[MQTT_MSG_TOPIC_MAX];
    TEST_ASSERT_TRUE(mqtt_msg_topic(out, sizeof(out), "occ-dffc76", "cmd/ack"));
    TEST_ASSERT_EQUAL_STRING("occ/v1/occ-dffc76/cmd/ack", out);
}

static void test_topic_rejects_bad_ids_and_overflow(void)
{
    char out[MQTT_MSG_TOPIC_MAX];
    TEST_ASSERT_FALSE(mqtt_msg_topic(out, sizeof(out), "", "status"));
    TEST_ASSERT_EQUAL_STRING("", out);
    TEST_ASSERT_FALSE(mqtt_msg_topic(out, sizeof(out), "occ/x", "status"));
    TEST_ASSERT_FALSE(mqtt_msg_topic(out, sizeof(out), "occ+", "status"));
    TEST_ASSERT_FALSE(mqtt_msg_topic(out, sizeof(out), "occ#", "status"));
    TEST_ASSERT_FALSE(mqtt_msg_topic(out, sizeof(out), NULL, "status"));
    TEST_ASSERT_FALSE(mqtt_msg_topic(out, sizeof(out), "occ-1", NULL));

    char small[16];
    TEST_ASSERT_FALSE(mqtt_msg_topic(small, sizeof(small), "occ-dffc76", "telemetry"));
    TEST_ASSERT_EQUAL_STRING("", small);
    TEST_ASSERT_FALSE(mqtt_msg_topic(NULL, 10, "occ-1", "status"));

    /* Un id de 40 caracteres (el máximo de devcfg) entra con el topic más largo. */
    char id[41];
    memset(id, 'a', 40);
    id[40] = '\0';
    TEST_ASSERT_TRUE(mqtt_msg_topic(out, sizeof(out), id, "cmd/ack"));
}

/* --- Armadores ------------------------------------------------------------- */

static void test_status_online(void)
{
    const char *cmds[] = {"reboot", "identify"};
    cJSON *obj = parse(mqtt_msg_status_online("radar-node", "0.2.0", "esp32c3", "LD2450", cmds, 2));
    TEST_ASSERT_EQUAL_STRING("online", str(obj, "state"));
    TEST_ASSERT_EQUAL_STRING("radar-node", str(obj, "type"));
    TEST_ASSERT_EQUAL_STRING("0.2.0", str(obj, "fw"));
    TEST_ASSERT_EQUAL_STRING("esp32c3", str(obj, "hw"));
    TEST_ASSERT_EQUAL_STRING("LD2450", str(obj, "sensor"));
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(obj, "cmds");
    TEST_ASSERT_TRUE(cJSON_IsArray(list));
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(list));
    TEST_ASSERT_EQUAL_STRING("identify", cJSON_GetArrayItem(list, 1)->valuestring);
    cJSON_Delete(obj);

    /* Sin comandos la lista va vacía; un nombre nulo es un error. */
    obj = parse(mqtt_msg_status_online("radar-node", "0.2.0", "esp32c3", "LD2450", NULL, 0));
    TEST_ASSERT_EQUAL_INT(0, cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(obj, "cmds")));
    cJSON_Delete(obj);
    const char *bad[] = {"reboot", NULL};
    TEST_ASSERT_NULL(mqtt_msg_status_online("radar-node", "0.2.0", "esp32c3", "LD2450", bad, 2));
    TEST_ASSERT_NULL(mqtt_msg_status_online(NULL, "0.2.0", "esp32c3", "LD2450", NULL, 0));
    TEST_ASSERT_NULL(mqtt_msg_status_online("radar-node", "0.2.0", "esp32c3", "LD2450", NULL, 1));
}

static void test_status_offline(void)
{
    cJSON *obj = parse(mqtt_msg_status_offline("conn_lost"));
    TEST_ASSERT_EQUAL_STRING("offline", str(obj, "state"));
    TEST_ASSERT_EQUAL_STRING("conn_lost", str(obj, "reason"));
    cJSON_Delete(obj);
    TEST_ASSERT_NULL(mqtt_msg_status_offline(NULL));
}

static void test_telemetry(void)
{
    /* El conteo es el de la lógica de ocupación: el segundo objetivo es un reflejo y no cuenta. */
    const mqtt_msg_target_t targets[] = {{-120, 1500, -16, 360, true}, {300, 2600, 0, 320, false}};
    cJSON *obj = parse(mqtt_msg_telemetry(1767225600.12345, 1, targets, 2));
    TEST_ASSERT_EQUAL_DOUBLE(1767225600.123, num(obj, "ts"));
    TEST_ASSERT_EQUAL_DOUBLE(1, num(obj, "count"));
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(obj, "targets");
    TEST_ASSERT_EQUAL_INT(2, cJSON_GetArraySize(list));
    const cJSON *t = cJSON_GetArrayItem(list, 0);
    TEST_ASSERT_EQUAL_DOUBLE(-120, num(t, "x"));
    TEST_ASSERT_EQUAL_DOUBLE(1500, num(t, "y"));
    TEST_ASSERT_EQUAL_DOUBLE(-16, num(t, "speed"));
    TEST_ASSERT_EQUAL_DOUBLE(360, num(t, "res"));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(t, "counted")));
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(list, 1), "counted")));
    cJSON_Delete(obj);
}

static void test_telemetry_empty_and_without_clock(void)
{
    /* Sin objetivos a la vista el conteo puede seguir en 2: son personas que el radar dejó de ver hace poco. */
    cJSON *obj = parse(mqtt_msg_telemetry(0, 2, NULL, 0));
    TEST_ASSERT_FALSE(has(obj, "ts"));
    TEST_ASSERT_EQUAL_DOUBLE(2, num(obj, "count"));
    TEST_ASSERT_EQUAL_INT(0, cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(obj, "targets")));
    cJSON_Delete(obj);
    TEST_ASSERT_NULL(mqtt_msg_telemetry(1.0, 0, NULL, 1));
}

static void test_count_changed(void)
{
    cJSON *obj = parse(mqtt_msg_count_changed(1767225600.5, 4294967295u, 2, 1));
    TEST_ASSERT_EQUAL_STRING("count_changed", str(obj, "type"));
    TEST_ASSERT_EQUAL_DOUBLE(4294967295.0, num(obj, "seq"));
    TEST_ASSERT_EQUAL_DOUBLE(2, num(obj, "count"));
    TEST_ASSERT_EQUAL_DOUBLE(1, num(obj, "prev"));
    TEST_ASSERT_EQUAL_DOUBLE(1767225600.5, num(obj, "ts"));
    cJSON_Delete(obj);

    /* seq grande sin decimales ni notación exponencial: el servidor lo lee como entero. */
    char *json = mqtt_msg_count_changed(-1, 4294967295u, 0, 1);
    TEST_ASSERT_NOT_NULL(strstr(json, "\"seq\":4294967295"));
    TEST_ASSERT_NULL(strstr(json, "\"ts\""));
    mqtt_msg_free(json);
}

static void test_zone_changed(void)
{
    cJSON *obj = parse(mqtt_msg_zone_changed(1767225600.5, 7, "escritorio", 1, 0));
    TEST_ASSERT_EQUAL_STRING("zone_changed", str(obj, "type"));
    TEST_ASSERT_EQUAL_DOUBLE(7, num(obj, "seq"));
    TEST_ASSERT_EQUAL_STRING("escritorio", str(obj, "zone"));
    TEST_ASSERT_EQUAL_DOUBLE(1, num(obj, "count"));
    TEST_ASSERT_EQUAL_DOUBLE(0, num(obj, "prev"));
    cJSON_Delete(obj);
    TEST_ASSERT_NULL(mqtt_msg_zone_changed(1.0, 1, NULL, 1, 0));
    TEST_ASSERT_NULL(mqtt_msg_zone_changed(1.0, 1, "", 1, 0));
}

static void test_line_crossed(void)
{
    cJSON *obj = parse(mqtt_msg_line_crossed(1767225600.5, 8, true));
    TEST_ASSERT_EQUAL_STRING("line_crossed", str(obj, "type"));
    TEST_ASSERT_EQUAL_DOUBLE(8, num(obj, "seq"));
    TEST_ASSERT_EQUAL_STRING("in", str(obj, "dir"));
    cJSON_Delete(obj);
    obj = parse(mqtt_msg_line_crossed(0, 9, false));
    TEST_ASSERT_EQUAL_STRING("out", str(obj, "dir"));
    TEST_ASSERT_FALSE(has(obj, "ts"));
    cJSON_Delete(obj);
}

static void test_diag(void)
{
    const mqtt_msg_diag_t d = {
        .fw = "0.2.0",
        .uptime_s = 3600,
        .reset_reason = "power_on",
        .has_rssi = true,
        .rssi = -61,
        .heap_min = 182344,
        .has_temp = true,
        .temp_c = 41.26f,
        .queue_len = 0,
        .dropped = 3,
    };
    cJSON *obj = parse(mqtt_msg_diag(&d));
    TEST_ASSERT_EQUAL_STRING("0.2.0", str(obj, "fw"));
    TEST_ASSERT_EQUAL_DOUBLE(3600, num(obj, "uptime_s"));
    TEST_ASSERT_EQUAL_STRING("power_on", str(obj, "reset_reason"));
    TEST_ASSERT_EQUAL_DOUBLE(-61, num(obj, "rssi"));
    TEST_ASSERT_EQUAL_DOUBLE(182344, num(obj, "heap_min"));
    TEST_ASSERT_EQUAL_DOUBLE(41.3, num(obj, "temp_c"));
    TEST_ASSERT_EQUAL_DOUBLE(0, num(obj, "queue_len"));
    TEST_ASSERT_EQUAL_DOUBLE(3, num(obj, "dropped"));
    cJSON_Delete(obj);
}

static void test_diag_unknown_values_are_null(void)
{
    const mqtt_msg_diag_t d = {.fw = "0.2.0", .reset_reason = "sw"};
    cJSON *obj = parse(mqtt_msg_diag(&d));
    TEST_ASSERT_TRUE(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(obj, "rssi")));
    TEST_ASSERT_TRUE(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(obj, "temp_c")));
    cJSON_Delete(obj);
    const mqtt_msg_diag_t no_fw = {.reset_reason = "sw"};
    TEST_ASSERT_NULL(mqtt_msg_diag(&no_fw));
    TEST_ASSERT_NULL(mqtt_msg_diag(NULL));
}

static const char *const DUMP_SHA = "9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a08";

static void test_coredump_info(void)
{
    const uint32_t bt[] = {0x400d5a3c, 0x400d6b10, 0x40088e21};
    const mqtt_msg_coredump_info_t info = {
        .sha256 = DUMP_SHA,
        .size = 24576,
        .fw = "0.4.0",
        .elf_sha256 = "3c1f0a9be",
        .task = "commands",
        .pc = 0x400d5a3c,
        .reason = "LoadProhibited",
        .has_addr = true,
        .addr = 0,
        .backtrace = bt,
        .n_backtrace = 3,
    };
    cJSON *obj = parse(mqtt_msg_coredump_info(&info));
    TEST_ASSERT_EQUAL_STRING(DUMP_SHA, str(obj, "sha256"));
    TEST_ASSERT_EQUAL_DOUBLE(24576, num(obj, "size"));
    TEST_ASSERT_EQUAL_STRING("0.4.0", str(obj, "fw"));
    TEST_ASSERT_EQUAL_STRING("3c1f0a9be", str(obj, "elf_sha256"));
    TEST_ASSERT_EQUAL_STRING("commands", str(obj, "task"));
    TEST_ASSERT_EQUAL_STRING("0x400d5a3c", str(obj, "pc"));
    TEST_ASSERT_EQUAL_STRING("LoadProhibited", str(obj, "reason"));
    TEST_ASSERT_EQUAL_STRING("0x00000000", str(obj, "addr"));
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(obj, "backtrace");
    TEST_ASSERT_EQUAL_INT(3, cJSON_GetArraySize(list));
    TEST_ASSERT_EQUAL_STRING("0x40088e21", cJSON_GetArrayItem(list, 2)->valuestring);
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(obj, "backtrace_corrupted")));
    cJSON_Delete(obj);
}

static void test_coredump_info_optional_fields_and_limits(void)
{
    /* Sin motivo, dirección ni backtrace (RISC-V): no se mandan los campos. Sin la versión, null. */
    mqtt_msg_coredump_info_t info = {
        .sha256 = DUMP_SHA, .size = 100, .elf_sha256 = "3c1f0a9be", .task = "main", .pc = 0x42000010};
    cJSON *obj = parse(mqtt_msg_coredump_info(&info));
    TEST_ASSERT_TRUE(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(obj, "fw")));
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(obj, "addr"));
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(obj, "reason"));
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(obj, "backtrace"));
    TEST_ASSERT_NULL(cJSON_GetObjectItemCaseSensitive(obj, "backtrace_corrupted"));
    cJSON_Delete(obj);

    /* Un motivo largo se recorta y el backtrace se corta en MQTT_MSG_COREDUMP_BT_MAX. */
    char reason[300];
    memset(reason, 'x', sizeof(reason) - 1);
    reason[sizeof(reason) - 1] = '\0';
    uint32_t bt[MQTT_MSG_COREDUMP_BT_MAX + 4] = {0};
    info.reason = reason;
    info.backtrace = bt;
    info.n_backtrace = MQTT_MSG_COREDUMP_BT_MAX + 4;
    info.backtrace_corrupted = true;
    obj = parse(mqtt_msg_coredump_info(&info));
    TEST_ASSERT_EQUAL_size_t(MQTT_MSG_COREDUMP_REASON_MAX - 1, strlen(str(obj, "reason")));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_COREDUMP_BT_MAX, cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(obj, "backtrace")));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj, "backtrace_corrupted")));
    cJSON_Delete(obj);

    /* Datos que faltan o no sirven. */
    info = (mqtt_msg_coredump_info_t){.sha256 = "abc", .size = 100, .fw = "0.4.0", .elf_sha256 = "3c", .task = "main"};
    TEST_ASSERT_NULL(mqtt_msg_coredump_info(&info));
    info.sha256 = "9F86D081884C7D659A2FEAA0C55AD015A3BF4F1B2B0B822CD15D6C15B0F00A08";
    TEST_ASSERT_NULL(mqtt_msg_coredump_info(&info));
    info.sha256 = DUMP_SHA;
    info.size = 0;
    TEST_ASSERT_NULL(mqtt_msg_coredump_info(&info));
    info.size = 100;
    info.task = NULL;
    TEST_ASSERT_NULL(mqtt_msg_coredump_info(&info));
    info.task = "main";
    info.n_backtrace = 2;
    TEST_ASSERT_NULL(mqtt_msg_coredump_info(&info));
    TEST_ASSERT_NULL(mqtt_msg_coredump_info(NULL));
}

static void test_coredump_chunk_base64(void)
{
    /* Los tres casos de relleno del base64 (RFC 4648). */
    const struct {
        const char *raw;
        const char *encoded;
    } cases[] = {{"f", "Zg=="}, {"fo", "Zm8="}, {"foo", "Zm9v"}, {"foob", "Zm9vYg=="}, {"fooba", "Zm9vYmE="},
                 {"foobar", "Zm9vYmFy"}};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        cJSON *obj = parse(mqtt_msg_coredump_chunk(DUMP_SHA, 1024, (const uint8_t *)cases[i].raw,
                                                   strlen(cases[i].raw)));
        TEST_ASSERT_EQUAL_STRING(DUMP_SHA, str(obj, "sha256"));
        TEST_ASSERT_EQUAL_DOUBLE(1024, num(obj, "off"));
        TEST_ASSERT_EQUAL_STRING(cases[i].encoded, str(obj, "data"));
        cJSON_Delete(obj);
    }
}

static void test_coredump_chunk_limits(void)
{
    static uint8_t data[MQTT_MSG_COREDUMP_CHUNK_MAX + 1];
    for (size_t i = 0; i < sizeof(data); ++i) {
        data[i] = (uint8_t)(i * 7u);
    }
    char *json = mqtt_msg_coredump_chunk(DUMP_SHA, 0, data, MQTT_MSG_COREDUMP_CHUNK_MAX);
    TEST_ASSERT_NOT_NULL(json);
    /* Con el topic y el encabezado MQTT tiene que entrar en el buffer de 1024 bytes de esp-mqtt. */
    TEST_ASSERT_LESS_THAN_size_t(900, strlen(json));
    cJSON *obj = parse(json);
    TEST_ASSERT_EQUAL_size_t((MQTT_MSG_COREDUMP_CHUNK_MAX + 2) / 3 * 4, strlen(str(obj, "data")));
    cJSON_Delete(obj);
    TEST_ASSERT_NULL(mqtt_msg_coredump_chunk(DUMP_SHA, 0, data, MQTT_MSG_COREDUMP_CHUNK_MAX + 1));
    TEST_ASSERT_NULL(mqtt_msg_coredump_chunk(DUMP_SHA, 0, data, 0));
    TEST_ASSERT_NULL(mqtt_msg_coredump_chunk(DUMP_SHA, 0, NULL, 4));
    TEST_ASSERT_NULL(mqtt_msg_coredump_chunk("abc", 0, data, 4));
}

static void test_log_escapes_text(void)
{
    cJSON *obj = parse(mqtt_msg_log(1767225600, "warning", "radar", "dijo \"hola\"\ny chau\\"));
    TEST_ASSERT_EQUAL_STRING("warning", str(obj, "level"));
    TEST_ASSERT_EQUAL_STRING("radar", str(obj, "tag"));
    TEST_ASSERT_EQUAL_STRING("dijo \"hola\"\ny chau\\", str(obj, "msg"));
    cJSON_Delete(obj);
    TEST_ASSERT_NULL(mqtt_msg_log(0, "info", "x", NULL));
}

static void test_cmd_ack(void)
{
    cJSON *obj = parse(mqtt_msg_cmd_ack("c-9f1d2e4a7b3c", "in_progress", 40, "descargando"));
    TEST_ASSERT_EQUAL_STRING("c-9f1d2e4a7b3c", str(obj, "id"));
    TEST_ASSERT_EQUAL_STRING("in_progress", str(obj, "status"));
    TEST_ASSERT_EQUAL_DOUBLE(40, num(obj, "progress"));
    TEST_ASSERT_EQUAL_STRING("descargando", str(obj, "detail"));
    cJSON_Delete(obj);

    /* Sin progreso ni detalle esos campos no van. */
    obj = parse(mqtt_msg_cmd_ack("c-1", "done", -1, NULL));
    TEST_ASSERT_FALSE(has(obj, "progress"));
    TEST_ASSERT_FALSE(has(obj, "detail"));
    cJSON_Delete(obj);
    obj = parse(mqtt_msg_cmd_ack("c-1", "done", 101, NULL));
    TEST_ASSERT_FALSE(has(obj, "progress"));
    cJSON_Delete(obj);
    TEST_ASSERT_NULL(mqtt_msg_cmd_ack(NULL, "done", -1, NULL));
}

/* --- Lectura de comandos --------------------------------------------------- */

static mqtt_msg_cmd_result_t parse_cmd(const char *text, mqtt_msg_cmd_t *out)
{
    return mqtt_msg_parse_cmd(text, strlen(text), out);
}

static void test_parse_cmd(void)
{
    mqtt_msg_cmd_t cmd;
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_OK,
                          parse_cmd("{\"v\":1,\"id\":\"c-9f1d2e4a7b3c\",\"cmd\":\"identify\",\"args\":{}}", &cmd));
    TEST_ASSERT_EQUAL_STRING("c-9f1d2e4a7b3c", cmd.id);
    TEST_ASSERT_EQUAL_STRING("identify", cmd.cmd);
}

static void test_parse_cmd_without_nul_terminator(void)
{
    /* esp-mqtt entrega el payload sin NUL al final. Copiado a un buffer justo, con ASan cualquier lectura
     * de más rompe el test. */
    const char text[] = "{\"v\":1,\"id\":\"c-1\",\"cmd\":\"reboot\"}";
    const size_t len = sizeof(text) - 1;
    char *exact = malloc(len);
    TEST_ASSERT_NOT_NULL(exact);
    memcpy(exact, text, len);
    mqtt_msg_cmd_t cmd;
    const mqtt_msg_cmd_result_t result = mqtt_msg_parse_cmd(exact, len, &cmd);
    free(exact);
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_OK, result);
    TEST_ASSERT_EQUAL_STRING("reboot", cmd.cmd);
}

static void test_parse_cmd_errors(void)
{
    mqtt_msg_cmd_t cmd;
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_BAD_JSON, parse_cmd("no es json", &cmd));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_BAD_JSON, parse_cmd("[1,2]", &cmd));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_BAD_JSON, mqtt_msg_parse_cmd(NULL, 3, &cmd));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_BAD_JSON, mqtt_msg_parse_cmd("{}", 0, &cmd));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_BAD_JSON, mqtt_msg_parse_cmd("{}", 2, NULL));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_NO_ID, parse_cmd("{\"v\":1,\"cmd\":\"reboot\"}", &cmd));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_NO_ID, parse_cmd("{\"v\":1,\"id\":\"\",\"cmd\":\"reboot\"}", &cmd));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_NO_ID, parse_cmd("{\"v\":1,\"id\":7,\"cmd\":\"reboot\"}", &cmd));

    /* Con versión equivocada o sin comando el id queda cargado para poder contestar failed. */
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_BAD_VERSION, parse_cmd("{\"v\":2,\"id\":\"c-2\",\"cmd\":\"reboot\"}", &cmd));
    TEST_ASSERT_EQUAL_STRING("c-2", cmd.id);
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_BAD_VERSION, parse_cmd("{\"id\":\"c-3\",\"cmd\":\"reboot\"}", &cmd));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_BAD_VERSION, parse_cmd("{\"v\":\"1\",\"id\":\"c-3\",\"cmd\":\"x\"}", &cmd));
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_NO_CMD, parse_cmd("{\"v\":1,\"id\":\"c-4\"}", &cmd));
    TEST_ASSERT_EQUAL_STRING("c-4", cmd.id);
    TEST_ASSERT_EQUAL_STRING("", cmd.cmd);
}

static void test_parse_cmd_rejects_values_that_do_not_fit(void)
{
    char text[256];
    char long_id[MQTT_MSG_CMD_ID_MAX + 1];
    memset(long_id, 'a', sizeof(long_id) - 1);
    long_id[sizeof(long_id) - 1] = '\0';
    snprintf(text, sizeof(text), "{\"v\":1,\"id\":\"%s\",\"cmd\":\"reboot\"}", long_id);
    mqtt_msg_cmd_t cmd;
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_NO_ID, parse_cmd(text, &cmd));

    /* Justo el máximo sí entra. */
    long_id[MQTT_MSG_CMD_ID_MAX - 1] = '\0';
    snprintf(text, sizeof(text), "{\"v\":1,\"id\":\"%s\",\"cmd\":\"reboot\"}", long_id);
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_OK, parse_cmd(text, &cmd));
    TEST_ASSERT_EQUAL_size_t(MQTT_MSG_CMD_ID_MAX - 1, strlen(cmd.id));

    char long_cmd[MQTT_MSG_CMD_NAME_MAX + 1];
    memset(long_cmd, 'b', sizeof(long_cmd) - 1);
    long_cmd[sizeof(long_cmd) - 1] = '\0';
    snprintf(text, sizeof(text), "{\"v\":1,\"id\":\"c-5\",\"cmd\":\"%s\"}", long_cmd);
    TEST_ASSERT_EQUAL_INT(MQTT_MSG_CMD_NO_CMD, parse_cmd(text, &cmd));
}

/* --- Argumentos de ota ----------------------------------------------------- */

#define SHA "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static bool parse_ota(const char *json, mqtt_msg_ota_args_t *args)
{
    return mqtt_msg_parse_ota_args(json, strlen(json), args);
}

static void test_parse_ota_args(void)
{
    mqtt_msg_ota_args_t args;
    TEST_ASSERT_TRUE(parse_ota("{\"v\":1,\"id\":\"c1\",\"cmd\":\"ota\",\"args\":{\"version\":\"0.3.0\","
                               "\"url\":\"https://pi.local:8443/fw/" SHA ".bin\",\"sha256\":\"" SHA "\","
                               "\"size\":1048576}}",
                               &args));
    TEST_ASSERT_EQUAL_STRING("0.3.0", args.version);
    TEST_ASSERT_EQUAL_STRING("https://pi.local:8443/fw/" SHA ".bin", args.url);
    TEST_ASSERT_EQUAL_STRING(SHA, args.sha256);
    TEST_ASSERT_EQUAL_UINT32(1048576U, args.size);
}

static void test_parse_ota_args_size_limits(void)
{
    mqtt_msg_ota_args_t args;
    TEST_ASSERT_TRUE(parse_ota("{\"args\":{\"version\":\"1\",\"url\":\"u\",\"sha256\":\"s\",\"size\":4294967295}}",
                               &args));
    TEST_ASSERT_EQUAL_UINT32(4294967295U, args.size);
    TEST_ASSERT_FALSE(parse_ota("{\"args\":{\"version\":\"1\",\"url\":\"u\",\"sha256\":\"s\",\"size\":4294967296}}",
                                &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":{\"version\":\"1\",\"url\":\"u\",\"sha256\":\"s\",\"size\":0}}", &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":{\"version\":\"1\",\"url\":\"u\",\"sha256\":\"s\",\"size\":-5}}", &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":{\"version\":\"1\",\"url\":\"u\",\"sha256\":\"s\",\"size\":10.5}}", &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":{\"version\":\"1\",\"url\":\"u\",\"sha256\":\"s\",\"size\":\"10\"}}", &args));
    /* Si falla no deja nada a medias. */
    TEST_ASSERT_EQUAL_STRING("", args.version);
    TEST_ASSERT_EQUAL_UINT32(0U, args.size);
}

static void test_parse_ota_args_missing_or_too_long(void)
{
    mqtt_msg_ota_args_t args;
    TEST_ASSERT_FALSE(parse_ota("{\"v\":1,\"id\":\"c1\",\"cmd\":\"ota\"}", &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":[]}", &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":{\"url\":\"u\",\"sha256\":\"s\",\"size\":1}}", &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":{\"version\":\"\",\"url\":\"u\",\"sha256\":\"s\",\"size\":1}}", &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":{\"version\":1,\"url\":\"u\",\"sha256\":\"s\",\"size\":1}}", &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":{\"version\":\"1\",\"url\":\"u\",\"sha256\":\"s\"}}", &args));
    TEST_ASSERT_FALSE(parse_ota("{\"args\":", &args));
    TEST_ASSERT_FALSE(mqtt_msg_parse_ota_args(NULL, 0, &args));
    TEST_ASSERT_FALSE(mqtt_msg_parse_ota_args("{}", 2, NULL));

    /* La versión entra justo con 31 caracteres; con 32 ya no. */
    char json[512];
    snprintf(json, sizeof(json), "{\"args\":{\"version\":\"%031d\",\"url\":\"u\",\"sha256\":\"s\",\"size\":1}}", 0);
    TEST_ASSERT_TRUE(parse_ota(json, &args));
    snprintf(json, sizeof(json), "{\"args\":{\"version\":\"%032d\",\"url\":\"u\",\"sha256\":\"s\",\"size\":1}}", 0);
    TEST_ASSERT_FALSE(parse_ota(json, &args));
    /* Un sha256 de 65 caracteres no entra. */
    snprintf(json, sizeof(json), "{\"args\":{\"version\":\"1\",\"url\":\"u\",\"sha256\":\"%s0\",\"size\":1}}", SHA);
    TEST_ASSERT_FALSE(parse_ota(json, &args));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_topic);
    RUN_TEST(test_topic_rejects_bad_ids_and_overflow);
    RUN_TEST(test_status_online);
    RUN_TEST(test_status_offline);
    RUN_TEST(test_telemetry);
    RUN_TEST(test_telemetry_empty_and_without_clock);
    RUN_TEST(test_count_changed);
    RUN_TEST(test_zone_changed);
    RUN_TEST(test_line_crossed);
    RUN_TEST(test_diag);
    RUN_TEST(test_diag_unknown_values_are_null);
    RUN_TEST(test_log_escapes_text);
    RUN_TEST(test_cmd_ack);
    RUN_TEST(test_coredump_info);
    RUN_TEST(test_coredump_info_optional_fields_and_limits);
    RUN_TEST(test_coredump_chunk_base64);
    RUN_TEST(test_coredump_chunk_limits);
    RUN_TEST(test_parse_cmd);
    RUN_TEST(test_parse_cmd_without_nul_terminator);
    RUN_TEST(test_parse_cmd_errors);
    RUN_TEST(test_parse_cmd_rejects_values_that_do_not_fit);
    RUN_TEST(test_parse_ota_args);
    RUN_TEST(test_parse_ota_args_size_limits);
    RUN_TEST(test_parse_ota_args_missing_or_too_long);
    return UNITY_END();
}
