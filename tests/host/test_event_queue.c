/* mkdtemp(), rmdir() y fileno() son de POSIX: con -std=c11 hay que pedirlos. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <direct.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "event_queue.h"
#include "unity.h"

/* Con 600 bytes por archivo entran 5 eventos de prueba (de 100 caracteres) en cada uno. */
#define SMALL_FILE 600
#define PER_SMALL_FILE 5
/* Lo que usa el nodo: 48 archivos de un bloque de LittleFS. */
#define NODE_FILES 48
#define NODE_FILE 4096

static char s_dir[EVENT_QUEUE_DIR_MAX];
static event_queue_t s_q;

/* ---- Carpeta temporal ------------------------------------------------------ */

static void file_path(char *out, size_t size, const char *name)
{
    snprintf(out, size, "%s/%s", s_dir, name);
}

static void slot_name(char *out, size_t size, unsigned slot)
{
    snprintf(out, size, "q%02u", slot);
}

static bool file_exists(const char *name)
{
    char path[EVENT_QUEUE_DIR_MAX + 16];
    file_path(path, sizeof(path), name);
    FILE *f = fopen(path, "rb");
    if (f != NULL) {
        fclose(f);
    }
    return f != NULL;
}

static unsigned files_on_disk(void)
{
    unsigned n = 0;
    for (unsigned slot = 0; slot < EVENT_QUEUE_FILES_MAX; ++slot) {
        char name[8];
        slot_name(name, sizeof(name), slot);
        n += file_exists(name) ? 1u : 0u;
    }
    return n;
}

static void write_file(const char *name, const void *data, size_t len, const char *mode)
{
    char path[EVENT_QUEUE_DIR_MAX + 16];
    file_path(path, sizeof(path), name);
    FILE *f = fopen(path, mode);
    TEST_ASSERT_NOT_NULL(f);
    TEST_ASSERT_EQUAL_size_t(len, fwrite(data, 1, len, f));
    fclose(f);
}

static size_t read_whole(const char *name, uint8_t *buf, size_t max)
{
    char path[EVENT_QUEUE_DIR_MAX + 16];
    file_path(path, sizeof(path), name);
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL(f);
    const size_t n = fread(buf, 1, max, f);
    fclose(f);
    return n;
}

void setUp(void)
{
#if defined(_WIN32)
    strcpy(s_dir, "eventq-XXXXXX");
    TEST_ASSERT_EQUAL(0, _mktemp_s(s_dir, strlen(s_dir) + 1));
    TEST_ASSERT_EQUAL(0, _mkdir(s_dir));
#else
    const char *tmp = getenv("TMPDIR");
    snprintf(s_dir, sizeof(s_dir), "%s/eventq-XXXXXX", tmp != NULL && tmp[0] != '\0' ? tmp : "/tmp");
    TEST_ASSERT_NOT_NULL(mkdtemp(s_dir));
#endif
}

void tearDown(void)
{
    if (s_q.tail != NULL) {
        fclose(s_q.tail);
        s_q.tail = NULL;
    }
    char path[EVENT_QUEUE_DIR_MAX + 16];
    for (unsigned slot = 0; slot < EVENT_QUEUE_FILES_MAX; ++slot) {
        char name[8];
        slot_name(name, sizeof(name), slot);
        file_path(path, sizeof(path), name);
        remove(path);
    }
    file_path(path, sizeof(path), "ack");
    remove(path);
#if defined(_WIN32)
    _rmdir(s_dir);
#else
    rmdir(s_dir);
#endif
}

/* ---- Ayudas ----------------------------------------------------------------- */

static event_queue_config_t config(uint16_t files, uint16_t file_bytes)
{
    return (event_queue_config_t){.dir = s_dir, .files = files, .file_bytes = file_bytes};
}

static void open_queue(uint16_t files, uint16_t file_bytes)
{
    const event_queue_config_t cfg = config(files, file_bytes);
    TEST_ASSERT_TRUE(event_queue_open(&s_q, &cfg));
}

