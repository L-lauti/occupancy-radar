#pragma once

/* Hora real por SNTP, para el campo `ts` de los mensajes. */

#ifdef __cplusplus
extern "C" {
#endif

/** Arranca SNTP con el servidor de CONFIG_RADAR_NODE_SNTP_SERVER. Requiere esp_netif_init(). */
void wallclock_start(void);

/** Hora Unix en segundos, o 0 si todavía no se puso en hora. */
double wallclock_now(void);

#ifdef __cplusplus
}
#endif
