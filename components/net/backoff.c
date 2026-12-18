#include "backoff.h"

#include <stddef.h>

void backoff_init(backoff_t *b, uint32_t base_ms, uint32_t max_ms)
{
    if (b == NULL) {
        return;
    }
    /* Con base 0 el tope nunca crecería y attempt contaría sin fin. */
    b->base_ms = base_ms == 0 ? 1u : base_ms;
    b->max_ms = max_ms < b->base_ms ? b->base_ms : max_ms;
    b->attempt = 0;
}

uint32_t backoff_next(backoff_t *b, uint32_t random)
{
    if (b == NULL) {
        return 0;
    }
    uint32_t ceiling = b->base_ms;
    for (uint32_t i = 0; i < b->attempt && ceiling < b->max_ms; ++i) {
        ceiling = ceiling > b->max_ms / 2u ? b->max_ms : ceiling * 2u;
    }
    if (ceiling > b->max_ms) {
        ceiling = b->max_ms;
    }
    /* Una vez en el tope no hace falta seguir contando: así attempt nunca desborda. */
    if (ceiling < b->max_ms) {
        b->attempt++;
    }
    const uint32_t half = ceiling / 2u;
    const uint32_t spread = ceiling - half; /* la otra mitad, a lo sumo 2^31: spread + 1 no desborda */
    return half + random % (spread + 1u);
}

void backoff_reset(backoff_t *b)
{
    if (b != NULL) {
        b->attempt = 0;
    }
}