/* Un evento de 100 caracteres que lleva su seq adentro, para comprobar que no se mezclan. */
static const char *payload(uint32_t seq)
{
    static char buf[128];
    snprintf(buf, sizeof(buf), "{\"v\":1,\"seq\":%08lu,\"type\":\"count_changed\",\"count\":1,\"prev\":0,\"pad\":\"%s\"}",
             (unsigned long)seq, "xxxxxxxxxxxxxxxxxxxxxxxxxxx");
    TEST_ASSERT_EQUAL_size_t(100, strlen(buf));
    return buf;
}

static void push_range(uint32_t first, uint32_t last)
{
    for (uint32_t seq = first; seq <= last; ++seq) {
        TEST_ASSERT_TRUE(event_queue_push(&s_q, seq, payload(seq)));
    }
}

/* Saca los eventos de @p first a @p last, comprobando que salen en orden y sin cambios. */
static void pop_range(uint32_t first, uint32_t last)
{
    for (uint32_t seq = first; seq <= last; ++seq) {
        event_queue_record_t r;
        TEST_ASSERT_TRUE(event_queue_peek(&s_q, 0, &r));
        TEST_ASSERT_EQUAL_UINT32(seq, r.seq);
        TEST_ASSERT_EQUAL_STRING(payload(seq), r.payload);
        TEST_ASSERT_EQUAL_UINT16(strlen(r.payload), r.len);
        TEST_ASSERT_TRUE(event_queue_pop(&s_q, seq));
    }
}

/* Un corte de luz: el archivo abierto queda como está, sin guardar "ack". */
static void power_cut(void)
{
    if (s_q.tail != NULL) {
        fclose(s_q.tail);
        s_q.tail = NULL;
    }
}

static uint32_t peek_seq(size_t index)
{
    event_queue_record_t r;
    TEST_ASSERT_TRUE(event_queue_peek(&s_q, index, &r));
    return r.seq;
}

/* ---- Tests ------------------------------------------------------------------- */

static void test_crc32_is_the_zlib_one(void)
{
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, event_queue_crc32(0, "123456789", 9));
    /* Se puede calcular por partes. */
    TEST_ASSERT_EQUAL_HEX32(0xCBF43926u, event_queue_crc32(event_queue_crc32(0, "1234", 4), "56789", 5));
}

static void test_rejects_bad_config(void)
{
    event_queue_config_t cfg = config(1, NODE_FILE);
    TEST_ASSERT_FALSE(event_queue_open(&s_q, &cfg));
    cfg = config(EVENT_QUEUE_FILES_MAX + 1, NODE_FILE);
    TEST_ASSERT_FALSE(event_queue_open(&s_q, &cfg));
    cfg = config(4, EVENT_QUEUE_RECORD_OVERHEAD + EVENT_QUEUE_PAYLOAD_MAX - 1);
    TEST_ASSERT_FALSE(event_queue_open(&s_q, &cfg));
    cfg = config(4, EVENT_QUEUE_FILE_BYTES_MAX + 1);
    TEST_ASSERT_FALSE(event_queue_open(&s_q, &cfg));
    cfg = (event_queue_config_t){.dir = NULL, .files = 4, .file_bytes = NODE_FILE};
    TEST_ASSERT_FALSE(event_queue_open(&s_q, &cfg));
    char long_dir[EVENT_QUEUE_DIR_MAX + 1];
    memset(long_dir, 'a', sizeof(long_dir) - 1);
    long_dir[sizeof(long_dir) - 1] = '\0';
    cfg = (event_queue_config_t){.dir = long_dir, .files = 4, .file_bytes = NODE_FILE};
    TEST_ASSERT_FALSE(event_queue_open(&s_q, &cfg));
}

