#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ld2450.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

/* --- Ayudantes ------------------------------------------------------------- */

typedef struct {
    int16_t x, y, speed;
    uint16_t res;
} tgt_t;

/* Codifica un valor con la particularidad del signo (inversa de ld2450_decode_value). */
static uint16_t encode(int16_t v)
{
    return v >= 0 ? (uint16_t)(0x8000u | (uint16_t)v) : (uint16_t)(-v);
}

static void put_u16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)(v >> 8);
}

/* Arma una trama de reporte. Las ranuras con present[i] == 0 van en cero, como las manda el radar. */
static void make_report(uint8_t out[LD2450_REPORT_LEN], const tgt_t t[3], const int present[3])
{
    static const uint8_t header[] = {0xAA, 0xFF, 0x03, 0x00};
    memset(out, 0, LD2450_REPORT_LEN);
    memcpy(out, header, sizeof(header));
    for (int i = 0; i < 3; ++i) {
        if (!present[i]) {
            continue;
        }
        uint8_t *p = out + 4 + 8 * i;
        put_u16(p, encode(t[i].x));
        put_u16(p + 2, encode(t[i].y));
        put_u16(p + 4, encode(t[i].speed));
        put_u16(p + 6, t[i].res);
    }
    out[28] = 0x55;
    out[29] = 0xCC;
}

static void make_one_target(uint8_t out[LD2450_REPORT_LEN], int16_t x, int16_t y)
{
    const tgt_t t[3] = {{x, y, -20, 360}, {0, 0, 0, 0}, {0, 0, 0, 0}};
    const int present[3] = {1, 0, 0};
    make_report(out, t, present);
}

/* ACK de habilitar configuración, tomado del crate ld2450-proto: versión de protocolo 1, buffer 0x40. */
static const uint8_t ACK_ENABLE_CONFIG[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x08, 0x00, 0xFF, 0x01, 0x00,
                                            0x00, 0x01, 0x00, 0x40, 0x00, 0x04, 0x03, 0x02, 0x01};

typedef struct {
    int reports;
    int acks;
    int targets; /* suma de objetivos de todos los reportes */
    ld2450_report_t last_report;
    ld2450_ack_t last_ack;
} collected_t;

/* Pasa todo el stream por el parser, en trozos de @p chunk bytes (0: todo junto). */
static collected_t feed_all(ld2450_parser_t *p, const uint8_t *data, size_t len, size_t chunk)
{
    collected_t c;
    memset(&c, 0, sizeof(c));
    size_t pos = 0;
    do {
        const size_t n = (chunk == 0 || len - pos < chunk) ? len - pos : chunk;
        const uint8_t *piece = data + pos;
        size_t off = 0;
        ld2450_frame_t frame;
        do {
            off += ld2450_parser_feed(p, piece + off, n - off, &frame);
            if (frame.type == LD2450_FRAME_REPORT) {
                c.reports++;
                c.targets += frame.report.count;
                c.last_report = frame.report;
            } else if (frame.type == LD2450_FRAME_ACK) {
                c.acks++;
                c.last_ack = frame.ack;
            }
        } while (frame.type != LD2450_FRAME_NONE);
        TEST_ASSERT_EQUAL_size_t(n, off);
        pos += n;
    } while (pos < len);
    return c;
}

/* --- Decodificación del signo ---------------------------------------------- */

static void test_decode_value_sign_quirk(void)
{
    TEST_ASSERT_EQUAL_INT16(0, ld2450_decode_value(0x0000));
    TEST_ASSERT_EQUAL_INT16(0, ld2450_decode_value(0x8000));
    TEST_ASSERT_EQUAL_INT16(1, ld2450_decode_value(0x8001));
    TEST_ASSERT_EQUAL_INT16(-1, ld2450_decode_value(0x0001));
    TEST_ASSERT_EQUAL_INT16(32767, ld2450_decode_value(0xFFFF));
    TEST_ASSERT_EQUAL_INT16(-32767, ld2450_decode_value(0x7FFF));
}

