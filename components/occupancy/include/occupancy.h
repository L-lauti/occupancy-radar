#pragma once

/*
 * Lógica de ocupación, sin dependencias de ESP-IDF: recibe los reportes del
 * LD2450 trama a trama y decide cuántas personas hay. Sigue a cada objetivo
 * entre tramas y usa un tiempo de confirmación y otro de espera para que el
 * conteo no parpadee. Además maneja zonas (excluidas o de ocupación) y una
 * línea de paso opcional para contar entradas y salidas, y suaviza la
 * posición que se muestra de cada objetivo.
 *
 * tests/host la prueba en la PC con escenarios del simulador. El criterio está
 * en docs/design.md, "Lógica de ocupación".
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ld2450.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Zonas que acepta la configuración. */
#define OCCUPANCY_MAX_ZONES 4

/** Largo máximo del nombre de una zona, con el NUL final. */
#define OCCUPANCY_ZONE_NAME_LEN 16

/** Objetivos que se siguen a la vez: los que ve el radar más los que se dejaron de ver hace poco. */
#define OCCUPANCY_MAX_TRACKS 6

/** Eventos que puede devolver una trama: el conteo, uno por zona y un cruce por objetivo. */
#define OCCUPANCY_MAX_EVENTS (1 + OCCUPANCY_MAX_ZONES + LD2450_MAX_TARGETS)

typedef enum {
    OCCUPANCY_ZONE_EXCLUDE, /**< Lo que se detecta adentro se ignora (un reflejo, un ventilador). */
    OCCUPANCY_ZONE_AREA,    /**< Se cuenta cuántas personas hay adentro (una cama, un escritorio). */
} occupancy_zone_kind_t;

/** Rectángulo en las coordenadas del radar: x a los costados, y hacia adelante, en mm. */
typedef struct {
    occupancy_zone_kind_t kind;
    char name[OCCUPANCY_ZONE_NAME_LEN]; /**< Solo las áreas: es el nombre que va en los eventos. */
    int16_t x_min_mm;
    int16_t x_max_mm;
    int16_t y_min_mm;
    int16_t y_max_mm;
} occupancy_zone_t;

/**
 * Línea de paso, de (x1, y1) a (x2, y2). Mirando desde el primer punto hacia
 * el segundo, cruzar de izquierda a derecha es entrar y de derecha a izquierda
 * es salir: para invertir el sentido se dan los puntos al revés.
 */
typedef struct {
    bool enabled;
    int16_t x1_mm;
    int16_t y1_mm;
    int16_t x2_mm;
    int16_t y2_mm;
} occupancy_line_t;

typedef struct {
    uint32_t confirm_ms;        /**< Tiempo que hay que ver un objetivo nuevo para contarlo. */
    uint32_t gap_ms;            /**< Hueco máximo sin verlo mientras se confirma. */
    uint32_t hold_ms;           /**< Tiempo que una persona contada sigue contada sin verse. */
    uint32_t settle_ms;         /**< Tiempo que un conteo nuevo tiene que mantenerse para generar un evento. */
    uint32_t smooth_ms;         /**< Constante de tiempo del suavizado de la posición que se muestra; 0 no suaviza. */
    uint32_t freeze_ms;         /**< Un objetivo que el radar repite idéntico este tiempo se ignora; 0 no lo filtra. */
    uint16_t max_range_mm;      /**< Más lejos que esto, el objetivo se descarta. */
    uint16_t half_fov_deg;      /**< Mitad del ángulo de visión aceptado; 90 o más no filtra por ángulo. */
    uint16_t max_speed_cm_s;    /**< Más rápido que esto, el objetivo se descarta. */
    uint16_t gate_mm;           /**< Distancia máxima entre dos tramas seguidas para ser el mismo objetivo. */
    uint16_t gate_growth_mm_s;  /**< Cuánto crece esa distancia por segundo sin ver al objetivo. */
    uint16_t gate_max_mm;       /**< Tope de esa distancia. */
    uint16_t margin_mm;         /**< Histéresis de las áreas y de la línea de paso. */
    uint16_t still_mm;          /**< La posición que se muestra no se mueve si la suavizada no se aleja más que esto. */
    uint8_t n_zones;
    occupancy_zone_t zones[OCCUPANCY_MAX_ZONES];
    occupancy_line_t line;
} occupancy_config_t;

typedef enum {
    OCCUPANCY_EVENT_COUNT, /**< Cambió el conteo total. */
    OCCUPANCY_EVENT_ZONE,  /**< Cambió el conteo de un área. */
    OCCUPANCY_EVENT_LINE,  /**< Una persona cruzó la línea de paso. */
} occupancy_event_type_t;

typedef struct {
    occupancy_event_type_t type;
    uint8_t zone;  /**< ZONE: índice del área en occupancy_config_t.zones. */
    uint8_t count; /**< COUNT y ZONE: conteo nuevo. */
    uint8_t prev;  /**< COUNT y ZONE: conteo anterior. */
    bool inward;   /**< LINE: true si entró, false si salió. */
} occupancy_event_t;

