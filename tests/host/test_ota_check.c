#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ota_check.h"
#include "unity.h"

void setUp(void) {}
void tearDown(void) {}

#define SHA "00112233445566778899aabbccddeeff00112233445566778899AABBCCDDEEFF"
#define SLOT 0x1C0000U
#define URL "https://pi.local:8443/fw/x.bin"
#define CHIP_C3 0x0005U

/* --- Pedido ---------------------------------------------------------------- */

static void test_request_ok_returns_the_hash(void)
{
    uint8_t sha[OTA_CHECK_SHA256_LEN] = {0};
    TEST_ASSERT_EQUAL(OTA_CHECK_OK, ota_check_request("0.3.0", URL, SHA, 1000000U, SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL_HEX8(0x00, sha[0]);
    TEST_ASSERT_EQUAL_HEX8(0x11, sha[1]);
    TEST_ASSERT_EQUAL_HEX8(0xff, sha[15]);
    TEST_ASSERT_EQUAL_HEX8(0xaa, sha[26]); /* Las mayúsculas valen igual. */
    TEST_ASSERT_EQUAL_HEX8(0xff, sha[31]);
}

static void test_request_errors(void)
{
    uint8_t sha[OTA_CHECK_SHA256_LEN];
    TEST_ASSERT_EQUAL(OTA_CHECK_BAD_VERSION, ota_check_request("", URL, SHA, 1000U, SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL(OTA_CHECK_BAD_VERSION, ota_check_request(NULL, URL, SHA, 1000U, SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL(OTA_CHECK_SAME_VERSION, ota_check_request("0.2.0", URL, SHA, 1000U, SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL(OTA_CHECK_BAD_URL,
                      ota_check_request("0.3.0", "http://pi/fw/x.bin", SHA, 1000U, SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL(OTA_CHECK_BAD_URL, ota_check_request("0.3.0", "https://", SHA, 1000U, SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL(OTA_CHECK_BAD_SHA256, ota_check_request("0.3.0", URL, "abc", 1000U, SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL(OTA_CHECK_BAD_SHA256,
                      ota_check_request("0.3.0", URL,
                                        "zz112233445566778899aabbccddeeff00112233445566778899aabbccddeeff", 1000U,
                                        SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL(OTA_CHECK_TOO_SMALL, ota_check_request("0.3.0", URL, SHA, 50U, SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL(OTA_CHECK_TOO_BIG, ota_check_request("0.3.0", URL, SHA, SLOT + 1U, SLOT, "0.2.0", sha));
    TEST_ASSERT_EQUAL(OTA_CHECK_OK, ota_check_request("0.3.0", URL, SHA, SLOT, SLOT, "0.2.0", sha));
}

static void test_request_texts_are_in_spanish(void)
{
    TEST_ASSERT_EQUAL_STRING("el nodo ya tiene esa versión", ota_check_request_text(OTA_CHECK_SAME_VERSION));
    TEST_ASSERT_EQUAL_STRING("la imagen no entra en el slot OTA", ota_check_request_text(OTA_CHECK_TOO_BIG));
    TEST_ASSERT_EQUAL_STRING("pedido inválido", ota_check_request_text((ota_check_request_t)99));
}

/* --- Encabezado de la imagen ----------------------------------------------- */

/* Arma el comienzo de una imagen de app como la que genera ESP-IDF. */
static void make_header(uint8_t *buf, size_t len, uint16_t chip, const char *project, const char *version)
{
    memset(buf, 0, len);
    buf[0] = 0xE9;
    buf[12] = (uint8_t)(chip & 0xFFU);
    buf[13] = (uint8_t)(chip >> 8);
    /* esp_app_desc_t.magic_word = 0xABCD5432 en little endian. */
    buf[32] = 0x32;
    buf[33] = 0x54;
    buf[34] = 0xCD;
    buf[35] = 0xAB;
    memcpy(buf + 48, version, strlen(version));
    memcpy(buf + 80, project, strlen(project));
}

static const ota_check_expect_t EXPECT = {.chip_id = CHIP_C3, .project = "radar-node", .version = "0.3.0"};

static void test_image_ok(void)
{
    uint8_t buf[OTA_CHECK_HEADER_LEN];
    make_header(buf, sizeof(buf), CHIP_C3, "radar-node", "0.3.0");
    ota_check_header_t header;
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_OK, ota_check_image(buf, sizeof(buf), &EXPECT, &header));
    TEST_ASSERT_EQUAL_HEX16(CHIP_C3, header.chip_id);
    TEST_ASSERT_EQUAL_STRING("radar-node", header.project);
    TEST_ASSERT_EQUAL_STRING("0.3.0", header.version);
}

static void test_image_mismatches(void)
{
    uint8_t buf[OTA_CHECK_HEADER_LEN];
    ota_check_header_t header;
    char detail[OTA_CHECK_DETAIL_MAX];

    make_header(buf, sizeof(buf), 0x0000U, "radar-node", "0.3.0");
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_OTHER_CHIP, ota_check_image(buf, sizeof(buf), &EXPECT, &header));
    ota_check_image_detail(OTA_CHECK_IMAGE_OTHER_CHIP, &header, &EXPECT, detail, sizeof(detail));
    TEST_ASSERT_EQUAL_STRING("la imagen es para otro chip (id 0x0000)", detail);

    make_header(buf, sizeof(buf), CHIP_C3, "otro-proyecto", "0.3.0");
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_OTHER_PROJECT, ota_check_image(buf, sizeof(buf), &EXPECT, &header));
    ota_check_image_detail(OTA_CHECK_IMAGE_OTHER_PROJECT, &header, &EXPECT, detail, sizeof(detail));
    TEST_ASSERT_EQUAL_STRING("la imagen es del proyecto otro-proyecto, no de radar-node", detail);

    make_header(buf, sizeof(buf), CHIP_C3, "radar-node", "0.2.9");
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_OTHER_VERSION, ota_check_image(buf, sizeof(buf), &EXPECT, &header));
    ota_check_image_detail(OTA_CHECK_IMAGE_OTHER_VERSION, &header, &EXPECT, detail, sizeof(detail));
    TEST_ASSERT_EQUAL_STRING("la imagen trae la versión 0.2.9 y se pidió la 0.3.0", detail);
}

static void test_image_not_an_app(void)
{
    uint8_t buf[OTA_CHECK_HEADER_LEN];
    make_header(buf, sizeof(buf), CHIP_C3, "radar-node", "0.3.0");
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_NOT_APP, ota_check_image(buf, sizeof(buf) - 1U, &EXPECT, NULL));
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_NOT_APP, ota_check_image(NULL, sizeof(buf), &EXPECT, NULL));

    buf[0] = 0x00;
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_NOT_APP, ota_check_image(buf, sizeof(buf), &EXPECT, NULL));

    make_header(buf, sizeof(buf), CHIP_C3, "radar-node", "0.3.0");
    buf[35] = 0x00; /* Sin esp_app_desc_t. */
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_NOT_APP, ota_check_image(buf, sizeof(buf), &EXPECT, NULL));

    make_header(buf, sizeof(buf), CHIP_C3, "", "0.3.0");
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_NOT_APP, ota_check_image(buf, sizeof(buf), &EXPECT, NULL));
}

static void test_image_fields_without_nul_are_cut(void)
{
    /* Una versión de 32 caracteres sin NUL ocupa todo el campo: se corta a 31 y no se lee de más. */
    uint8_t buf[OTA_CHECK_HEADER_LEN];
    make_header(buf, sizeof(buf), CHIP_C3, "radar-node", "0.3.0");
    memset(buf + 48, 'v', 32);
    memset(buf + 80, 'p', 32);
    ota_check_header_t header;
    TEST_ASSERT_EQUAL(OTA_CHECK_IMAGE_OTHER_PROJECT, ota_check_image(buf, sizeof(buf), &EXPECT, &header));
    TEST_ASSERT_EQUAL_size_t(31U, strlen(header.version));
    TEST_ASSERT_EQUAL_size_t(31U, strlen(header.project));
}

/* --- Avance ---------------------------------------------------------------- */

static void test_progress_reports_each_step_once_up_to_90(void)
{
    ota_check_progress_t progress;
    ota_check_progress_init(&progress, 1000U);
    TEST_ASSERT_EQUAL_INT(-1, ota_check_progress_update(&progress, 50U));
    TEST_ASSERT_EQUAL_INT(10, ota_check_progress_update(&progress, 100U));
    TEST_ASSERT_EQUAL_INT(-1, ota_check_progress_update(&progress, 150U));
    TEST_ASSERT_EQUAL_INT(30, ota_check_progress_update(&progress, 399U)); /* Saltea el 20. */
    TEST_ASSERT_EQUAL_INT(90, ota_check_progress_update(&progress, 950U));
    TEST_ASSERT_EQUAL_INT(-1, ota_check_progress_update(&progress, 1000U)); /* El 100 no lo da. */
    TEST_ASSERT_EQUAL_INT(-1, ota_check_progress_update(&progress, 5000U));
}

static void test_progress_big_images_and_zero_total(void)
{
    ota_check_progress_t progress;
    ota_check_progress_init(&progress, 0xFFFFFFFFU);
    TEST_ASSERT_EQUAL_INT(50, ota_check_progress_update(&progress, 0x80000000U));
    ota_check_progress_init(&progress, 0U);
    TEST_ASSERT_EQUAL_INT(-1, ota_check_progress_update(&progress, 10U));
}

/* --- Después de reiniciar -------------------------------------------------- */

static ota_check_boot_t after_boot(ota_check_boot_in_t in, char *detail)
{
    return ota_check_after_boot(&in, detail, OTA_CHECK_DETAIL_MAX);
}

static void test_after_boot_without_pending(void)
{
    char detail[OTA_CHECK_DETAIL_MAX] = "x";
    TEST_ASSERT_EQUAL(OTA_CHECK_BOOT_NOTHING,
                      after_boot((ota_check_boot_in_t){.has_pending = false, .running = "0.2.0", .trial = true},
                                 detail));
    TEST_ASSERT_EQUAL_STRING("", detail);
    TEST_ASSERT_EQUAL(OTA_CHECK_BOOT_NOTHING, ota_check_after_boot(NULL, detail, sizeof(detail)));
}

static void test_after_boot_new_version(void)
{
    char detail[OTA_CHECK_DETAIL_MAX];
    const ota_check_boot_in_t trial = {.has_pending = true, .target = "0.3.0", .running = "0.3.0", .trial = true};
    TEST_ASSERT_EQUAL(OTA_CHECK_BOOT_WAIT, after_boot(trial, detail));

    ota_check_boot_in_t confirmed = trial;
    confirmed.trial = false;
    TEST_ASSERT_EQUAL(OTA_CHECK_BOOT_DONE, after_boot(confirmed, detail));
    TEST_ASSERT_EQUAL_STRING("versión 0.3.0 funcionando", detail);
}

static void test_after_boot_rolled_back(void)
{
    char detail[OTA_CHECK_DETAIL_MAX];
    TEST_ASSERT_EQUAL(OTA_CHECK_BOOT_FAILED,
                      after_boot((ota_check_boot_in_t){.has_pending = true,
                                                       .target = "0.3.0",
                                                       .fail_reason = "sin tramas del radar",
                                                       .running = "0.2.0",
                                                       .invalid = "0.3.0"},
                                 detail));
    TEST_ASSERT_EQUAL_STRING("la versión 0.3.0 no pasó la autoverificación (sin tramas del radar); volvió a la 0.2.0",
                             detail);

    TEST_ASSERT_EQUAL(OTA_CHECK_BOOT_FAILED,
                      after_boot((ota_check_boot_in_t){.has_pending = true,
                                                       .target = "0.3.0",
                                                       .fail_reason = "",
                                                       .running = "0.2.0",
                                                       .invalid = "0.3.0"},
                                 detail));
    TEST_ASSERT_EQUAL_STRING("la versión 0.3.0 no arrancó bien; volvió a la 0.2.0", detail);

    /* Se cortó la luz durante la descarga: el slot nuevo nunca quedó elegido. */
    TEST_ASSERT_EQUAL(OTA_CHECK_BOOT_FAILED,
                      after_boot((ota_check_boot_in_t){.has_pending = true, .target = "0.3.0", .running = "0.2.0"},
                                 detail));
    TEST_ASSERT_EQUAL_STRING("la versión 0.3.0 no quedó instalada; sigue la 0.2.0", detail);
}

static void test_after_boot_detail_is_cut_safely(void)
{
    char detail[16];
    const ota_check_boot_in_t in = {.has_pending = true, .target = "0.3.0", .running = "0.3.0"};
    TEST_ASSERT_EQUAL(OTA_CHECK_BOOT_DONE, ota_check_after_boot(&in, detail, sizeof(detail)));
    TEST_ASSERT_EQUAL_STRING("versión 0.3.0 ", detail); /* 15 bytes: la "ó" ocupa dos. */
    TEST_ASSERT_EQUAL(OTA_CHECK_BOOT_DONE, ota_check_after_boot(&in, NULL, 0));
}

static void test_missing_checks(void)
{
    char buf[OTA_CHECK_DETAIL_MAX];
    ota_check_missing(OTA_CHECK_WIFI, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("sin broker, sin tramas del radar", buf);
    ota_check_missing(0, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("sin Wi-Fi, sin broker, sin tramas del radar", buf);
    TEST_ASSERT_LESS_THAN_size_t(OTA_CHECK_MISSING_MAX, strlen(buf));
    ota_check_missing(OTA_CHECK_ALL, buf, sizeof(buf));
    TEST_ASSERT_EQUAL_STRING("", buf);

    char small[12];
    ota_check_missing(0, small, sizeof(small));
    TEST_ASSERT_EQUAL_STRING("sin Wi-Fi", small);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_request_ok_returns_the_hash);
    RUN_TEST(test_request_errors);
    RUN_TEST(test_request_texts_are_in_spanish);
    RUN_TEST(test_image_ok);
    RUN_TEST(test_image_mismatches);
    RUN_TEST(test_image_not_an_app);
    RUN_TEST(test_image_fields_without_nul_are_cut);
    RUN_TEST(test_progress_reports_each_step_once_up_to_90);
    RUN_TEST(test_progress_big_images_and_zero_total);
    RUN_TEST(test_after_boot_without_pending);
    RUN_TEST(test_after_boot_new_version);
    RUN_TEST(test_after_boot_rolled_back);
    RUN_TEST(test_after_boot_detail_is_cut_safely);
    RUN_TEST(test_missing_checks);
    return UNITY_END();
}