static void test_empty_queue(void)
{
    open_queue(4, NODE_FILE);
    event_queue_record_t r;
    uint32_t last;
    TEST_ASSERT_EQUAL_UINT32(0, event_queue_len(&s_q));
    TEST_ASSERT_FALSE(event_queue_peek(&s_q, 0, &r));
    TEST_ASSERT_FALSE(event_queue_pop(&s_q, 0));
    TEST_ASSERT_FALSE(event_queue_last_seq(&s_q, &last));
    TEST_ASSERT_TRUE(event_queue_save(&s_q)); /* no hay nada que guardar */
    TEST_ASSERT_FALSE(file_exists("ack"));
    TEST_ASSERT_EQUAL_UINT(0, files_on_disk());
}

static void test_push_peek_pop_in_order(void)
{
    open_queue(4, NODE_FILE);
    push_range(1, 5);
    TEST_ASSERT_EQUAL_UINT32(5, event_queue_len(&s_q));
    for (size_t i = 0; i < 5; ++i) {
        TEST_ASSERT_EQUAL_UINT32(i + 1, peek_seq(i));
    }
    event_queue_record_t r;
    TEST_ASSERT_FALSE(event_queue_peek(&s_q, 5, &r));
    /* Solo sale el más viejo. */
    TEST_ASSERT_FALSE(event_queue_pop(&s_q, 2));
    TEST_ASSERT_EQUAL_UINT32(5, event_queue_len(&s_q));
    pop_range(1, 1);
    TEST_ASSERT_EQUAL_UINT32(2, peek_seq(0));
    TEST_ASSERT_EQUAL_UINT32(4, event_queue_len(&s_q));
    uint32_t last;
    TEST_ASSERT_TRUE(event_queue_last_seq(&s_q, &last));
    TEST_ASSERT_EQUAL_UINT32(5, last);
}

static void test_rejects_old_seq_and_bad_payloads(void)
{
    open_queue(4, NODE_FILE);
    TEST_ASSERT_TRUE(event_queue_push(&s_q, 10, payload(10)));
    TEST_ASSERT_FALSE(event_queue_push(&s_q, 10, payload(10)));
    TEST_ASSERT_FALSE(event_queue_push(&s_q, 9, payload(9)));
    TEST_ASSERT_FALSE(event_queue_push(&s_q, 11, ""));
    TEST_ASSERT_FALSE(event_queue_push(&s_q, 12, NULL));
    static char big[EVENT_QUEUE_PAYLOAD_MAX + 2];
    memset(big, 'x', EVENT_QUEUE_PAYLOAD_MAX + 1);
    TEST_ASSERT_FALSE(event_queue_push(&s_q, 13, big));
    big[EVENT_QUEUE_PAYLOAD_MAX] = '\0';
    TEST_ASSERT_TRUE(event_queue_push(&s_q, 14, big));

    event_queue_stats_t st;
    event_queue_get_stats(&s_q, &st);
    TEST_ASSERT_EQUAL_UINT32(5, st.dropped);
    TEST_ASSERT_EQUAL_UINT32(2, st.len);
    TEST_ASSERT_EQUAL_UINT32(14, peek_seq(1));
}

static void test_power_cut_resends_what_was_not_saved(void)
{
    open_queue(4, NODE_FILE);
    push_range(1, 3);
    pop_range(1, 1);
    power_cut();

    open_queue(4, NODE_FILE);
    /* El 1 se confirmó pero no se guardó: vuelve a salir y el servidor lo descarta por seq. */
    event_queue_stats_t st;
    event_queue_get_stats(&s_q, &st);
    TEST_ASSERT_EQUAL_UINT32(3, st.recovered);
    pop_range(1, 3);
    TEST_ASSERT_EQUAL_UINT32(0, event_queue_len(&s_q));
}

static void test_save_skips_what_was_confirmed(void)
{
    open_queue(4, NODE_FILE);
    push_range(1, 3);
    pop_range(1, 1);
    TEST_ASSERT_TRUE(event_queue_save(&s_q));
    power_cut();

    open_queue(4, NODE_FILE);
    TEST_ASSERT_EQUAL_UINT32(2, event_queue_len(&s_q));
    pop_range(2, 3);
}

