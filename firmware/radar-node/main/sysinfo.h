#pragma once

/* Datos del firmware y del arranque que se repiten en el log, en `status` y en `diag`. */

#ifdef __cplusplus
extern "C" {
#endif

/** Motivo del último reinicio con los nombres del contrato: power_on, sw, panic, task_wdt, brownout... */
const char *sysinfo_reset_reason(void);

/** Versión del firmware (sale de `git describe` al compilar). */
const char *sysinfo_fw_version(void);

/** Nombre del proyecto del firmware, que es el `type` del dispositivo: "radar-node". */
const char *sysinfo_project(void);

#ifdef __cplusplus
}
#endif
