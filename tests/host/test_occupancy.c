#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ld2450.h"
#include "occupancy.h"
#include "unity.h"

/* Período de las tramas del radar, como en el simulador. */
#define FRAME_MS 100

/* --- Ayudantes ------------------------------------------------------------- */

typedef struct {
    int16_t x, y;
} pt_t;

static occupancy_config_t cfg;
static occupancy_t occ;
static occupancy_result_t res;
static int64_t now;

#define MAX_LOG 64
static occupancy_event_t ev_log[MAX_LOG];
static int64_t ev_ms[MAX_LOG];
static size_t n_ev;

void setUp(void)
{
    occupancy_default_config(&cfg);
    now = 0;
    n_ev = 0;
}

void tearDown(void) {}

static void start(void)
{
    TEST_ASSERT_TRUE(occupancy_init(&occ, &cfg));
}

static ld2450_report_t make_report(const pt_t *pts, size_t n, int16_t speed)
{
    ld2450_report_t r;
    memset(&r, 0, sizeof(r));
    for (size_t i = 0; i < n; ++i) {
        r.targets[i] = (ld2450_target_t){.x_mm = pts[i].x, .y_mm = pts[i].y, .speed_cm_s = speed, .resolution_mm = 360};
        r.present_mask |= (uint8_t)(1u << i);
    }
    r.count = (uint8_t)n;
    return r;
}

/* Una trama con estos objetivos en el instante actual; después avanza el reloj un período. */
static void step(const pt_t *pts, size_t n)
{
    const ld2450_report_t r = make_report(pts, n, 0);
    occupancy_update(&occ, &r, now, &res);
    for (uint8_t i = 0; i < res.n_events && n_ev < MAX_LOG; ++i) {
        ev_log[n_ev] = res.events[i];
        ev_ms[n_ev++] = now;
    }
    now += FRAME_MS;
}

static void step_one(int16_t x, int16_t y, int frames)
{
    const pt_t p = {x, y};
    for (int i = 0; i < frames; ++i) {
        step(&p, 1);
    }
}

static void step_empty(int frames)
{
    for (int i = 0; i < frames; ++i) {
        step(NULL, 0);
    }
}

static void assert_count_event(size_t i, int64_t at_ms, uint8_t count, uint8_t prev)
{
    TEST_ASSERT_TRUE_MESSAGE(i < n_ev, "falta un evento");
    TEST_ASSERT_EQUAL_INT(OCCUPANCY_EVENT_COUNT, ev_log[i].type);
    TEST_ASSERT_EQUAL_INT64(at_ms, ev_ms[i]);
    TEST_ASSERT_EQUAL_UINT8(count, ev_log[i].count);
    TEST_ASSERT_EQUAL_UINT8(prev, ev_log[i].prev);
}

static occupancy_stats_t stats(void)
{
    occupancy_stats_t s;
    occupancy_get_stats(&occ, &s);
    return s;
}

/* --- Confirmación y espera ------------------------------------------------- */

static void test_empty_room_has_no_events(void)
{
    start();
    step_empty(100);
    TEST_ASSERT_EQUAL_size_t(0, n_ev);
    TEST_ASSERT_EQUAL_UINT8(0, occupancy_count(&occ));
    TEST_ASSERT_EQUAL_UINT32(100, stats().frames);
}

static void test_new_target_is_counted_after_confirm_and_settle(void)
{
    start();
    for (int i = 0; i < 20; ++i) {
        step_one(0, 2000, 1);
        /* Se cuenta en la trama del segundo 1; el evento sale 300 ms después. */
        TEST_ASSERT_EQUAL_HEX8(now - FRAME_MS >= 1000 ? 0x01 : 0x00, res.counted_mask);
    }
    TEST_ASSERT_EQUAL_size_t(1, n_ev);
    assert_count_event(0, 1300, 1, 0);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_confirmed);
}

static void test_single_frame_blip_is_never_counted(void)
{
    start();
    step_one(1500, 4200, 1);
    step_empty(30);
    TEST_ASSERT_EQUAL_size_t(0, n_ev);
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_started);
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_dropped);
    TEST_ASSERT_EQUAL_UINT32(0, stats().tracks_confirmed);
}

