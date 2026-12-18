#pragma once

/*
 * Protocolo serie del HLK-LD2450, sin dependencias de ESP-IDF: parser de tramas
 * por streaming, decodificación de objetivos, armado de comandos y lectura de ACK.
 *
 * El formato está en docs/design.md, "Notas sobre el protocolo del LD2450".
 * Todos los campos de varios bytes van en little-endian.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Objetivos que informa el radar en cada trama (límite del hardware). */
#define LD2450_MAX_TARGETS 3

/** Largo fijo de una trama de reporte: encabezado 4 + 3 objetivos de 8 + cierre 2. */
#define LD2450_REPORT_LEN 30

/** Bytes que agrega una trama de comando al valor: encabezado 4, largo 2, palabra de comando 2, cierre 4. */
#define LD2450_CMD_OVERHEAD 12

/** Valor más largo que acepta un comando (el filtro de zonas: tipo 2 + 3 zonas de 8). */
#define LD2450_CMD_MAX_VALUE 26

/** Tamaño de buffer suficiente para cualquier trama de comando. */
#define LD2450_CMD_MAX_LEN (LD2450_CMD_OVERHEAD + LD2450_CMD_MAX_VALUE)

/** Datos que puede traer un ACK después de la palabra de comando y el estado. */
#define LD2450_ACK_MAX_DATA 32

/** Trama más larga que acepta el parser: un ACK con LD2450_ACK_MAX_DATA bytes de datos. */
#define LD2450_FRAME_MAX (LD2450_CMD_OVERHEAD + 2 + LD2450_ACK_MAX_DATA)

/* Palabras de comando. */
#define LD2450_CMD_ENABLE_CONFIG 0x00FFu  /* valor 0x0001 */
#define LD2450_CMD_END_CONFIG 0x00FEu
#define LD2450_CMD_SINGLE_TARGET 0x0080u
#define LD2450_CMD_MULTI_TARGET 0x0090u
#define LD2450_CMD_QUERY_TRACKING 0x0091u
#define LD2450_CMD_READ_FIRMWARE 0x00A0u
#define LD2450_CMD_SET_BAUD 0x00A1u       /* valor: índice LD2450_BAUD_* */
#define LD2450_CMD_FACTORY_RESET 0x00A2u
#define LD2450_CMD_RESTART 0x00A3u
#define LD2450_CMD_BLUETOOTH 0x00A4u      /* valor 0x0001 encendido, 0x0000 apagado */
#define LD2450_CMD_GET_MAC 0x00A5u        /* valor 0x0001 */
#define LD2450_CMD_QUERY_ZONES 0x00C1u
#define LD2450_CMD_SET_ZONES 0x00C2u

/** El radar responde con la palabra de comando y este bit en 1. */
#define LD2450_ACK_BIT 0x0100u

/* Índices de velocidad para LD2450_CMD_SET_BAUD. */
#define LD2450_BAUD_9600 1u
#define LD2450_BAUD_19200 2u
#define LD2450_BAUD_38400 3u
#define LD2450_BAUD_57600 4u
#define LD2450_BAUD_115200 5u
#define LD2450_BAUD_230400 6u
#define LD2450_BAUD_256000 7u
#define LD2450_BAUD_460800 8u

/** Tamaño de buffer para ld2450_ack_firmware_version(), con el NUL final. */
#define LD2450_FW_VERSION_BUF_SIZE 16

/** Un objetivo de una trama de reporte, ya con el signo decodificado. */
typedef struct {
    int16_t x_mm;           /**< Posición lateral respecto del eje del radar. */
    int16_t y_mm;           /**< Distancia hacia adelante. */
    int16_t speed_cm_s;     /**< Velocidad radial con signo. Falta confirmar con el radar qué signo es acercarse. */
    uint16_t resolution_mm; /**< Resolución de distancia que informa el radar. */
} ld2450_target_t;

/** Contenido de una trama de reporte. */
typedef struct {
    ld2450_target_t targets[LD2450_MAX_TARGETS]; /**< Las ranuras vacías quedan en cero. */
    uint8_t present_mask;                        /**< Bit i en 1: la ranura i tiene un objetivo. */
    uint8_t count;                               /**< Objetivos presentes, de 0 a LD2450_MAX_TARGETS. */
} ld2450_report_t;

/** Respuesta del radar a un comando. */
typedef struct {
    uint16_t command;                  /**< Comando al que responde, sin LD2450_ACK_BIT. */
    uint16_t status;                   /**< 0: el radar aceptó el comando. */
    uint8_t data_len;                  /**< Bytes válidos en @ref data. */
    uint8_t data[LD2450_ACK_MAX_DATA]; /**< Lo que sigue al estado, tal como llegó. */
} ld2450_ack_t;