static void test_restart_keeps_pending_and_new_events_go_after(void)
{
    open_queue(4, NODE_FILE);
    push_range(1, 4);
    pop_range(1, 2);
    event_queue_close(&s_q);

    open_queue(4, NODE_FILE);
    TEST_ASSERT_EQUAL_UINT32(2, event_queue_len(&s_q));
    push_range(5, 6);
    TEST_ASSERT_EQUAL_UINT32(4, event_queue_len(&s_q));
    /* Los nuevos van en otro archivo: peek llega hasta el final del más viejo. */
    TEST_ASSERT_EQUAL_UINT32(3, peek_seq(0));
    TEST_ASSERT_EQUAL_UINT32(4, peek_seq(1));
    event_queue_record_t r;
    TEST_ASSERT_FALSE(event_queue_peek(&s_q, 2, &r));
    pop_range(3, 6);
    TEST_ASSERT_EQUAL_UINT32(0, event_queue_len(&s_q));
}

static void test_order_across_many_files(void)
{
    open_queue(8, SMALL_FILE);
    push_range(1, 6 * PER_SMALL_FILE);
    event_queue_stats_t st;
    event_queue_get_stats(&s_q, &st);
    TEST_ASSERT_EQUAL_UINT32(6, st.files);
    TEST_ASSERT_EQUAL_UINT32(0, st.dropped);
    TEST_ASSERT_EQUAL_UINT(6, files_on_disk());
    pop_range(1, 6 * PER_SMALL_FILE);
    /* Los archivos confirmados se borran; queda el abierto. */
    TEST_ASSERT_EQUAL_UINT(1, files_on_disk());
    TEST_ASSERT_EQUAL_UINT32(0, event_queue_len(&s_q));
}

static void test_full_queue_drops_the_oldest_file(void)
{
    open_queue(3, SMALL_FILE);
    push_range(1, 3 * PER_SMALL_FILE);
    pop_range(1, 2);
    /* No hay lugar para un cuarto archivo: se descarta el primero, con los 3 que le faltaban. */
    push_range(3 * PER_SMALL_FILE + 1, 4 * PER_SMALL_FILE);
    event_queue_stats_t st;
    event_queue_get_stats(&s_q, &st);
    TEST_ASSERT_EQUAL_UINT32(3, st.dropped);
    TEST_ASSERT_EQUAL_UINT32(3 * PER_SMALL_FILE, st.len);
    TEST_ASSERT_EQUAL_UINT(3, files_on_disk());
    pop_range(PER_SMALL_FILE + 1, 4 * PER_SMALL_FILE);
}

static void test_ring_wraps_and_keeps_order_after_restart(void)
{
    open_queue(3, SMALL_FILE);
    push_range(1, 2 * PER_SMALL_FILE); /* q00 y q01 */
    pop_range(1, PER_SMALL_FILE);      /* se borra q00 */
    event_queue_close(&s_q);

    open_queue(3, SMALL_FILE);
    push_range(2 * PER_SMALL_FILE + 1, 4 * PER_SMALL_FILE); /* q02 y, dando la vuelta, q00 */
    TEST_ASSERT_TRUE(file_exists("q00"));
    TEST_ASSERT_TRUE(file_exists("q02"));
    power_cut();

    /* Al abrir se ordenan por seq, no por nombre. */
    open_queue(3, SMALL_FILE);
    TEST_ASSERT_EQUAL_UINT32(3 * PER_SMALL_FILE, event_queue_len(&s_q));
    pop_range(PER_SMALL_FILE + 1, 4 * PER_SMALL_FILE);
}