static void test_short_gaps_while_confirming_are_tolerated(void)
{
    start();
    for (int i = 0; i < 8; ++i) {
        step_one(0, 2000, 2);
        step_empty(2); /* 300 ms sin verlo: menos que gap_ms */
    }
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_started);
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_confirmed);
}

static void test_long_gap_while_confirming_starts_over(void)
{
    start();
    step_one(0, 2000, 8);
    step_empty(6); /* 700 ms: más que gap_ms */
    step_one(0, 2000, 8);
    TEST_ASSERT_EQUAL_UINT32(2, stats().tracks_started);
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_dropped);
    TEST_ASSERT_EQUAL_UINT32(0, stats().tracks_confirmed);
    TEST_ASSERT_EQUAL_size_t(0, n_ev);
}

static void test_counted_person_survives_a_short_loss(void)
{
    start();
    step_one(0, 2000, 20);
    step_empty(20); /* 2 s: menos que hold_ms */
    step_one(100, 2050, 10);
    TEST_ASSERT_EQUAL_size_t(1, n_ev);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_started);
}

static void test_person_who_leaves_is_uncounted_after_hold(void)
{
    start();
    step_one(0, 2000, 20); /* la última vez se lo ve en 1900 ms */
    step_empty(40);
    TEST_ASSERT_EQUAL_size_t(2, n_ev);
    /* Deja de contarse a más de 2500 ms de la última vez (4500) y el evento sale 300 ms después. */
    assert_count_event(1, 4800, 0, 1);
}

static void test_walking_person_is_a_single_track(void)
{
    start();
    for (int16_t x = -2000; x <= 2000; x += 120) {
        step_one(x, 3000, 1);
    }
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_started);
    TEST_ASSERT_EQUAL_size_t(1, n_ev);
}

static void test_reappearing_nearby_is_the_same_person(void)
{
    start();
    step_one(0, 2000, 20);
    step_empty(10);
    /* Caminó 1,2 m sin que el radar lo vea: la ventana creció con el tiempo y lo vuelve a tomar. */
    step_one(1200, 2000, 20);
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_started);
    TEST_ASSERT_EQUAL_size_t(1, n_ev);
}

static void test_new_target_far_away_takes_over_a_lost_person(void)
{
    start();
    step_one(-2000, 2000, 20);
    step_empty(3);
    /* Se pierde una persona y aparece otro objetivo lejos: no se cuentan dos. */
    step_one(2500, 5000, 30);
    TEST_ASSERT_EQUAL_UINT32(2, stats().tracks_started);
    TEST_ASSERT_EQUAL_UINT32(1, stats().handovers);
    TEST_ASSERT_EQUAL_size_t(1, n_ev);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
}

static void test_two_people_are_counted_as_two(void)
{
    start();
    const pt_t both[] = {{-1000, 2000}, {1000, 3000}};
    for (int i = 0; i < 20; ++i) {
        step(both, 2);
    }
    TEST_ASSERT_EQUAL_size_t(1, n_ev);
    assert_count_event(0, 1300, 2, 0);
    TEST_ASSERT_EQUAL_HEX8(0x03, res.counted_mask);
}

static void test_settle_hides_a_quick_flicker(void)
{
    cfg.confirm_ms = 0;
    cfg.hold_ms = 0;
    start();
    step_one(0, 2000, 10);
    step_empty(1); /* 0 durante 100 ms: menos que settle_ms */
    step_one(0, 2000, 10);
    TEST_ASSERT_EQUAL_size_t(1, n_ev);
    assert_count_event(0, 300, 1, 0);
}

static void test_count_only_moves_with_frames(void)
{
    start();
    step_one(0, 2000, 20);
    now += 60000; /* el radar se calló un minuto */
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
}

/* --- Filtros --------------------------------------------------------------- */

static void test_impossible_targets_are_rejected(void)
{
    start();
    const pt_t bad[] = {
        {0, -8192}, /* un bit cambiado en el signo de y */
        {0, 0},     /* sobre el radar */
        {0, 7000},  /* fuera de alcance */
    };
    const pt_t wide[] = {
        {5000, 1000}, /* a 79°: fuera del ángulo */
    };
    for (int i = 0; i < 20; ++i) {
        step(bad, 3);
        step(wide, 1);
    }
    const ld2450_report_t fast = make_report((const pt_t[]){{0, 2000}}, 1, 3000);
    occupancy_update(&occ, &fast, now, &res);
    TEST_ASSERT_EQUAL_UINT32(20 * 4 + 1, stats().rejected);
    TEST_ASSERT_EQUAL_UINT32(0, stats().tracks_started);
}