typedef enum {
    LD2450_FRAME_NONE = 0, /**< Hacen falta más bytes. */
    LD2450_FRAME_REPORT,
    LD2450_FRAME_ACK,
} ld2450_frame_type_t;

/** Una trama completa y válida. */
typedef struct {
    ld2450_frame_type_t type;
    union {
        ld2450_report_t report; /**< Válido si type es LD2450_FRAME_REPORT. */
        ld2450_ack_t ack;       /**< Válido si type es LD2450_FRAME_ACK. */
    };
} ld2450_frame_t;

/** Contadores del parser, para el diagnóstico. */
typedef struct {
    uint32_t reports;       /**< Tramas de reporte válidas. */
    uint32_t acks;          /**< ACK válidos. */
    uint32_t bad_frames;    /**< Encabezados válidos con un largo o un cierre inválidos. */
    uint32_t skipped_bytes; /**< Bytes descartados mientras buscaba un encabezado. */
} ld2450_stats_t;

/**
 * Estado del parser. Se inicializa con ld2450_parser_init(); los campos son
 * privados salvo @ref stats.
 */
typedef struct {
    uint8_t buf[LD2450_FRAME_MAX];
    size_t len;
    ld2450_stats_t stats;
} ld2450_parser_t;

/** Deja el parser vacío y los contadores en cero. */
void ld2450_parser_init(ld2450_parser_t *parser);

/**
 * Procesa bytes recibidos del radar hasta encontrar una trama completa o
 * quedarse sin entrada. Los bytes pueden llegar cortados en cualquier lugar.
 *
 * Ante una trama inválida descarta un solo byte y sigue buscando desde el
 * siguiente, así que una trama buena que empieza dentro de una rota no se pierde.
 *
 * Uso: llamar en un bucle con el resto de la entrada hasta que devuelva
 * LD2450_FRAME_NONE en @p out->type. En ese momento ya consumió toda la entrada.
 *
 * @code
 * size_t off = 0;
 * ld2450_frame_t frame;
 * do {
 *     off += ld2450_parser_feed(&parser, buf + off, n - off, &frame);
 *     if (frame.type == LD2450_FRAME_REPORT) { ... }
 * } while (frame.type != LD2450_FRAME_NONE);
 * @endcode
 *
 * @return Bytes de @p data consumidos.
 */
size_t ld2450_parser_feed(ld2450_parser_t *parser, const uint8_t *data, size_t len, ld2450_frame_t *out);

/**
 * Decodifica un valor con la particularidad del signo del LD2450: con el MSB
 * en 1 el valor es positivo y con el MSB en 0 es negativo; la magnitud son
 * los 15 bits de abajo.
 */
int16_t ld2450_decode_value(uint16_t raw);

/**
 * Decodifica una trama de reporte completa. Una ranura con x e y en cero
 * se toma como vacía.
 *
 * @return false si @p len no es LD2450_REPORT_LEN o el encabezado o el cierre
 *         no corresponden; en ese caso @p out no se modifica.
 */
bool ld2450_decode_report(const uint8_t *frame, size_t len, ld2450_report_t *out);

/**
 * Decodifica un ACK completo: encabezado, largo, palabra de comando con
 * LD2450_ACK_BIT, estado, datos y cierre.
 *
 * @return false si la trama no es un ACK válido; en ese caso @p out no se modifica.
 */
bool ld2450_decode_ack(const uint8_t *frame, size_t len, ld2450_ack_t *out);

/**
 * Arma una trama de comando.
 *
 * @param value     Valor del comando; puede ser NULL si @p value_len es 0.
 * @param value_len Hasta LD2450_CMD_MAX_VALUE bytes.
 * @return Largo de la trama, o 0 si algún argumento es inválido o @p out_size no alcanza.
 */
size_t ld2450_build_command(uint16_t command, const uint8_t *value, size_t value_len, uint8_t *out,
                            size_t out_size);

/** Igual que ld2450_build_command(), con un valor de 16 bits. */
size_t ld2450_build_command_u16(uint16_t command, uint16_t value, uint8_t *out, size_t out_size);

/**
 * Arma la versión de firmware a partir del ACK de LD2450_CMD_READ_FIRMWARE,
 * con el mismo formato que usa ESPHome, por ejemplo "2.04.23022511": byte alto
 * de la versión mayor en decimal, byte bajo en hexadecimal y la menor en hexadecimal.
 *
 * @return false si el ACK no es de ese comando, no fue aceptado, le faltan
 *         datos o @p out_size es menor que LD2450_FW_VERSION_BUF_SIZE.
 */
bool ld2450_ack_firmware_version(const ld2450_ack_t *ack, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