static void test_torn_last_record_is_ignored(void)
{
    open_queue(4, NODE_FILE);
    push_range(1, 3);
    power_cut();
    /* El corte llegó en plena escritura del 4: quedó la mitad. */
    uint8_t buf[NODE_FILE];
    const size_t n = read_whole("q00", buf, sizeof(buf));
    const size_t rec = n / 3;
    write_file("q00", buf + rec, rec / 2, "ab");

    open_queue(4, NODE_FILE);
    TEST_ASSERT_EQUAL_UINT32(3, event_queue_len(&s_q));
    push_range(4, 5);
    pop_range(1, 5);
}

static void test_truncated_file_keeps_the_whole_records(void)
{
    open_queue(4, NODE_FILE);
    push_range(1, 3);
    power_cut();
    uint8_t buf[NODE_FILE];
    const size_t n = read_whole("q00", buf, sizeof(buf));
    write_file("q00", buf, n - 5, "wb");

    open_queue(4, NODE_FILE);
    TEST_ASSERT_EQUAL_UINT32(2, event_queue_len(&s_q));
    pop_range(1, 2);
}

static void test_corrupted_record_stops_the_file_there(void)
{
    open_queue(4, NODE_FILE);
    push_range(1, 3);
    power_cut();
    uint8_t buf[NODE_FILE];
    const size_t n = read_whole("q00", buf, sizeof(buf));
    buf[n / 3 + 20] ^= 0x01; /* un bit del texto del segundo */
    write_file("q00", buf, n, "wb");

    open_queue(4, NODE_FILE);
    TEST_ASSERT_EQUAL_UINT32(1, event_queue_len(&s_q));
    pop_range(1, 1);
}

static void test_broken_and_empty_files_are_removed(void)
{
    const char junk[] = "esto no es un registro de la cola";
    write_file("q05", junk, sizeof(junk), "wb");
    write_file("q06", junk, 0, "wb");

    open_queue(8, NODE_FILE);
    TEST_ASSERT_EQUAL_UINT32(0, event_queue_len(&s_q));
    TEST_ASSERT_EQUAL_UINT(0, files_on_disk());
    push_range(1, 2);
    pop_range(1, 2);
}

static void test_corrupted_ack_resends_everything(void)
{
    open_queue(4, NODE_FILE);
    push_range(1, 3);
    pop_range(1, 2);
    TEST_ASSERT_TRUE(event_queue_save(&s_q));
    power_cut();
    uint8_t ack[8];
    TEST_ASSERT_EQUAL_size_t(8, read_whole("ack", ack, sizeof(ack)));
    ack[0] ^= 0xFF;
    write_file("ack", ack, sizeof(ack), "wb");

    open_queue(4, NODE_FILE);
    TEST_ASSERT_EQUAL_UINT32(3, event_queue_len(&s_q));
    pop_range(1, 3);
}

static void test_last_seq_survives_when_everything_was_confirmed(void)
{
    open_queue(4, SMALL_FILE);
    push_range(1, 2 * PER_SMALL_FILE + 2);
    pop_range(1, 2 * PER_SMALL_FILE + 2);
    event_queue_close(&s_q);

    open_queue(4, SMALL_FILE);
    /* No queda ningún archivo, pero "ack" tiene el último. */
    TEST_ASSERT_EQUAL_UINT(0, files_on_disk());
    uint32_t last = 0;
    TEST_ASSERT_TRUE(event_queue_last_seq(&s_q, &last));
    TEST_ASSERT_EQUAL_UINT32(2 * PER_SMALL_FILE + 2, last);
    TEST_ASSERT_FALSE(event_queue_push(&s_q, last, payload(last)));
    TEST_ASSERT_TRUE(event_queue_push(&s_q, last + 1, payload(last + 1)));
}

static void test_last_seq_after_power_cut_comes_from_the_files(void)
{
    open_queue(4, SMALL_FILE);
    push_range(1, 7);
    power_cut();

    open_queue(4, SMALL_FILE);
    uint32_t last = 0;
    TEST_ASSERT_TRUE(event_queue_last_seq(&s_q, &last));
    TEST_ASSERT_EQUAL_UINT32(7, last);
}

