#pragma once

/*
 * Cola de eventos persistente. Cada evento se guarda en la flash antes de
 * publicarse y sale de la cola recién cuando el broker lo confirma (PUBACK).
 * Si el broker no está, los eventos se acumulan y después salen en orden. Si
 * la cola se llena, se descarta el archivo más viejo y los eventos perdidos se
 * cuentan.
 *
 * Los eventos van en archivos de una carpeta (en el nodo, la partición
 * LittleFS "eventq"), usados en anillo: q00, q01, ... Cada archivo es una
 * secuencia de registros con su seq y un CRC. En "ack" queda el último seq
 * confirmado o descartado. Usa solo stdio de C, así que tests/host la prueba
 * en la PC sobre una carpeta temporal.
 *
 * El diseño y sus límites están en docs/decisions/0005-cola-de-eventos.md.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Largo máximo del texto de un evento, sin el NUL final. */
#define EVENT_QUEUE_PAYLOAD_MAX 512

/** Tamaño máximo de un archivo de la cola: un bloque de LittleFS. */
#define EVENT_QUEUE_FILE_BYTES_MAX 4096

/** Archivos que puede tener la cola. */
#define EVENT_QUEUE_FILES_MAX 64

/** Largo máximo de la carpeta, con el NUL final. */
#define EVENT_QUEUE_DIR_MAX 96

/** Lo que ocupa un registro además del texto: largo, seq, CRC y el NUL final. */
#define EVENT_QUEUE_RECORD_OVERHEAD 11

typedef struct {
    const char *dir;     /**< Carpeta de la cola, sin la barra final. Tiene que existir. */
    uint16_t files;      /**< Archivos en anillo, de 2 a EVENT_QUEUE_FILES_MAX. */
    uint16_t file_bytes; /**< Tope de cada archivo, hasta EVENT_QUEUE_FILE_BYTES_MAX. */
} event_queue_config_t;

/** Un evento de la cola. */
typedef struct {
    uint32_t seq;
    const char *payload; /**< Termina en NUL. Vale hasta la próxima llamada que cambie la cola. */
    uint16_t len;        /**< Largo de payload, sin el NUL. */
} event_queue_record_t;

typedef struct {
    uint32_t len;          /**< Eventos sin confirmar. */
    uint32_t files;        /**< Archivos en uso. */
    uint32_t dropped;      /**< Descartados desde que se abrió: cola llena o error de escritura. */
    uint32_t recovered;    /**< Eventos sin confirmar que había en la flash al abrir. */
    uint32_t write_errors; /**< Escrituras o archivos nuevos que fallaron. */
} event_queue_stats_t;

/* Lo que sigue es interno: está acá para poder reservar la cola sin memoria dinámica. */

typedef struct {
    uint8_t slot;       /* número de archivo: q00, q01, ... */
    uint16_t unacked;   /* eventos sin confirmar */
    uint32_t first_seq; /* seq del primer evento del archivo */
    uint32_t last_seq;  /* seq del último evento del archivo */
} event_queue_file_t;

typedef struct {
    char dir[EVENT_QUEUE_DIR_MAX];
    uint16_t n_slots;
    uint16_t file_bytes;

    /* Archivos en uso, del más viejo al más nuevo. El último puede estar abierto para escribir. */
    event_queue_file_t files[EVENT_QUEUE_FILES_MAX];
    uint16_t n_files;
    FILE *tail;

    /* El último archivo, si está abierto, también está en memoria: así se lee sin tocar el archivo. */
    uint8_t tail_buf[EVENT_QUEUE_FILE_BYTES_MAX];
    uint16_t tail_bytes;
    /* El archivo más viejo, si no es el que está abierto. */
    uint8_t head_buf[EVENT_QUEUE_FILE_BYTES_MAX];
    uint16_t head_bytes;
    uint16_t head_off; /* dónde empieza el primer evento sin confirmar */

    uint32_t acked; /* último seq confirmado o descartado */
    bool has_acked;
    uint32_t acked_saved; /* el que está guardado en "ack" */
    bool has_saved;
    uint32_t last_seq; /* el seq más alto que se guardó alguna vez */
    bool has_last;

    uint32_t dropped;
    uint32_t recovered;
    uint32_t write_errors;
} event_queue_t;

/**
 * Abre la cola: lee lo que quedó en la carpeta, descarta los archivos rotos o
 * ya confirmados y deja listo el primer evento sin confirmar. Los eventos
 * nuevos van a un archivo nuevo. Devuelve false si la configuración no sirve.
 */
bool event_queue_open(event_queue_t *q, const event_queue_config_t *cfg);

/**
 * Guarda un evento al final de la cola. @p seq tiene que ser mayor que todos
 * los anteriores. Si la cola está llena, primero descarta el archivo más
 * viejo. Devuelve false si el evento no se pudo guardar (y lo cuenta como
 * descartado).
 */
bool event_queue_push(event_queue_t *q, uint32_t seq, const char *payload);

/**
 * El evento sin confirmar número @p index, contando desde el más viejo. Solo
 * llega hasta el final del archivo más viejo: para publicar varios a la vez
 * alcanza, y no hace falta tener más de un archivo en memoria.
 */
bool event_queue_peek(const event_queue_t *q, size_t index, event_queue_record_t *out);

/**
 * Saca el evento más viejo, que tiene que ser @p seq (el broker lo confirmó).
 * Devuelve false si el más viejo es otro: la cola no cambia.
 */
bool event_queue_pop(event_queue_t *q, uint32_t seq);

/**
 * Guarda en la flash el último seq confirmado, si cambió. Lo que se confirmó
 * después de la última vez se vuelve a mandar tras un corte de luz (el
 * servidor descarta los repetidos por seq). Devuelve false si no se pudo.
 */
bool event_queue_save(event_queue_t *q);

/** Guarda el último seq confirmado y cierra el archivo abierto. */
void event_queue_close(event_queue_t *q);

/**
 * El seq más alto que se guardó en la cola, aunque ya se haya confirmado.
 * Devuelve false si la cola no tiene ese dato (por ejemplo, recién formateada).
 */
bool event_queue_last_seq(const event_queue_t *q, uint32_t *out);

/** Eventos sin confirmar. */
uint32_t event_queue_len(const event_queue_t *q);

void event_queue_get_stats(const event_queue_t *q, event_queue_stats_t *out);

/** CRC-32 (el de zlib). Lo usan los registros y el archivo "ack"; está acá para los tests. */
uint32_t event_queue_crc32(uint32_t crc, const void *data, size_t len);

#ifdef __cplusplus
}
#endif