/* Ejemplo de objetivo que documenta ESPHome: 0E 03 B1 86 10 00 40 01. */
static void test_decodes_reference_target(void)
{
    uint8_t frame[LD2450_REPORT_LEN] = {0xAA, 0xFF, 0x03, 0x00, 0x0E, 0x03, 0xB1, 0x86, 0x10, 0x00, 0x40, 0x01};
    frame[28] = 0x55;
    frame[29] = 0xCC;
    ld2450_report_t r;
    TEST_ASSERT_TRUE(ld2450_decode_report(frame, sizeof(frame), &r));
    TEST_ASSERT_EQUAL_UINT8(1, r.count);
    TEST_ASSERT_EQUAL_HEX8(0x01, r.present_mask);
    TEST_ASSERT_EQUAL_INT16(-782, r.targets[0].x_mm);
    TEST_ASSERT_EQUAL_INT16(1713, r.targets[0].y_mm);
    TEST_ASSERT_EQUAL_INT16(-16, r.targets[0].speed_cm_s);
    TEST_ASSERT_EQUAL_UINT16(320, r.targets[0].resolution_mm);
}

static void test_decodes_three_targets_and_empty_slots(void)
{
    const tgt_t t[3] = {{-1200, 800, 0, 360}, {0, 0, 0, 0}, {450, 3100, 35, 360}};
    const int present[3] = {1, 0, 1};
    uint8_t frame[LD2450_REPORT_LEN];
    make_report(frame, t, present);

    ld2450_report_t r;
    TEST_ASSERT_TRUE(ld2450_decode_report(frame, sizeof(frame), &r));
    TEST_ASSERT_EQUAL_UINT8(2, r.count);
    TEST_ASSERT_EQUAL_HEX8(0x05, r.present_mask);
    TEST_ASSERT_EQUAL_INT16(-1200, r.targets[0].x_mm);
    TEST_ASSERT_EQUAL_INT16(0, r.targets[1].y_mm);
    TEST_ASSERT_EQUAL_INT16(450, r.targets[2].x_mm);
    TEST_ASSERT_EQUAL_INT16(3100, r.targets[2].y_mm);
    TEST_ASSERT_EQUAL_INT16(35, r.targets[2].speed_cm_s);
}

static void test_all_zero_report_has_no_targets(void)
{
    const tgt_t t[3] = {{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}};
    const int present[3] = {0, 0, 0};
    uint8_t frame[LD2450_REPORT_LEN];
    make_report(frame, t, present);
    ld2450_report_t r;
    TEST_ASSERT_TRUE(ld2450_decode_report(frame, sizeof(frame), &r));
    TEST_ASSERT_EQUAL_UINT8(0, r.count);
    TEST_ASSERT_EQUAL_HEX8(0x00, r.present_mask);
}

static void test_decode_report_rejects_bad_tail_and_length(void)
{
    uint8_t frame[LD2450_REPORT_LEN];
    make_one_target(frame, 100, 1000);
    ld2450_report_t r;
    memset(&r, 0x5A, sizeof(r));
    TEST_ASSERT_FALSE(ld2450_decode_report(frame, sizeof(frame) - 1, &r));
    frame[29] = 0xCD;
    TEST_ASSERT_FALSE(ld2450_decode_report(frame, sizeof(frame), &r));
    TEST_ASSERT_EQUAL_HEX8(0x5A, r.count); /* sin tocar */
    TEST_ASSERT_FALSE(ld2450_decode_report(NULL, sizeof(frame), &r));
}

/* --- Parser por streaming --------------------------------------------------- */

static void test_parses_a_frame_fed_byte_by_byte(void)
{
    uint8_t frame[LD2450_REPORT_LEN];
    make_one_target(frame, -300, 1500);
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, frame, sizeof(frame), 1);
    TEST_ASSERT_EQUAL_INT(1, c.reports);
    TEST_ASSERT_EQUAL_INT16(-300, c.last_report.targets[0].x_mm);
    TEST_ASSERT_EQUAL_UINT32(1, p.stats.reports);
    TEST_ASSERT_EQUAL_UINT32(0, p.stats.bad_frames);
    TEST_ASSERT_EQUAL_UINT32(0, p.stats.skipped_bytes);
}

