#include "device_id.h"

#include <string.h>

#define DEVICE_ID_PREFIX_LEN (sizeof(DEVICE_ID_PREFIX) - 1U)
#define DEVICE_ID_MAC_BYTES_USED 3U

_Static_assert(DEVICE_ID_PREFIX_LEN + 2U * DEVICE_ID_MAC_BYTES_USED == DEVICE_ID_LEN,
               "DEVICE_ID_LEN no coincide con el prefijo y los bytes de la MAC que se usan");

static const char HEX_DIGITS[] = "0123456789abcdef";

bool device_id_from_mac(const uint8_t *mac, char *out, size_t out_size)
{
    if (out != NULL && out_size > 0U) {
        out[0] = '\0';
    }
    if (mac == NULL || out == NULL || out_size < DEVICE_ID_BUF_SIZE) {
        return false;
    }

    memcpy(out, DEVICE_ID_PREFIX, DEVICE_ID_PREFIX_LEN);
    size_t pos = DEVICE_ID_PREFIX_LEN;
    for (size_t i = DEVICE_ID_MAC_LEN - DEVICE_ID_MAC_BYTES_USED; i < DEVICE_ID_MAC_LEN; ++i) {
        out[pos++] = HEX_DIGITS[mac[i] >> 4];
        out[pos++] = HEX_DIGITS[mac[i] & 0x0FU];
    }
    out[pos] = '\0';
    return true;
}
