#pragma once

/*
 * Lectura del HLK-LD2450 por la UART1. Una tarea dueña de la UART alimenta el
 * parser del componente ld2450, deja el último reporte disponible para el
 * resto de la app y encola todos para la lógica de ocupación.
 */

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "ld2450.h"

typedef struct {
    ld2450_report_t report;
    int64_t timestamp_us; /**< esp_timer_get_time() al recibir la trama. */
} radar_sample_t;

typedef struct {
    ld2450_stats_t parser; /**< Tramas válidas e inválidas, bytes descartados. */
    uint32_t uart_bytes;   /**< Bytes leídos de la UART. */
    uint32_t silences;     /**< Veces que el radar dejó de mandar tramas. */
    uint32_t overruns;     /**< Reportes que se descartaron porque nadie los sacó de la cola a tiempo. */
} radar_stats_t;

/**
 * Configura la UART1, arranca la tarea de lectura y, desde esa tarea, consulta
 * la versión de firmware del radar.
 */
esp_err_t radar_start(void);

/** Copia el último reporte. Devuelve false si todavía no llegó ninguno. */
bool radar_latest(radar_sample_t *out);

/**
 * Saca de la cola el reporte más viejo que todavía no se leyó, esperando hasta
 * @p timeout. Es para una sola tarea, la que cuenta personas: cada reporte
 * sale una vez. Si la cola se llena se descartan los más viejos (`overruns`).
 */
bool radar_next(radar_sample_t *out, TickType_t timeout);

/** Copia los contadores. */
void radar_get_stats(radar_stats_t *out);

/**
 * Reinicia el radar sin reiniciar el ESP32. Bloquea hasta que el radar
 * confirma o hasta @p timeout. Devuelve false si no respondió.
 */
bool radar_restart(TickType_t timeout);

/**
 * Prende o apaga el Bluetooth del radar y lo reinicia para que tome el
 * cambio. Bloquea como radar_restart().
 */
bool radar_set_bluetooth(bool on, TickType_t timeout);
