#pragma once

/*
 * Core dump de la última falla. Después de un panic, ESP-IDF guarda en la
 * partición `coredump` un volcado en formato ELF con las tareas, sus pilas y
 * los registros. Al arrancar se lee el resumen y, con el broker conectado, se
 * sube el volcado entero al servidor por el topic `coredump`, en partes. Se
 * borra de la flash cuando el broker confirmó todas.
 *
 * Todo corre en la tarea publisher, que reparte las confirmaciones (PUBACK).
 */

#include <stdbool.h>
#include <stdint.h>

/** Al arrancar: busca un volcado válido y arma su resumen. Si está dañado, lo borra. */
void coredump_init(void);

/** Manda lo que falta, si hay un volcado pendiente y conexión. Llamarla en cada vuelta de la tarea. */
void coredump_poll(int64_t now_us);

/** Confirmación del broker. Devuelve true si @p msg_id era una parte del volcado. */
bool coredump_on_ack(int msg_id);