static void test_fov_limit_can_be_turned_off(void)
{
    cfg.half_fov_deg = 90;
    start();
    step_one(5000, 1000, 20);
    TEST_ASSERT_EQUAL_UINT32(0, stats().rejected);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
}

static void test_exclude_zone_hides_a_reflection(void)
{
    TEST_ASSERT_TRUE(occupancy_parse_zones("exclude=1300,4000,1700,4400", &cfg));
    start();
    const pt_t frame[] = {{1500, 4200}, {0, 2000}};
    for (int i = 0; i < 30; ++i) {
        step(frame, 2);
    }
    TEST_ASSERT_EQUAL_UINT32(30, stats().excluded);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
    TEST_ASSERT_EQUAL_HEX8(0x02, res.counted_mask);
    /* Lo que no se sigue sale con la posición del radar. */
    TEST_ASSERT_EQUAL_INT16(1500, res.x_mm[0]);
    TEST_ASSERT_EQUAL_INT16(4200, res.y_mm[0]);
}

/* --- Posición que se muestra ---------------------------------------------- */

/* Un objetivo en (x, y) que tiembla ±jitter mm en x de una trama a otra, como una persona quieta. */
static void step_jitter(int16_t x, int16_t y, int16_t jitter, int frames)
{
    for (int i = 0; i < frames; ++i) {
        step_one((int16_t)(i % 2 ? x + jitter : x - jitter), y, 1);
    }
}

static void test_shown_position_stays_still_while_seated(void)
{
    start();
    step_jitter(0, 2000, 60, 20);
    const int16_t seated = res.x_mm[0];
    TEST_ASSERT_EQUAL_INT16(2000, res.y_mm[0]);
    /* El radar mueve el punto 12 cm de una trama a otra: el que se muestra no se mueve. */
    step_jitter(0, 2000, 60, 20);
    TEST_ASSERT_EQUAL_INT16(seated, res.x_mm[0]);
    /* Mueve un brazo medio segundo: el radar corre el punto 30 cm y el que se muestra, menos de 10. */
    for (int i = 0; i < 5; ++i) {
        step_one((int16_t)(i % 2 ? 310 : 190), 2000, 1);
        TEST_ASSERT_INT_WITHIN(100, seated, res.x_mm[0]);
    }
    step_jitter(0, 2000, 60, 20);
    TEST_ASSERT_INT_WITHIN(100, seated, res.x_mm[0]);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
}

static void test_shown_position_follows_a_walking_person(void)
{
    start();
    for (int16_t x = -2000; x <= 1000; x = (int16_t)(x + 100)) { /* 1 m/s */
        step_one(x, 3000, 1);
    }
    /* Caminando, el punto va atrás: el suavizado más la zona muerta. */
    TEST_ASSERT_INT_WITHIN(250, 500, res.x_mm[0]);
    TEST_ASSERT_EQUAL_INT16(3000, res.y_mm[0]);
    /* Cuando se para, queda a still_mm de donde la ve el radar. */
    step_one(1000, 3000, 20);
    TEST_ASSERT_INT_WITHIN(2, 1000 - 200, res.x_mm[0]);
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_started);
}

static void test_smoothing_can_be_turned_off(void)
{
    cfg.smooth_ms = 0;
    cfg.still_mm = 0;
    start();
    step_jitter(0, 2000, 60, 20);
    TEST_ASSERT_EQUAL_INT16(60, res.x_mm[0]);
    step_one(-75, 2010, 1);
    TEST_ASSERT_EQUAL_INT16(-75, res.x_mm[0]);
    TEST_ASSERT_EQUAL_INT16(2010, res.y_mm[0]);
}

/* --- Objetivos trabados ---------------------------------------------------- */

