#include <stdint.h>
#include <string.h>

#include "device_id.h"
#include "unity.h"

static const uint8_t MAC[DEVICE_ID_MAC_LEN] = {0x24, 0x58, 0x7C, 0xA1, 0xB2, 0xC3};

void setUp(void) {}
void tearDown(void) {}

static void test_formats_last_three_bytes_as_lowercase_hex(void)
{
    char out[DEVICE_ID_BUF_SIZE];
    TEST_ASSERT_TRUE(device_id_from_mac(MAC, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("occ-a1b2c3", out);
}

static void test_keeps_leading_zeros(void)
{
    const uint8_t mac[DEVICE_ID_MAC_LEN] = {0xFF, 0xFF, 0xFF, 0x00, 0x0A, 0x01};
    char out[DEVICE_ID_BUF_SIZE];
    TEST_ASSERT_TRUE(device_id_from_mac(mac, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("occ-000a01", out);
}

static void test_length_matches_constant(void)
{
    char out[DEVICE_ID_BUF_SIZE];
    TEST_ASSERT_TRUE(device_id_from_mac(MAC, out, sizeof(out)));
    TEST_ASSERT_EQUAL_size_t(DEVICE_ID_LEN, strlen(out));
}

static void test_does_not_write_past_the_given_size(void)
{
    char buf[DEVICE_ID_BUF_SIZE + 4];
    memset(buf, 0x5A, sizeof(buf));
    TEST_ASSERT_TRUE(device_id_from_mac(MAC, buf, DEVICE_ID_BUF_SIZE));
    for (size_t i = DEVICE_ID_BUF_SIZE; i < sizeof(buf); ++i) {
        TEST_ASSERT_EQUAL_HEX8(0x5A, (uint8_t)buf[i]);
    }
}

static void test_rejects_a_buffer_one_byte_too_small(void)
{
    char out[DEVICE_ID_BUF_SIZE];
    memset(out, 'X', sizeof(out));
    TEST_ASSERT_FALSE(device_id_from_mac(MAC, out, DEVICE_ID_BUF_SIZE - 1));
    TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_rejects_null_mac_and_clears_output(void)
{
    char out[DEVICE_ID_BUF_SIZE];
    memset(out, 'X', sizeof(out));
    TEST_ASSERT_FALSE(device_id_from_mac(NULL, out, sizeof(out)));
    TEST_ASSERT_EQUAL_STRING("", out);
}

static void test_rejects_null_output_and_zero_size(void)
{
    char out[DEVICE_ID_BUF_SIZE];
    memset(out, 'X', sizeof(out));
    TEST_ASSERT_FALSE(device_id_from_mac(MAC, NULL, sizeof(out)));
    TEST_ASSERT_FALSE(device_id_from_mac(MAC, out, 0));
    TEST_ASSERT_EQUAL_CHAR('X', out[0]);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_formats_last_three_bytes_as_lowercase_hex);
    RUN_TEST(test_keeps_leading_zeros);
    RUN_TEST(test_length_matches_constant);
    RUN_TEST(test_does_not_write_past_the_given_size);
    RUN_TEST(test_rejects_a_buffer_one_byte_too_small);
    RUN_TEST(test_rejects_null_mac_and_clears_output);
    RUN_TEST(test_rejects_null_output_and_zero_size);
    return UNITY_END();
}