static void test_parses_back_to_back_frames_in_one_chunk(void)
{
    uint8_t stream[3 * LD2450_REPORT_LEN];
    make_one_target(stream, 100, 1000);
    make_one_target(stream + LD2450_REPORT_LEN, 200, 2000);
    make_one_target(stream + 2 * LD2450_REPORT_LEN, 300, 3000);
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, stream, sizeof(stream), 0);
    TEST_ASSERT_EQUAL_INT(3, c.reports);
    TEST_ASSERT_EQUAL_INT16(3000, c.last_report.targets[0].y_mm);
}

static void test_skips_garbage_before_a_frame(void)
{
    uint8_t stream[7 + LD2450_REPORT_LEN] = {0x00, 0x13, 0xAA, 0x37, 0xFD, 0xFC, 0x55};
    make_one_target(stream + 7, 100, 1000);
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, stream, sizeof(stream), 0);
    TEST_ASSERT_EQUAL_INT(1, c.reports);
    TEST_ASSERT_EQUAL_UINT32(7, p.stats.skipped_bytes);
}

static void test_bad_tail_is_dropped_and_next_frame_is_kept(void)
{
    uint8_t stream[2 * LD2450_REPORT_LEN];
    make_one_target(stream, 100, 1000);
    stream[29] = 0x00; /* cierre roto */
    make_one_target(stream + LD2450_REPORT_LEN, 200, 2000);
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, stream, sizeof(stream), 0);
    TEST_ASSERT_EQUAL_INT(1, c.reports);
    TEST_ASSERT_EQUAL_INT16(2000, c.last_report.targets[0].y_mm);
    TEST_ASSERT_EQUAL_UINT32(1, p.stats.bad_frames);
}

/* Una trama cortada a la mitad seguida de una completa: la completa empieza
 * dentro de los 30 bytes de la candidata rota y tiene que recuperarse. */
static void test_truncated_frame_does_not_hide_the_next_one(void)
{
    uint8_t full[LD2450_REPORT_LEN];
    make_one_target(full, 100, 1000);
    uint8_t stream[14 + 2 * LD2450_REPORT_LEN];
    memcpy(stream, full, 14);
    make_one_target(stream + 14, 200, 2000);
    make_one_target(stream + 14 + LD2450_REPORT_LEN, 300, 3000);
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, stream, sizeof(stream), 0);
    TEST_ASSERT_EQUAL_INT(2, c.reports);
    TEST_ASSERT_EQUAL_INT16(3000, c.last_report.targets[0].y_mm);
    TEST_ASSERT_EQUAL_UINT32(1, p.stats.bad_frames);
}

/* Arranca a mitad de una trama cuyos datos contienen un encabezado falso
 * (x = 0xFFAA, y = 0x0003 dejan los bytes AA FF 03 00 en el medio). */
static void test_resyncs_after_a_false_header_inside_the_data(void)
{
    uint8_t tricky[LD2450_REPORT_LEN];
    make_one_target(tricky, 100, 1000);
    const uint8_t fake[] = {0xAA, 0xFF, 0x03, 0x00};
    memcpy(tricky + 5, fake, sizeof(fake));

    uint8_t stream[LD2450_REPORT_LEN - 3 + 3 * LD2450_REPORT_LEN];
    memcpy(stream, tricky + 3, LD2450_REPORT_LEN - 3);
    for (int i = 0; i < 3; ++i) {
        make_one_target(stream + LD2450_REPORT_LEN - 3 + i * LD2450_REPORT_LEN, (int16_t)(100 * i), 1000);
    }
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, stream, sizeof(stream), 0);
    TEST_ASSERT_EQUAL_INT(3, c.reports);
    TEST_ASSERT_EQUAL_INT16(200, c.last_report.targets[0].x_mm);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT32(1, p.stats.bad_frames);
}