static void test_frozen_target_is_ignored_and_uncounted(void)
{
    start();
    step_jitter(0, 2000, 30, 20);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
    /* El radar se traba: repite el mismo objetivo 6 s (desde 2000 ms). A los 3 s se ignora, la persona deja de verse
     * en 4900 ms, se vence 2500 ms después y el evento sale 300 ms más tarde. */
    step_one(0, 2000, 60);
    TEST_ASSERT_EQUAL_size_t(2, n_ev);
    assert_count_event(1, 7800, 0, 1);
    TEST_ASSERT_EQUAL_UINT32(30, stats().frozen);
    TEST_ASSERT_EQUAL_UINT32(1, stats().tracks_started);
    TEST_ASSERT_EQUAL_HEX8(0x00, res.counted_mask);
    TEST_ASSERT_EQUAL_INT16(0, res.x_mm[0]);
    /* Si vuelve a moverse, es alguien de verdad: se cuenta otra vez. */
    step_jitter(0, 2000, 30, 20);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
    TEST_ASSERT_EQUAL_UINT32(2, stats().tracks_started);
}

static void test_frozen_target_is_found_in_any_slot(void)
{
    start();
    const pt_t stuck = {1500, 3000};
    for (int i = 0; i < 90; ++i) {
        /* Una persona que se mueve y un objetivo trabado que cambia de lugar en el reporte en cada trama. */
        const pt_t person = {(int16_t)(i % 2 ? -1000 : -1010), 2000};
        const pt_t frame[2] = {i % 2 ? person : stuck, i % 2 ? stuck : person};
        step(frame, 2);
    }
    TEST_ASSERT_EQUAL_UINT32(60, stats().frozen);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
}

static void test_still_person_is_never_frozen(void)
{
    start();
    step_jitter(0, 2000, 1, 100); /* 10 s quieta, moviéndose 2 mm de una trama a otra */
    TEST_ASSERT_EQUAL_UINT32(0, stats().frozen);
    TEST_ASSERT_EQUAL_size_t(1, n_ev);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
}

static void test_frozen_filter_can_be_turned_off(void)
{
    cfg.freeze_ms = 0;
    start();
    step_one(0, 2000, 100);
    TEST_ASSERT_EQUAL_UINT32(0, stats().frozen);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
}

/* --- Áreas y línea de paso ------------------------------------------------- */

static void test_area_counts_people_inside_with_hysteresis(void)
{
    TEST_ASSERT_TRUE(occupancy_parse_zones("area:cama=-1000,500,1000,2500", &cfg));
    start();
    step_one(0, 2000, 20); /* adentro */
    TEST_ASSERT_EQUAL_size_t(2, n_ev);
    TEST_ASSERT_EQUAL_INT(OCCUPANCY_EVENT_ZONE, ev_log[1].type);
    TEST_ASSERT_EQUAL_UINT8(0, ev_log[1].zone);
    TEST_ASSERT_EQUAL_UINT8(1, ev_log[1].count);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_zone_count(&occ, 0));

    step_one(0, 2650, 10); /* 150 mm afuera: dentro del margen, sigue adentro */
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_zone_count(&occ, 0));
    step_one(0, 2800, 10); /* 300 mm afuera: sale */
    TEST_ASSERT_EQUAL_UINT8(0, occupancy_zone_count(&occ, 0));
    TEST_ASSERT_EQUAL_size_t(3, n_ev);
    TEST_ASSERT_EQUAL_UINT8(0, ev_log[2].count);
    TEST_ASSERT_EQUAL_UINT8(1, ev_log[2].prev);
    TEST_ASSERT_EQUAL_UINT8(1, occupancy_count(&occ));
}

/* Camina en línea recta de a 100 mm por trama, sin pasarse de @p to. */
static void walk_y(int16_t x, int16_t from, int16_t to)
{
    const int dy = from < to ? 100 : -100;
    for (int y = from; dy > 0 ? y <= to : y >= to; y += dy) {
        step_one(x, (int16_t)y, 1);
    }
}

static size_t count_line_events(bool inward)
{
    size_t n = 0;
    for (size_t i = 0; i < n_ev; ++i) {
        n += ev_log[i].type == OCCUPANCY_EVENT_LINE && ev_log[i].inward == inward;
    }
    return n;
}

static void test_line_counts_entries_and_exits(void)
{
    /* Mirando de (-800, 3000) a (800, 3000), la derecha es el lado del radar: acercarse es entrar. */
    TEST_ASSERT_TRUE(occupancy_parse_zones("line=-800,3000,800,3000", &cfg));
    start();
    step_one(0, 4500, 15); /* se confirma lejos de la línea */
    walk_y(0, 4500, 1500);
    TEST_ASSERT_EQUAL_size_t(1, count_line_events(true));
    walk_y(0, 1500, 4500);
    TEST_ASSERT_EQUAL_size_t(1, count_line_events(false));
    TEST_ASSERT_EQUAL_UINT32(1, stats().line_in);
    TEST_ASSERT_EQUAL_UINT32(1, stats().line_out);
}