/** Lo que devuelve cada trama. */
typedef struct {
    uint8_t counted_mask; /**< Bit i en 1: el objetivo i del reporte es una persona contada. */
    uint8_t n_events;
    occupancy_event_t events[OCCUPANCY_MAX_EVENTS];
    /**
     * Posición para mostrar del objetivo i del reporte (solo los presentes): la suavizada si se lo sigue, la del radar
     * si no (descartado, excluido, trabado o sin lugar para seguirlo).
     */
    int16_t x_mm[LD2450_MAX_TARGETS];
    int16_t y_mm[LD2450_MAX_TARGETS];
} occupancy_result_t;

typedef struct {
    uint32_t frames;           /**< Reportes procesados. */
    uint32_t rejected;         /**< Objetivos descartados por posición o velocidad imposibles. */
    uint32_t excluded;         /**< Objetivos dentro de una zona excluida. */
    uint32_t frozen;           /**< Objetivos ignorados porque el radar los repetía idénticos (trabados). */
    uint32_t tracks_started;   /**< Objetivos nuevos. */
    uint32_t tracks_confirmed; /**< Objetivos nuevos que llegaron a contarse. */
    uint32_t tracks_dropped;   /**< Objetivos nuevos que desaparecieron antes de confirmarse. */
    uint32_t handovers;        /**< Objetivos nuevos que tomaron el lugar de una persona contada que no se veía. */
    uint32_t line_in;          /**< Entradas por la línea de paso. */
    uint32_t line_out;         /**< Salidas por la línea de paso. */
} occupancy_stats_t;

/* Estado interno: está acá para poder reservarlo sin memoria dinámica. No usar los campos directamente. */
typedef struct {
    uint8_t state;
    int8_t side; /**< Lado de la línea de paso: 1 izquierda, -1 derecha, 0 sin definir. */
    uint8_t areas;
    int16_t x_mm; /**< Última posición del radar: con esta se sigue y se cuenta. */
    int16_t y_mm;
    int16_t shown_x_mm; /**< Posición que se muestra. */
    int16_t shown_y_mm;
    int32_t smooth_x_q4; /**< Posición suavizada, en 1/16 mm. */
    int32_t smooth_y_q4;
    int64_t first_ms;
    int64_t last_ms;
} occupancy_track_t;

/* Un objetivo de la trama anterior y desde cuándo el radar lo repite idéntico. */
typedef struct {
    bool present;
    int16_t x_mm;
    int16_t y_mm;
    int16_t speed_cm_s;
    int64_t since_ms;
} occupancy_seen_t;

typedef struct {
    uint8_t value;
    uint8_t candidate;
    bool pending;
    int64_t since_ms;
} occupancy_settle_t;

typedef struct {
    occupancy_config_t cfg;
    int32_t fov_slope_q10; /**< tan(half_fov) * 1024, o -1 si no se filtra por ángulo. */
    int64_t line_len_mm;
    occupancy_track_t tracks[OCCUPANCY_MAX_TRACKS];
    occupancy_seen_t seen[LD2450_MAX_TARGETS];
    occupancy_settle_t count;
    occupancy_settle_t zones[OCCUPANCY_MAX_ZONES];
    occupancy_stats_t stats;
} occupancy_t;

/** Llena @p cfg con los valores por defecto: sin zonas ni línea de paso. */
void occupancy_default_config(occupancy_config_t *cfg);

/**
 * Arranca con la sala vacía. Devuelve false si la configuración no sirve: más
 * zonas que OCCUPANCY_MAX_ZONES, un rectángulo con el mínimo mayor que el
 * máximo o una línea de paso de largo cero.
 */
bool occupancy_init(occupancy_t *occ, const occupancy_config_t *cfg);

/**
 * Procesa un reporte del radar recibido en @p now_ms (un reloj monotónico en
 * ms) y deja en @p out los objetivos contados y los eventos de esta trama.
 *
 * El conteo solo avanza con las tramas: si el radar deja de mandar, queda el
 * último.
 */
void occupancy_update(occupancy_t *occ, const ld2450_report_t *report, int64_t now_ms, occupancy_result_t *out);

/** Conteo actual: el del último evento OCCUPANCY_EVENT_COUNT. */
uint8_t occupancy_count(const occupancy_t *occ);

/** Conteo actual de la zona @p zone; 0 si no es un área. */
uint8_t occupancy_zone_count(const occupancy_t *occ, size_t zone);

/** Copia los contadores. */
void occupancy_get_stats(const occupancy_t *occ, occupancy_stats_t *out);

/**
 * Lee las zonas y la línea de paso de un texto, como el de la opción del
 * menuconfig. Los elementos van separados por `;`, con las coordenadas en mm:
 *
 *     exclude=x1,y1,x2,y2         zona excluida (dos esquinas opuestas)
 *     area:nombre=x1,y1,x2,y2     área con nombre: letras, números, _ o -
 *     line=x1,y1,x2,y2            línea de paso
 *
 * Por ejemplo `exclude=1300,4000,1700,4400;area:cama=-1000,500,1000,2500`.
 * Un texto vacío deja la configuración sin zonas ni línea. Si hay un error
 * devuelve false y no cambia @p cfg.
 */
bool occupancy_parse_zones(const char *text, occupancy_config_t *cfg);

#ifdef __cplusplus
}
#endif
