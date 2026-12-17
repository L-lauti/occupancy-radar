#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Prefijo de todos los id de dispositivo. El id también es el client id de MQTT y el CN del certificado. */
#define DEVICE_ID_PREFIX "occ-"

/** Longitud de un id de dispositivo sin el NUL final: el prefijo más 6 dígitos hexadecimales. */
#define DEVICE_ID_LEN 10

/** Tamaño de buffer necesario para guardar un id de dispositivo, incluido el NUL final. */
#define DEVICE_ID_BUF_SIZE (DEVICE_ID_LEN + 1)

/** Longitud de una dirección MAC en bytes. */
#define DEVICE_ID_MAC_LEN 6

/**
 * Arma el id del dispositivo a partir de una dirección MAC: DEVICE_ID_PREFIX
 * seguido de los últimos tres bytes de la MAC en hexadecimal y en minúsculas.
 *
 * Ejemplo: 24:58:7c:a1:b2:c3 -> "occ-a1b2c3".
 *
 * @param mac      Dirección MAC, DEVICE_ID_MAC_LEN bytes.
 * @param out      Buffer de salida.
 * @param out_size Tamaño de @p out en bytes; tiene que ser al menos DEVICE_ID_BUF_SIZE.
 * @return true si sale bien. false si algún argumento es NULL o el buffer es
 *         demasiado chico; en ese caso @p out queda como string vacío cuando
 *         @p out no es NULL y @p out_size no es 0.
 */
bool device_id_from_mac(const uint8_t *mac, char *out, size_t out_size);

#ifdef __cplusplus
}
#endif