static void test_line_ignores_jitter_and_walking_around_it(void)
{
    TEST_ASSERT_TRUE(occupancy_parse_zones("line=-800,3000,800,3000", &cfg));
    start();
    step_one(0, 3300, 15);
    for (int i = 0; i < 20; ++i) { /* parado sobre la línea, moviéndose menos que el margen */
        step_one(0, 3150, 1);
        step_one(0, 2850, 1);
    }
    walk_y(0, 2850, 4500);
    /* Rodea la punta del segmento: pasa del otro lado por x = 1500. */
    for (int16_t x = 0; x <= 1500; x = (int16_t)(x + 100)) {
        step_one(x, 4500, 1);
    }
    walk_y(1500, 4500, 1500);
    for (int16_t x = 1500; x >= 0; x = (int16_t)(x - 100)) {
        step_one(x, 1500, 1);
    }
    TEST_ASSERT_EQUAL_size_t(0, count_line_events(true) + count_line_events(false));
}

static void test_line_only_counts_confirmed_people(void)
{
    TEST_ASSERT_TRUE(occupancy_parse_zones("line=-800,3000,800,3000", &cfg));
    start();
    walk_y(0, 3600, 2400); /* cruza en menos de un segundo, antes de confirmarse */
    TEST_ASSERT_EQUAL_size_t(0, count_line_events(true));
}

/* --- Configuración --------------------------------------------------------- */

static void test_parse_zones_reads_every_kind(void)
{
    TEST_ASSERT_TRUE(occupancy_parse_zones(
        " exclude = 1700,4400,1300,4000 ; area:cama=-1000,500,1000,2500;line=-800,3000,800,3000 ", &cfg));
    TEST_ASSERT_EQUAL_UINT8(2, cfg.n_zones);
    const occupancy_zone_t *z = &cfg.zones[0];
    TEST_ASSERT_EQUAL_INT(OCCUPANCY_ZONE_EXCLUDE, z->kind);
    /* Las esquinas se pueden dar en cualquier orden. */
    TEST_ASSERT_EQUAL_INT16(1300, z->x_min_mm);
    TEST_ASSERT_EQUAL_INT16(1700, z->x_max_mm);
    TEST_ASSERT_EQUAL_INT16(4000, z->y_min_mm);
    TEST_ASSERT_EQUAL_INT16(4400, z->y_max_mm);
    TEST_ASSERT_EQUAL_INT(OCCUPANCY_ZONE_AREA, cfg.zones[1].kind);
    TEST_ASSERT_EQUAL_STRING("cama", cfg.zones[1].name);
    TEST_ASSERT_EQUAL_INT16(-1000, cfg.zones[1].x_min_mm);
    TEST_ASSERT_TRUE(cfg.line.enabled);
    TEST_ASSERT_EQUAL_INT16(-800, cfg.line.x1_mm);
    TEST_ASSERT_EQUAL_INT16(3000, cfg.line.y2_mm);
    TEST_ASSERT_TRUE(occupancy_init(&occ, &cfg));
}

static void test_parse_zones_empty_text_clears_everything(void)
{
    TEST_ASSERT_TRUE(occupancy_parse_zones("area:a=0,0,1,1;line=0,1,1,1", &cfg));
    TEST_ASSERT_TRUE(occupancy_parse_zones("", &cfg));
    TEST_ASSERT_EQUAL_UINT8(0, cfg.n_zones);
    TEST_ASSERT_FALSE(cfg.line.enabled);
}