/*
 * Lo que pide la fase 4: el broker no está por un rato largo, el nodo sigue
 * generando eventos y en el medio se reinicia. Al volver salen todos, en orden.
 */
static void test_long_outage_with_a_restart_loses_nothing(void)
{
    open_queue(NODE_FILES, NODE_FILE);
    push_range(1, 800);
    power_cut();
    open_queue(NODE_FILES, NODE_FILE);
    push_range(801, 1500);

    event_queue_stats_t st;
    event_queue_get_stats(&s_q, &st);
    TEST_ASSERT_EQUAL_UINT32(800, st.recovered);
    TEST_ASSERT_EQUAL_UINT32(1500, st.len);
    TEST_ASSERT_EQUAL_UINT32(0, st.dropped);
    TEST_ASSERT_EQUAL_UINT32(0, st.write_errors);

    /* Se publican de a 8 sin esperar la confirmación, como en el nodo. */
    uint32_t next = 1;
    while (event_queue_len(&s_q) > 0) {
        uint32_t window[8];
        size_t n = 0;
        event_queue_record_t r;
        while (n < 8 && event_queue_peek(&s_q, n, &r)) {
            window[n++] = r.seq;
        }
        TEST_ASSERT_TRUE(n > 0);
        for (size_t i = 0; i < n; ++i) {
            TEST_ASSERT_EQUAL_UINT32(next, window[i]);
            TEST_ASSERT_TRUE(event_queue_pop(&s_q, window[i]));
            ++next;
        }
    }
    TEST_ASSERT_EQUAL_UINT32(1501, next);
    TEST_ASSERT_EQUAL_UINT(1, files_on_disk());
}

static void test_capacity_of_the_node_config(void)
{
    /* Cuántos eventos de 100 caracteres entran antes de descartar: lo que dice el ADR 0005. */
    open_queue(NODE_FILES, NODE_FILE);
    uint32_t seq = 0;
    event_queue_stats_t st;
    do {
        ++seq;
        TEST_ASSERT_TRUE(event_queue_push(&s_q, seq, payload(seq)));
        event_queue_get_stats(&s_q, &st);
    } while (st.dropped == 0 && seq < 3000);
    TEST_ASSERT_TRUE_MESSAGE(st.dropped > 0, "la cola llena tiene que descartar");
    const uint32_t capacity = seq - 1;
    TEST_ASSERT_EQUAL_UINT32(NODE_FILES * (NODE_FILE / (100 + EVENT_QUEUE_RECORD_OVERHEAD)), capacity);
    printf("capacidad: %lu eventos de 100 caracteres\n", (unsigned long)capacity);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_crc32_is_the_zlib_one);
    RUN_TEST(test_rejects_bad_config);
    RUN_TEST(test_empty_queue);
    RUN_TEST(test_push_peek_pop_in_order);
    RUN_TEST(test_rejects_old_seq_and_bad_payloads);
    RUN_TEST(test_power_cut_resends_what_was_not_saved);
    RUN_TEST(test_save_skips_what_was_confirmed);
    RUN_TEST(test_restart_keeps_pending_and_new_events_go_after);
    RUN_TEST(test_order_across_many_files);
    RUN_TEST(test_full_queue_drops_the_oldest_file);
    RUN_TEST(test_ring_wraps_and_keeps_order_after_restart);
    RUN_TEST(test_torn_last_record_is_ignored);
    RUN_TEST(test_truncated_file_keeps_the_whole_records);
    RUN_TEST(test_corrupted_record_stops_the_file_there);
    RUN_TEST(test_broken_and_empty_files_are_removed);
    RUN_TEST(test_corrupted_ack_resends_everything);
    RUN_TEST(test_last_seq_survives_when_everything_was_confirmed);
    RUN_TEST(test_last_seq_after_power_cut_comes_from_the_files);
    RUN_TEST(test_long_outage_with_a_restart_loses_nothing);
    RUN_TEST(test_capacity_of_the_node_config);
    return UNITY_END();
}