/* El mismo stream cortado en trozos de cualquier tamaño da las mismas tramas. */
static void test_chunk_size_does_not_change_the_result(void)
{
    uint8_t stream[5 + 4 * LD2450_REPORT_LEN + sizeof(ACK_ENABLE_CONFIG)];
    size_t n = 0;
    const uint8_t junk[] = {0x01, 0xAA, 0xFF, 0x7E, 0xFD};
    memcpy(stream, junk, sizeof(junk));
    n += sizeof(junk);
    for (int i = 0; i < 2; ++i, n += LD2450_REPORT_LEN) {
        make_one_target(stream + n, (int16_t)(10 * i), 900);
    }
    memcpy(stream + n, ACK_ENABLE_CONFIG, sizeof(ACK_ENABLE_CONFIG));
    n += sizeof(ACK_ENABLE_CONFIG);
    for (int i = 0; i < 2; ++i, n += LD2450_REPORT_LEN) {
        make_one_target(stream + n, (int16_t)(-10 * i), 900);
    }
    TEST_ASSERT_EQUAL_size_t(sizeof(stream), n);

    for (size_t chunk = 0; chunk <= 47; ++chunk) {
        ld2450_parser_t p;
        ld2450_parser_init(&p);
        const collected_t c = feed_all(&p, stream, n, chunk);
        TEST_ASSERT_EQUAL_INT_MESSAGE(4, c.reports, "reportes");
        TEST_ASSERT_EQUAL_INT_MESSAGE(1, c.acks, "ACK");
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(0, p.stats.bad_frames, "tramas malas");
    }
}

/* Generador determinístico (LCG) para que la prueba sea repetible. */
static uint32_t lcg_next(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state >> 8;
}

/* Basura aleatoria entre 50 tramas válidas, en trozos de tamaño aleatorio:
 * aparecen las 50 y el parser nunca se traba ni lee fuera del buffer. */
static void test_random_garbage_between_frames_loses_nothing(void)
{
    enum { FRAMES = 50, MAX_GAP = 40 };
    static uint8_t stream[FRAMES * (LD2450_REPORT_LEN + MAX_GAP)];
    uint32_t seed = 12345u;
    size_t n = 0;
    for (int i = 0; i < FRAMES; ++i) {
        const size_t gap = lcg_next(&seed) % MAX_GAP;
        for (size_t g = 0; g < gap; ++g) {
            stream[n++] = (uint8_t)lcg_next(&seed);
        }
        make_one_target(stream + n, (int16_t)(i * 7), 1500);
        n += LD2450_REPORT_LEN;
    }

    ld2450_parser_t p;
    ld2450_parser_init(&p);
    int reports = 0;
    size_t pos = 0;
    while (pos < n) {
        size_t chunk = 1 + lcg_next(&seed) % 64;
        if (chunk > n - pos) {
            chunk = n - pos;
        }
        size_t off = 0;
        ld2450_frame_t frame;
        do {
            off += ld2450_parser_feed(&p, stream + pos + off, chunk - off, &frame);
            reports += frame.type == LD2450_FRAME_REPORT;
        } while (frame.type != LD2450_FRAME_NONE);
        TEST_ASSERT_EQUAL_size_t(chunk, off);
        pos += chunk;
    }
    TEST_ASSERT_GREATER_OR_EQUAL_INT(FRAMES, reports);
    TEST_ASSERT_EQUAL_UINT32((uint32_t)reports, p.stats.reports);
}

/* Captura del simulador con 5 % de tramas dañadas (tests/fixtures/ld2450/README.md). Los valores
 * esperados son los que da el parser de Python: python -m tools.capture --summary <archivo>. */
static void test_sim_capture_matches_the_python_parser(void)
{
    FILE *fp = fopen(LD2450_FIXTURES_DIR "/sim-ghost-corrupt.bin", "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(fp, "no se encontró la captura de prueba");
    static uint8_t data[32 * 1024];
    const size_t n = fread(data, 1, sizeof(data), fp);
    fclose(fp);
    TEST_ASSERT_EQUAL_size_t(18008, n);

    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, data, n, 64); /* como lecturas de la UART de 64 bytes */
    TEST_ASSERT_EQUAL_UINT32(595, p.stats.reports);
    TEST_ASSERT_EQUAL_UINT32(4, p.stats.bad_frames);
    TEST_ASSERT_EQUAL_UINT32(154, p.stats.skipped_bytes);
    TEST_ASSERT_EQUAL_INT(1004, c.targets);

    const ld2450_report_t *last = &c.last_report;
    TEST_ASSERT_EQUAL_UINT8(3, last->count);
    TEST_ASSERT_EQUAL_INT16(562, last->targets[0].x_mm);
    TEST_ASSERT_EQUAL_INT16(3203, last->targets[0].y_mm);
    TEST_ASSERT_EQUAL_INT16(113, last->targets[0].speed_cm_s);
    TEST_ASSERT_EQUAL_INT16(4144, last->targets[1].x_mm);
    TEST_ASSERT_EQUAL_INT16(1491, last->targets[2].x_mm);
    TEST_ASSERT_EQUAL_INT16(0, last->targets[2].speed_cm_s);
}