static void test_parse_zones_rejects_bad_text(void)
{
    static const char *const bad[] = {
        "exclude",                                  /* sin coordenadas */
        "exclude=1,2,3",                            /* faltan números */
        "exclude=1,2,3,4,5",                        /* sobra uno */
        "exclude=1,2,3,x",                          /* no es un número */
        "exclude=1,2,3,40000",                      /* no entra en 16 bits */
        "area=1,2,3,4",                             /* área sin nombre */
        "area:=1,2,3,4",                            /* nombre vacío */
        "area:nombre-demasiado-largo=1,2,3,4",      /* más de 15 letras */
        "area:con espacio=1,2,3,4",                 /* nombre con espacio */
        "zona=1,2,3,4",                             /* tipo desconocido */
        "exclude=1,2,3,4,",                         /* coma de más */
        "exclude=1,2,3,4 exclude=1,2,3,4",          /* falta el ; */
        "line=0,0,0,0",                             /* línea de largo cero */
        "line=0,1,1,1;line=0,2,1,2",                /* dos líneas */
        "exclude=0,0,1,1;exclude=0,0,1,1;exclude=0,0,1,1;exclude=0,0,1,1;exclude=0,0,1,1", /* 5 zonas */
    };
    TEST_ASSERT_TRUE(occupancy_parse_zones("area:antes=1,2,3,4", &cfg));
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        TEST_ASSERT_FALSE_MESSAGE(occupancy_parse_zones(bad[i], &cfg), bad[i]);
    }
    /* Ante un error la configuración queda como estaba. */
    TEST_ASSERT_EQUAL_UINT8(1, cfg.n_zones);
    TEST_ASSERT_EQUAL_STRING("antes", cfg.zones[0].name);
    TEST_ASSERT_FALSE(occupancy_parse_zones(NULL, &cfg));
    TEST_ASSERT_FALSE(occupancy_parse_zones("", NULL));
}

static void test_init_rejects_bad_configuration(void)
{
    occupancy_config_t c = cfg;
    c.n_zones = OCCUPANCY_MAX_ZONES + 1;
    TEST_ASSERT_FALSE(occupancy_init(&occ, &c));

    c = cfg;
    c.n_zones = 1;
    c.zones[0] = (occupancy_zone_t){.kind = OCCUPANCY_ZONE_AREA, .x_min_mm = 10, .x_max_mm = 0};
    TEST_ASSERT_FALSE(occupancy_init(&occ, &c));

    c = cfg;
    c.line = (occupancy_line_t){.enabled = true, .x1_mm = 5, .y1_mm = 5, .x2_mm = 5, .y2_mm = 5};
    TEST_ASSERT_FALSE(occupancy_init(&occ, &c));

    TEST_ASSERT_FALSE(occupancy_init(NULL, &cfg));
    TEST_ASSERT_FALSE(occupancy_init(&occ, NULL));
}

static void test_null_arguments_are_safe(void)
{
    start();
    const ld2450_report_t r = make_report(NULL, 0, 0);
    occupancy_update(NULL, &r, 0, &res);
    TEST_ASSERT_EQUAL_UINT8(0, res.n_events);
    occupancy_update(&occ, NULL, 0, &res);
    occupancy_update(&occ, &r, 0, NULL);
    TEST_ASSERT_EQUAL_UINT8(0, occupancy_count(NULL));
    TEST_ASSERT_EQUAL_UINT8(0, occupancy_zone_count(&occ, 0));
    occupancy_get_stats(NULL, NULL);
}

/* --- Escenarios grabados del simulador ------------------------------------- */

/*
 * Cada escenario es un .bin con los bytes de la UART y un .truth con una línea por trama: el byte donde termina y
 * cuántas personas hay de verdad (tests/fixtures/occupancy/README.md). La trama i llega en i * 100 ms.
 */

/*
 * Con qué se mide cada escenario:
 * - El conteo tiene que coincidir con alguna de las verdades de los últimos LAG_FRAMES: entrar demora confirm_ms y
 *   salir hold_ms, más settle_ms en los dos casos. Antes de la primera trama la verdad es 0, como el nodo al arrancar.
 * - Un parpadeo es un conteo que va y vuelve en menos de FLICKER_MS hacia un valor que la verdad no tuvo en ese
 *   rato (ni en los LAG_FRAMES anteriores). Si alguien sale y otro entra al toque, el conteo puede bajar y subir
 *   con retraso: eso sigue a la realidad y no es un parpadeo.
 */
#define LAG_FRAMES 30
#define FLICKER_MS 3000
#define MAX_FRAMES 8000

typedef struct {
    int frames;
    int reports;
    int events;
    int truth_changes;
    int mismatches;
    int flickers;
    int max_truth;
    occupancy_event_t first;
    int64_t first_ms;
} scenario_t;

