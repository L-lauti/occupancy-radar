/*
 * Protocolo serie del HLK-LD2450. Lógica pura: no incluye headers de ESP-IDF,
 * así que tests/host lo compila y lo prueba en la PC.
 */
#include "ld2450.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define HEADER_LEN 4
#define LEN_FIELD 2
#define CMD_TAIL_LEN 4
#define REPORT_TAIL_LEN 2
#define TARGET_LEN 8
#define ACK_MIN_PAYLOAD 4 /* palabra de comando + estado */

static const uint8_t REPORT_HEADER[HEADER_LEN] = {0xAA, 0xFF, 0x03, 0x00};
static const uint8_t REPORT_TAIL[REPORT_TAIL_LEN] = {0x55, 0xCC};
static const uint8_t CMD_HEADER[HEADER_LEN] = {0xFD, 0xFC, 0xFB, 0xFA};
static const uint8_t CMD_TAIL[CMD_TAIL_LEN] = {0x04, 0x03, 0x02, 0x01};

typedef enum {
    CANDIDATE_NONE,
    CANDIDATE_REPORT,
    CANDIDATE_CMD,
} candidate_t;

static uint16_t read_u16(const uint8_t *b)
{
    return (uint16_t)((uint16_t)b[0] | (uint16_t)((uint16_t)b[1] << 8));
}

static uint32_t read_u32(const uint8_t *b)
{
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static void write_u16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)(v & 0xFFu);
    b[1] = (uint8_t)(v >> 8);
}

int16_t ld2450_decode_value(uint16_t raw)
{
    const int16_t magnitude = (int16_t)(raw & 0x7FFFu);
    return (raw & 0x8000u) != 0 ? magnitude : (int16_t)-magnitude;
}

bool ld2450_decode_report(const uint8_t *frame, size_t len, ld2450_report_t *out)
{
    if (frame == NULL || out == NULL || len != LD2450_REPORT_LEN) {
        return false;
    }
    if (memcmp(frame, REPORT_HEADER, HEADER_LEN) != 0 ||
        memcmp(frame + LD2450_REPORT_LEN - REPORT_TAIL_LEN, REPORT_TAIL, REPORT_TAIL_LEN) != 0) {
        return false;
    }

    ld2450_report_t report;
    memset(&report, 0, sizeof(report));
    for (size_t i = 0; i < LD2450_MAX_TARGETS; ++i) {
        const uint8_t *t = frame + HEADER_LEN + i * TARGET_LEN;
        const ld2450_target_t target = {
            .x_mm = ld2450_decode_value(read_u16(t)),
            .y_mm = ld2450_decode_value(read_u16(t + 2)),
            .speed_cm_s = ld2450_decode_value(read_u16(t + 4)),
            .resolution_mm = read_u16(t + 6),
        };
        /* El radar manda la ranura en cero cuando no sigue a nadie. Un objetivo
         * real nunca está justo sobre el radar, así que x = y = 0 es vacío. */
        if (target.x_mm == 0 && target.y_mm == 0) {
            continue;
        }
        report.targets[i] = target;
        report.present_mask = (uint8_t)(report.present_mask | (1u << i));
        report.count++;
    }
    *out = report;
    return true;
}

bool ld2450_decode_ack(const uint8_t *frame, size_t len, ld2450_ack_t *out)
{
    if (frame == NULL || out == NULL || len < LD2450_CMD_OVERHEAD + 2 || len > LD2450_FRAME_MAX) {
        return false;
    }
    if (memcmp(frame, CMD_HEADER, HEADER_LEN) != 0 ||
        memcmp(frame + len - CMD_TAIL_LEN, CMD_TAIL, CMD_TAIL_LEN) != 0) {
        return false;
    }
    const uint16_t payload_len = read_u16(frame + HEADER_LEN);
    if (payload_len < ACK_MIN_PAYLOAD || (size_t)payload_len != len - HEADER_LEN - LEN_FIELD - CMD_TAIL_LEN) {
        return false;
    }
    const uint16_t word = read_u16(frame + HEADER_LEN + LEN_FIELD);
    if ((word & LD2450_ACK_BIT) == 0) {
        return false;
    }

    ld2450_ack_t ack;
    memset(&ack, 0, sizeof(ack));
    ack.command = (uint16_t)(word & (uint16_t)~LD2450_ACK_BIT);
    ack.status = read_u16(frame + HEADER_LEN + LEN_FIELD + 2);
    ack.data_len = (uint8_t)(payload_len - ACK_MIN_PAYLOAD);
    memcpy(ack.data, frame + HEADER_LEN + LEN_FIELD + ACK_MIN_PAYLOAD, ack.data_len);
    *out = ack;
    return true;
}

void ld2450_parser_init(ld2450_parser_t *parser)
{
    if (parser != NULL) {
        memset(parser, 0, sizeof(*parser));
    }
}