static void test_feed_handles_null_arguments(void)
{
    ld2450_frame_t frame;
    const uint8_t byte = 0xAA;
    TEST_ASSERT_EQUAL_size_t(0, ld2450_parser_feed(NULL, &byte, 1, &frame));
    TEST_ASSERT_EQUAL_INT(LD2450_FRAME_NONE, frame.type);
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    TEST_ASSERT_EQUAL_size_t(0, ld2450_parser_feed(&p, NULL, 5, &frame));
    TEST_ASSERT_EQUAL_size_t(0, ld2450_parser_feed(&p, &byte, 1, NULL));
}

/* --- ACK --------------------------------------------------------------------- */

static void test_parses_enable_config_ack(void)
{
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, ACK_ENABLE_CONFIG, sizeof(ACK_ENABLE_CONFIG), 0);
    TEST_ASSERT_EQUAL_INT(1, c.acks);
    TEST_ASSERT_EQUAL_HEX16(LD2450_CMD_ENABLE_CONFIG, c.last_ack.command);
    TEST_ASSERT_EQUAL_UINT16(0, c.last_ack.status);
    TEST_ASSERT_EQUAL_UINT8(4, c.last_ack.data_len);
    const uint8_t expected[] = {0x01, 0x00, 0x40, 0x00};
    TEST_ASSERT_EQUAL_HEX8_ARRAY(expected, c.last_ack.data, sizeof(expected));
}

static void test_ack_between_reports(void)
{
    uint8_t stream[2 * LD2450_REPORT_LEN + sizeof(ACK_ENABLE_CONFIG)];
    make_one_target(stream, 100, 1000);
    memcpy(stream + LD2450_REPORT_LEN, ACK_ENABLE_CONFIG, sizeof(ACK_ENABLE_CONFIG));
    make_one_target(stream + LD2450_REPORT_LEN + sizeof(ACK_ENABLE_CONFIG), 200, 2000);
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, stream, sizeof(stream), 0);
    TEST_ASSERT_EQUAL_INT(2, c.reports);
    TEST_ASSERT_EQUAL_INT(1, c.acks);
}

static void test_rejects_ack_without_ack_bit_and_absurd_length(void)
{
    uint8_t no_bit[sizeof(ACK_ENABLE_CONFIG)];
    memcpy(no_bit, ACK_ENABLE_CONFIG, sizeof(no_bit));
    no_bit[7] = 0x00; /* palabra 0x00FF: un comando, no una respuesta */
    ld2450_ack_t ack;
    TEST_ASSERT_FALSE(ld2450_decode_ack(no_bit, sizeof(no_bit), &ack));

    uint8_t stream[6 + LD2450_REPORT_LEN] = {0xFD, 0xFC, 0xFB, 0xFA, 0xFF, 0xFF};
    make_one_target(stream + 6, 100, 1000);
    ld2450_parser_t p;
    ld2450_parser_init(&p);
    const collected_t c = feed_all(&p, stream, sizeof(stream), 0);
    TEST_ASSERT_EQUAL_INT(1, c.reports);
    TEST_ASSERT_EQUAL_INT(0, c.acks);
    TEST_ASSERT_EQUAL_UINT32(1, p.stats.bad_frames);
}