static int truth[MAX_FRAMES];

/* ¿La verdad valió @p value en alguna trama de [from, to]? Antes de la trama 0 vale 0. */
static bool truth_had(int from, int to, int value)
{
    for (int j = from; j <= to; ++j) {
        if ((j < 0 ? 0 : truth[j]) == value) {
            return true;
        }
    }
    return false;
}

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *fp = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(fp, path);
    fseek(fp, 0, SEEK_END);
    const long size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    uint8_t *data = malloc((size_t)size + 1);
    TEST_ASSERT_NOT_NULL(data);
    *len = fread(data, 1, (size_t)size, fp);
    fclose(fp);
    TEST_ASSERT_EQUAL_size_t((size_t)size, *len);
    return data;
}

static scenario_t run_scenario(const char *name)
{
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.bin", OCCUPANCY_FIXTURES_DIR, name);
    size_t len = 0;
    uint8_t *data = read_file(path, &len);
    snprintf(path, sizeof(path), "%s/%s.truth", OCCUPANCY_FIXTURES_DIR, name);
    FILE *truth_fp = fopen(path, "r");
    TEST_ASSERT_NOT_NULL_MESSAGE(truth_fp, path);

    start();
    ld2450_parser_t parser;
    ld2450_parser_init(&parser);
    scenario_t s;
    memset(&s, 0, sizeof(s));
    occupancy_event_t last_ev = {0};
    int last_frame = -1;
    size_t pos = 0;
    unsigned long end = 0;
    int people = 0;
    while (fscanf(truth_fp, "%lu %d", &end, &people) == 2) {
        TEST_ASSERT_TRUE(s.frames < MAX_FRAMES && end >= pos && end <= len);
        const int64_t t_ms = (int64_t)s.frames * FRAME_MS;
        truth[s.frames] = people;
        if (s.frames > 0 && people != truth[s.frames - 1]) {
            s.truth_changes++;
        }
        if (people > s.max_truth) {
            s.max_truth = people;
        }

        ld2450_frame_t frame;
        do {
            pos += ld2450_parser_feed(&parser, data + pos, end - pos, &frame);
            if (frame.type != LD2450_FRAME_REPORT) {
                continue;
            }
            s.reports++;
            occupancy_update(&occ, &frame.report, t_ms, &res);
            for (uint8_t i = 0; i < res.n_events; ++i) {
                const occupancy_event_t *ev = &res.events[i];
                if (ev->type != OCCUPANCY_EVENT_COUNT) {
                    continue;
                }
                if (s.events == 0) {
                    s.first = *ev;
                    s.first_ms = t_ms;
                }
                s.events++;
                if (last_frame >= 0 && ev->prev == last_ev.count && ev->count == last_ev.prev &&
                    (s.frames - last_frame) * FRAME_MS < FLICKER_MS &&
                    !truth_had(last_frame - LAG_FRAMES + 1, s.frames, last_ev.count)) {
                    s.flickers++;
                    printf("%s: parpadeo %u -> %u -> %u en %lld ms\n", name, last_ev.prev, last_ev.count, ev->count,
                           (long long)t_ms);
                }
                last_ev = *ev;
                last_frame = s.frames;
            }
        } while (frame.type != LD2450_FRAME_NONE);

        if (!truth_had(s.frames - LAG_FRAMES + 1, s.frames, occupancy_count(&occ))) {
            s.mismatches++;
        }
        s.frames++;
    }
    fclose(truth_fp);
    free(data);
    TEST_ASSERT_EQUAL_size_t(len, pos);

    const occupancy_stats_t st = stats();
    printf("%s: %d tramas, %d reportes, %d cambios reales, %d eventos, %d fuera de tiempo, %d parpadeos; "
           "descartados %u, excluidos %u, nuevos %u, confirmados %u, relevos %u\n",
           name, s.frames, s.reports, s.truth_changes, s.events, s.mismatches, s.flickers, (unsigned)st.rejected,
           (unsigned)st.excluded, (unsigned)st.tracks_started, (unsigned)st.tracks_confirmed,
           (unsigned)st.handovers);
    return s;
}

static void test_scenario_empty_with_damaged_frames(void)
{
    const scenario_t s = run_scenario("empty-corrupt");
    TEST_ASSERT_EQUAL_INT(0, s.events);
    TEST_ASSERT_EQUAL_UINT32(0, stats().tracks_started);
}

