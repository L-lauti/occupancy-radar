#include <stdint.h>

#include "backoff.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

/* Con random 0 sale el mínimo (la mitad del tope) y con UINT32_MAX algo dentro del rango. */
static void test_first_wait_is_between_half_and_base(void)
{
    backoff_t b;
    backoff_init(&b, 1000, 60000);
    TEST_ASSERT_EQUAL_UINT32(500, backoff_next(&b, 0));
    backoff_reset(&b);
    TEST_ASSERT_EQUAL_UINT32(1000, backoff_next(&b, 500));
    backoff_reset(&b);
    const uint32_t w = backoff_next(&b, UINT32_MAX);
    TEST_ASSERT_TRUE(w >= 500 && w <= 1000);
}

static void test_ceiling_doubles_until_max(void)
{
    backoff_t b;
    backoff_init(&b, 1000, 60000);
    /* Con random 0 la espera es la mitad del tope: 1 s, 2 s, 4 s ... hasta 60 s. */
    const uint32_t expected[] = {500, 1000, 2000, 4000, 8000, 16000, 30000, 30000, 30000};
    for (unsigned i = 0; i < sizeof(expected) / sizeof(expected[0]); ++i) {
        TEST_ASSERT_EQUAL_UINT32_MESSAGE(expected[i], backoff_next(&b, 0), "intento");
    }
}

static void test_never_exceeds_max(void)
{
    backoff_t b;
    backoff_init(&b, 1000, 60000);
    for (uint32_t i = 0; i < 1000; ++i) {
        const uint32_t w = backoff_next(&b, i * 2654435761u);
        TEST_ASSERT_TRUE(w <= 60000);
    }
    /* El contador deja de crecer al llegar al máximo: no hay desborde después de muchos intentos. */
    TEST_ASSERT_TRUE(b.attempt < 32);
}

static void test_reset_goes_back_to_base(void)
{
    backoff_t b;
    backoff_init(&b, 1000, 60000);
    for (int i = 0; i < 10; ++i) {
        (void)backoff_next(&b, 0);
    }
    backoff_reset(&b);
    TEST_ASSERT_EQUAL_UINT32(500, backoff_next(&b, 0));
}

static void test_odd_configurations(void)
{
    backoff_t b;
    /* Base 0 se toma como 1 ms; un máximo menor que la base queda igual a la base. */
    backoff_init(&b, 0, 0);
    TEST_ASSERT_EQUAL_UINT32(1, b.base_ms);
    TEST_ASSERT_EQUAL_UINT32(1, b.max_ms);
    TEST_ASSERT_TRUE(backoff_next(&b, UINT32_MAX) <= 1);

    backoff_init(&b, 5000, 1000);
    TEST_ASSERT_EQUAL_UINT32(5000, b.max_ms);
    TEST_ASSERT_TRUE(backoff_next(&b, 123) <= 5000);

    /* Valores enormes: el tope no desborda. */
    backoff_init(&b, UINT32_MAX / 2, UINT32_MAX);
    for (int i = 0; i < 5; ++i) {
        TEST_ASSERT_TRUE(backoff_next(&b, UINT32_MAX) >= UINT32_MAX / 4);
    }

    /* Puntero nulo: no rompe. */
    backoff_init(NULL, 1, 2);
    backoff_reset(NULL);
    TEST_ASSERT_EQUAL_UINT32(0, backoff_next(NULL, 0));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_first_wait_is_between_half_and_base);
    RUN_TEST(test_ceiling_doubles_until_max);
    RUN_TEST(test_never_exceeds_max);
    RUN_TEST(test_reset_goes_back_to_base);
    RUN_TEST(test_odd_configurations);
    return UNITY_END();
}
