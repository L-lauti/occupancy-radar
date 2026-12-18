#pragma once

/*
 * Espera entre reintentos con crecimiento exponencial y jitter. Lógica pura,
 * sin ESP-IDF: tests/host la prueba en la PC.
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t base_ms; /**< Tope de la primera espera. */
    uint32_t max_ms;  /**< Tope de cualquier espera. */
    uint32_t attempt; /**< Reintentos desde el último éxito. */
} backoff_t;

/** Inicializa @p b. Si @p max_ms es menor que @p base_ms, se usa @p base_ms como tope. */
void backoff_init(backoff_t *b, uint32_t base_ms, uint32_t max_ms);

/**
 * Devuelve la próxima espera y avanza un intento.
 *
 * El tope se duplica en cada intento (base, 2·base, 4·base...) hasta max_ms. La
 * espera es la mitad del tope más una parte al azar de la otra mitad, tomada
 * de @p random: así varios nodos que perdieron el Wi-Fi a la vez, por ejemplo
 * cuando se reinicia el router, no reintentan todos en el mismo instante.
 */
uint32_t backoff_next(backoff_t *b, uint32_t random);

/** Vuelve a la primera espera, después de una conexión exitosa. */
void backoff_reset(backoff_t *b);

#ifdef __cplusplus
}
#endif