static void test_scenario_three_seated_people(void)
{
    const scenario_t s = run_scenario("still-corrupt");
    TEST_ASSERT_EQUAL_INT(1, s.events);
    TEST_ASSERT_EQUAL_UINT8(0, s.first.prev);
    TEST_ASSERT_EQUAL_UINT8(3, s.first.count);
    TEST_ASSERT_EQUAL_INT64(1300, s.first_ms);
    TEST_ASSERT_EQUAL_INT(0, s.mismatches);
}

static void test_scenario_people_walking_with_lost_frames(void)
{
    const scenario_t s = run_scenario("people-dropout");
    TEST_ASSERT_GREATER_OR_EQUAL_INT(3, s.max_truth);
    TEST_ASSERT_EQUAL_INT(0, s.flickers);
    TEST_ASSERT_LESS_OR_EQUAL_INT(s.truth_changes, s.events);
    TEST_ASSERT_LESS_OR_EQUAL_INT(s.frames / 100, s.mismatches); /* 99 % de las tramas a tiempo */
}

static void test_scenario_reflection_hidden_by_an_exclude_zone(void)
{
    TEST_ASSERT_TRUE(occupancy_parse_zones("exclude=1300,4000,1700,4400", &cfg));
    const scenario_t s = run_scenario("ghost-corrupt");
    TEST_ASSERT_GREATER_THAN_UINT32(100, stats().excluded);
    TEST_ASSERT_EQUAL_INT(0, s.flickers);
    TEST_ASSERT_LESS_OR_EQUAL_INT(s.truth_changes, s.events);
    TEST_ASSERT_LESS_OR_EQUAL_INT(s.frames / 100, s.mismatches);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_empty_room_has_no_events);
    RUN_TEST(test_new_target_is_counted_after_confirm_and_settle);
    RUN_TEST(test_single_frame_blip_is_never_counted);
    RUN_TEST(test_short_gaps_while_confirming_are_tolerated);
    RUN_TEST(test_long_gap_while_confirming_starts_over);
    RUN_TEST(test_counted_person_survives_a_short_loss);
    RUN_TEST(test_person_who_leaves_is_uncounted_after_hold);
    RUN_TEST(test_walking_person_is_a_single_track);
    RUN_TEST(test_reappearing_nearby_is_the_same_person);
    RUN_TEST(test_new_target_far_away_takes_over_a_lost_person);
    RUN_TEST(test_two_people_are_counted_as_two);
    RUN_TEST(test_settle_hides_a_quick_flicker);
    RUN_TEST(test_count_only_moves_with_frames);
    RUN_TEST(test_impossible_targets_are_rejected);
    RUN_TEST(test_fov_limit_can_be_turned_off);
    RUN_TEST(test_exclude_zone_hides_a_reflection);
    RUN_TEST(test_shown_position_stays_still_while_seated);
    RUN_TEST(test_shown_position_follows_a_walking_person);
    RUN_TEST(test_smoothing_can_be_turned_off);
    RUN_TEST(test_frozen_target_is_ignored_and_uncounted);
    RUN_TEST(test_frozen_target_is_found_in_any_slot);
    RUN_TEST(test_still_person_is_never_frozen);
    RUN_TEST(test_frozen_filter_can_be_turned_off);
    RUN_TEST(test_area_counts_people_inside_with_hysteresis);
    RUN_TEST(test_line_counts_entries_and_exits);
    RUN_TEST(test_line_ignores_jitter_and_walking_around_it);
    RUN_TEST(test_line_only_counts_confirmed_people);
    RUN_TEST(test_parse_zones_reads_every_kind);
    RUN_TEST(test_parse_zones_empty_text_clears_everything);
    RUN_TEST(test_parse_zones_rejects_bad_text);
    RUN_TEST(test_init_rejects_bad_configuration);
    RUN_TEST(test_null_arguments_are_safe);
    RUN_TEST(test_scenario_empty_with_damaged_frames);
    RUN_TEST(test_scenario_three_seated_people);
    RUN_TEST(test_scenario_people_walking_with_lost_frames);
    RUN_TEST(test_scenario_reflection_hidden_by_an_exclude_zone);
    return UNITY_END();
}
