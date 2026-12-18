#pragma once

/*
 * Log remoto: los mensajes que vale la pena ver desde la página (topic `log`).
 * rlog() escribe en la consola como ESP_LOG y deja una copia en una cola
 * chica; la tarea publisher la vacía con rlog_flush() cuando hay conexión.
 * No bloquea, así que se puede llamar desde cualquier tarea.
 */

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    RLOG_DEBUG,
    RLOG_INFO,
    RLOG_WARNING,
    RLOG_ERROR,
} rlog_level_t;

/** Crea la cola. Antes de llamarla, rlog() solo escribe en la consola. */
void rlog_init(void);

void rlog(rlog_level_t level, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));

/**
 * Publica lo que haya en la cola, con un tope de mensajes por minuto para que
 * un error que se repite no tape al resto. Llamarla solo desde una tarea.
 */
void rlog_flush(void);

#ifdef __cplusplus
}
#endif