/* ¿Los primeros bytes del buffer pueden ser el comienzo de alguna trama? */
static candidate_t match_header(const uint8_t *buf, size_t len)
{
    const size_t n = len < HEADER_LEN ? len : HEADER_LEN;
    if (memcmp(buf, REPORT_HEADER, n) == 0) {
        return CANDIDATE_REPORT;
    }
    if (memcmp(buf, CMD_HEADER, n) == 0) {
        return CANDIDATE_CMD;
    }
    return CANDIDATE_NONE;
}

static void drop_front(ld2450_parser_t *p, size_t n)
{
    memmove(p->buf, p->buf + n, p->len - n);
    p->len -= n;
}

/*
 * Busca una trama completa al principio del buffer. Descarta bytes del frente
 * hasta que el buffer empiece con un encabezado posible; si la trama que
 * empieza ahí resulta inválida, descarta solo su primer byte y vuelve a buscar.
 * Devuelve false cuando hacen falta más bytes; en ese caso el buffer tiene
 * menos bytes que la trama candidata, así que hay lugar para uno más.
 */
static bool scan(ld2450_parser_t *p, ld2450_frame_t *out)
{
    while (p->len > 0) {
        const candidate_t candidate = match_header(p->buf, p->len);
        if (candidate == CANDIDATE_NONE) {
            p->stats.skipped_bytes++;
            drop_front(p, 1);
            continue;
        }

        size_t need = LD2450_REPORT_LEN;
        if (candidate == CANDIDATE_CMD) {
            if (p->len < HEADER_LEN + LEN_FIELD) {
                return false;
            }
            const uint16_t payload_len = read_u16(p->buf + HEADER_LEN);
            if (payload_len < ACK_MIN_PAYLOAD || payload_len > ACK_MIN_PAYLOAD + LD2450_ACK_MAX_DATA) {
                p->stats.bad_frames++;
                drop_front(p, 1);
                continue;
            }
            need = HEADER_LEN + LEN_FIELD + (size_t)payload_len + CMD_TAIL_LEN;
        }
        if (p->len < need) {
            return false;
        }

        bool ok;
        if (candidate == CANDIDATE_REPORT) {
            ok = ld2450_decode_report(p->buf, need, &out->report);
            out->type = LD2450_FRAME_REPORT;
        } else {
            ok = ld2450_decode_ack(p->buf, need, &out->ack);
            out->type = LD2450_FRAME_ACK;
        }
        if (ok) {
            if (candidate == CANDIDATE_REPORT) {
                p->stats.reports++;
            } else {
                p->stats.acks++;
            }
            drop_front(p, need);
            return true;
        }
        out->type = LD2450_FRAME_NONE;
        p->stats.bad_frames++;
        drop_front(p, 1);
    }
    return false;
}

size_t ld2450_parser_feed(ld2450_parser_t *parser, const uint8_t *data, size_t len, ld2450_frame_t *out)
{
    if (out == NULL) {
        return 0;
    }
    out->type = LD2450_FRAME_NONE;
    if (parser == NULL) {
        return 0;
    }
    if (data == NULL) {
        len = 0;
    }

    size_t used = 0;
    for (;;) {
        if (scan(parser, out)) {
            return used;
        }
        if (used == len) {
            return used;
        }
        parser->buf[parser->len++] = data[used++];
    }
}

size_t ld2450_build_command(uint16_t command, const uint8_t *value, size_t value_len, uint8_t *out,
                            size_t out_size)
{
    if (out == NULL || (value == NULL && value_len > 0) || value_len > LD2450_CMD_MAX_VALUE) {
        return 0;
    }
    const size_t total = LD2450_CMD_OVERHEAD + value_len;
    if (out_size < total) {
        return 0;
    }
    memcpy(out, CMD_HEADER, HEADER_LEN);
    write_u16(out + HEADER_LEN, (uint16_t)(2 + value_len));
    write_u16(out + HEADER_LEN + LEN_FIELD, command);
    if (value_len > 0) {
        memcpy(out + HEADER_LEN + LEN_FIELD + 2, value, value_len);
    }
    memcpy(out + total - CMD_TAIL_LEN, CMD_TAIL, CMD_TAIL_LEN);
    return total;
}

size_t ld2450_build_command_u16(uint16_t command, uint16_t value, uint8_t *out, size_t out_size)
{
    uint8_t v[2];
    write_u16(v, value);
    return ld2450_build_command(command, v, sizeof(v), out, out_size);
}

bool ld2450_ack_firmware_version(const ld2450_ack_t *ack, char *out, size_t out_size)
{
    /* Datos: tipo (2), versión mayor (2), versión menor (4). */
    if (ack == NULL || out == NULL || out_size < LD2450_FW_VERSION_BUF_SIZE ||
        ack->command != LD2450_CMD_READ_FIRMWARE || ack->status != 0 || ack->data_len < 8) {
        return false;
    }
    const uint16_t major = read_u16(ack->data + 2);
    const uint32_t minor = read_u32(ack->data + 4);
    const int n = snprintf(out, out_size, "%u.%02X.%08" PRIX32, (unsigned)(major >> 8),
                           (unsigned)(major & 0xFFu), minor);
    return n > 0 && (size_t)n < out_size;
}