static void test_firmware_version_from_ack(void)
{
    ld2450_ack_t ack;
    memset(&ack, 0, sizeof(ack));
    ack.command = LD2450_CMD_READ_FIRMWARE;
    const uint8_t data[] = {0x00, 0x00, 0x02, 0x01, 0x11, 0x14, 0x04, 0x22};
    memcpy(ack.data, data, sizeof(data));
    ack.data_len = sizeof(data);

    char out[LD2450_FW_VERSION_BUF_SIZE];
    TEST_ASSERT_TRUE(ld2450_ack_firmware_version(&ack, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("1.02.22041411", out);

    ack.status = 1;
    TEST_ASSERT_FALSE(ld2450_ack_firmware_version(&ack, out, sizeof(out)));
    ack.status = 0;
    ack.data_len = 7;
    TEST_ASSERT_FALSE(ld2450_ack_firmware_version(&ack, out, sizeof(out)));
    ack.data_len = 8;
    TEST_ASSERT_FALSE(ld2450_ack_firmware_version(&ack, out, sizeof(out) - 1));
}

/* --- Comandos ---------------------------------------------------------------- */

static void test_builds_reference_commands(void)
{
    uint8_t out[LD2450_CMD_MAX_LEN];

    const uint8_t enable[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x04, 0x00, 0xFF, 0x00, 0x01, 0x00, 0x04, 0x03, 0x02, 0x01};
    TEST_ASSERT_EQUAL_size_t(sizeof(enable), ld2450_build_command_u16(LD2450_CMD_ENABLE_CONFIG, 0x0001, out, sizeof(out)));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(enable, out, sizeof(enable));

    const uint8_t end[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x02, 0x00, 0xFE, 0x00, 0x04, 0x03, 0x02, 0x01};
    TEST_ASSERT_EQUAL_size_t(sizeof(end), ld2450_build_command(LD2450_CMD_END_CONFIG, NULL, 0, out, sizeof(out)));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(end, out, sizeof(end));

    const uint8_t bt_off[] = {0xFD, 0xFC, 0xFB, 0xFA, 0x04, 0x00, 0xA4, 0x00, 0x00, 0x00, 0x04, 0x03, 0x02, 0x01};
    TEST_ASSERT_EQUAL_size_t(sizeof(bt_off), ld2450_build_command_u16(LD2450_CMD_BLUETOOTH, 0x0000, out, sizeof(out)));
    TEST_ASSERT_EQUAL_HEX8_ARRAY(bt_off, out, sizeof(bt_off));
}

static void test_build_command_rejects_bad_arguments(void)
{
    uint8_t out[LD2450_CMD_MAX_LEN + 1];
    uint8_t value[LD2450_CMD_MAX_VALUE + 1] = {0};
    TEST_ASSERT_EQUAL_size_t(0, ld2450_build_command(LD2450_CMD_SET_ZONES, value, sizeof(value), out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(LD2450_CMD_MAX_LEN,
                             ld2450_build_command(LD2450_CMD_SET_ZONES, value, LD2450_CMD_MAX_VALUE, out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(0, ld2450_build_command(LD2450_CMD_END_CONFIG, NULL, 2, out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(0, ld2450_build_command(LD2450_CMD_END_CONFIG, NULL, 0, out, LD2450_CMD_OVERHEAD - 1));
    TEST_ASSERT_EQUAL_size_t(0, ld2450_build_command(LD2450_CMD_END_CONFIG, NULL, 0, NULL, 0));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_decode_value_sign_quirk);
    RUN_TEST(test_decodes_reference_target);
    RUN_TEST(test_decodes_three_targets_and_empty_slots);
    RUN_TEST(test_all_zero_report_has_no_targets);
    RUN_TEST(test_decode_report_rejects_bad_tail_and_length);
    RUN_TEST(test_parses_a_frame_fed_byte_by_byte);
    RUN_TEST(test_parses_back_to_back_frames_in_one_chunk);
    RUN_TEST(test_skips_garbage_before_a_frame);
    RUN_TEST(test_bad_tail_is_dropped_and_next_frame_is_kept);
    RUN_TEST(test_truncated_frame_does_not_hide_the_next_one);
    RUN_TEST(test_resyncs_after_a_false_header_inside_the_data);
    RUN_TEST(test_chunk_size_does_not_change_the_result);
    RUN_TEST(test_random_garbage_between_frames_loses_nothing);
    RUN_TEST(test_sim_capture_matches_the_python_parser);
    RUN_TEST(test_feed_handles_null_arguments);
    RUN_TEST(test_parses_enable_config_ack);
    RUN_TEST(test_ack_between_reports);
    RUN_TEST(test_rejects_ack_without_ack_bit_and_absurd_length);
    RUN_TEST(test_firmware_version_from_ack);
    RUN_TEST(test_builds_reference_commands);
    RUN_TEST(test_build_command_rejects_bad_arguments);
    return UNITY_END();
}
